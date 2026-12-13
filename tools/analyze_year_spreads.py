"""生成2025全年可切换合约、行权价和组合份数的价差图；不重跑交易、不拼接账户。"""
import argparse
import base64
import csv
import gzip
import json
from pathlib import Path

import numpy as np
import pandas as pd
from plotly.offline import get_plotlyjs

from analyze_spread_range import timestamp
from spread_candles import CANDLE_COLUMNS, add_candle_minutes
from spread_midpoint import MIDPOINT_COLUMNS, add_midpoint_minutes
from spread_observations import FLAG_NAMES, align_books, file_digest, minute_summary, read_leg
from spread_statistics import daily_distributions, distribution, historical_position, regime_distributions, stationarity, waiting_statistics

MINUTES = ['time', 'line1_median', 'line2_median', 'line1_low', 'line1_high',
           'line2_low', 'line2_high', 'line1_reference', 'line2_reference', 'line1_count', 'line2_count'] + MIDPOINT_COLUMNS + CANDLE_COLUMNS


def read_json(path):
    return json.loads(path.read_text(encoding='utf8'))


def rows(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def pack(value):
    """分钟资料压缩内嵌，浏览器只解压当前系列，避免一次渲染数十条全年曲线。"""
    payload = json.dumps(value, ensure_ascii=False, separators=(',', ':'), allow_nan=False).encode()
    return base64.b64encode(gzip.compress(payload, mtime=0)).decode()


def load_segment(folder):
    """从已核验交易选出所有实际使用的K及份数；默认展示最长持仓对应系列。"""
    metadata = read_json(folder / 'run-metadata.json')
    if metadata['state'] != 'completed_and_independently_checked' or metadata.get('depth_retained_percent', 100) != 100:
        raise ValueError('来源必须为核验完成的原始深度回测')
    cycles = rows(folder / 'cycles.csv')
    symbol = metadata['market_universe']['future_symbol']
    end = timestamp(metadata['end'].replace('-', ''), '15:00:00')
    for cycle in cycles:
        cycle.update(symbol=symbol, key=f"{symbol}/{cycle['strike']}/{cycle['units']}",
                     opening_ms=timestamp(cycle['open_day'], cycle['open_time']))
        cycle['closing_ms'] = timestamp(cycle['close_day'], cycle['close_time']) if cycle['flat_verified'] == '1' else None
    focus = max(cycles, key=lambda row: (row['closing_ms'] or end) - row['opening_ms'])
    keys = sorted({(int(row['strike']), int(row['units'])) for row in cycles})
    return dict(symbol=symbol, metadata=metadata, cycles=cycles, keys=keys, default_key=focus['key'],
                focus_session=focus['session'], decisions=rows(folder / 'decisions.csv'),
                events=extract_events(folder, cycles), folder=folder)


def extract_events(folder, cycles):
    """事件按原会话归属到同K、同份数曲线，不用别的执行价价格标记当前曲线。"""
    owners = {row['session']: row for row in cycles}
    result = []
    for filename, kind in (('orders.csv', '报单'), ('fills.csv', '模拟成交')):
        for row in rows(folder / filename):
            owner = owners[row['session']]
            event_kind = '撤单' if row.get('action') == 'cancel' else kind
            stage = '开仓' if row['offset'] == '0' else '平仓'
            if event_kind == '撤单':
                stage = '撤单'
            price = row.get('price_points', row.get('limit_points', ''))
            result.append(dict(key=owner['key'], session=row['session'], time=timestamp(row['day'], row['time']),
                               kind=event_kind, stage=stage,
                               description=f"{owner['symbol']} K{owner['strike']} 组合{row['session']} {stage} {event_kind} 合约ID{row['instrument']} {row['side']} {row['quantity']}手 @{price}"))
    return result


def cycle_markers(segment, key):
    """开平点采用真实决策日志；未平仓、异常退出或未成交撤回不补造平仓价差。"""
    cycles = [row for row in segment['cycles'] if row['key'] == key]
    result = []
    for cycle in cycles:
        decisions = [row for row in segment['decisions'] if row['session'] == cycle['session']]
        # 同时检查两方向时，第一条valid可能尚未过阈值，不能据此标错开仓方向。
        opening = next((row for row in decisions if row['kind'] == '0' and row['issue'] == 'valid'
                        and row['direction'] == cycle['direction']
                        and float(row['line_points']) >= float(row['threshold_points']) - 1e-8), None)
        closing = next((row for row in decisions if row['kind'] == '1' and row['issue'] == 'valid'), None)
        for label, decision in (('开仓决策', opening), ('平仓决策', closing)):
            if decision is not None:
                result.append(dict(time=timestamp(decision['day'], decision['time']), kind=label,
                                   line=1 if decision['direction'] == 'sell_synthetic' else 2,
                                   value=float(decision['line_points']), session=cycle['session']))
    return result


def observe_waiting(frame, entry, exit_threshold, direction):
    """两方向分别统计日首信号，退出观察只比较反方向，保留右删失。"""
    reverse = 3 - direction
    valid = (frame[f'flags{direction}'] == 0) & (frame[f'line{direction}'] >= entry - 1e-8)
    valid &= frame['time'] % 86400000 >= 34500000
    opening = frame[valid]
    origin = None
    if len(opening):
        first = opening.iloc[0]
        origin = dict(day=pd.Timestamp(int(first['time']), unit='ms').strftime('%Y%m%d'),
                      time=int(first['time']), line1=float(first[f'line{direction}']))
    exits = frame.loc[(frame[f'flags{reverse}'] == 0) &
                     (frame[f'line{reverse}'] >= exit_threshold - 1e-8), 'time'].to_numpy()
    return origin, exits


def align_available_books(books, strike):
    """未上市/无录制的期权腿保留缺腿标志，不补造价格，也不丢掉整个交易日。"""
    if not len(books[0]['time']):
        raise ValueError('期货腿为空，无法建立交易日观察时间轴')
    if all(len(book['time']) for book in books):
        return align_books(books, strike)
    times = np.unique(np.concatenate([book['time'] for book in books]))
    return pd.DataFrame(dict(time=times, line1=np.full(len(times), np.nan), line2=np.full(len(times), np.nan),
                             flags1=np.full(len(times), 32, dtype=np.uint8), flags2=np.full(len(times), 32, dtype=np.uint8)))


def accumulate_day(state, frame, output, key, day, entry, exit_threshold):
    """逐日写全点压缩件，只在内存保留分钟摘要及等待所需时刻。"""
    folder = output / '_days' / key
    folder.mkdir(parents=True, exist_ok=True)
    path = folder / f'{day}.js'
    payload = dict(key=f'{key}/{day}', compressed=pack(json.loads(frame.to_json(orient='values', double_precision=4))))
    path.write_text('window.yearSpreadDay=' + json.dumps(payload, separators=(',', ':')) + ';\n', encoding='utf8')
    state['days'].append(dict(day=day, path=path.relative_to(output).as_posix(), sha256=file_digest(path), points=len(frame)))
    summary = add_midpoint_minutes(minute_summary(frame), frame)
    state['minutes'].append(add_candle_minutes(summary, frame))
    for number in (1, 2):
        origin, exits = observe_waiting(frame, entry, exit_threshold, number)
        if origin:
            state['origins'][number].append(origin)
        state['exits'][number].append(exits)
        state['valid'][number] += int((frame[f'flags{number}'] == 0).sum())
    for marker in state['markers']:
        sample = frame[frame['time'] == marker['time']]
        if len(sample):
            row = sample.iloc[0]
            number = marker['line']
            marker['observed_value'] = float(row[f'line{number}']) if pd.notna(row[f'line{number}']) else None
            marker['observed_flags'] = int(row[f'flags{number}'])
            midpoint = (row['line1'] - row['line2']) / 2
            marker['midpoint_value'] = float(midpoint) if pd.notna(midpoint) else None
            marker['midpoint_flags'] = int(row['flags1']) | int(row['flags2'])


def build_series(state, segment, key):
    """统计只在同合约、同K、同份数内完成；不将换月跳变当作统计变点。"""
    minutes = pd.concat(state['minutes'], ignore_index=True)
    daily = daily_distributions(minutes)
    tests = {f'line{i}': stationarity(daily, f'line{i}') for i in (1, 2)}
    changes = [day for value in tests.values() for day in value['breaks']]
    cycles = [row for row in segment['cycles'] if row['key'] == key]
    for cycle in cycles:
        number = 1 if cycle['direction'] == 'sell_synthetic' else 2
        cycle['history'] = historical_position(minutes, cycle['opening_ms'], float(cycle['entry_line']), 5, f'line{number}')
        cycle['history_exit'] = historical_position(minutes, cycle['opening_ms'], segment['metadata']['strategy_policy']['exit_threshold_points'], 5, f'line{3-number}')
    waiting = {}
    for number in (1, 2):
        value = waiting_statistics(state['origins'][number], state['exits'][number], int(minutes['time'].max()))
        value['note'] = f'每日09:35后首个Line{number}开仓达标点，寻找之后Line{3-number}退出达标点；可重叠，不是成交。'
        waiting[f'line{number}'] = value
    statistics = dict(daily=daily, tests=tests, waiting=waiting, cycles=cycles,
                      regimes=regime_distributions(minutes, changes),
                      whole={f'line{i}': distribution(minutes[f'line{i}_median']) for i in (1, 2)},
                      points=sum(row['points'] for row in state['days']), valid=state['valid'])
    values = json.loads(minutes[MINUTES].to_json(orient='values', double_precision=4))
    payload = dict(key=key, minutes=values, statistics=statistics, markers=state['markers'],
                   events=[row for row in segment['events'] if row['key'] == key], days=state['days'])
    return payload


def process_segment(segment, output):
    """同日缓存各份数的期货腿，串行读取期权；空文件产生缺腿而不是伪造零价格。"""
    metadata, symbol = segment['metadata'], segment['symbol']
    inputs = {(row['day'], row['symbol']): row for row in metadata['inputs']}
    days = sorted({row['day'] for row in metadata['inputs']})
    states = {}
    for strike, units in segment['keys']:
        key = f'{symbol}/{strike}/{units}'
        states[key] = dict(minutes=[], days=[], origins={1: [], 2: []}, exits={1: [], 2: []},
                           valid={1: 0, 2: 0}, markers=cycle_markers(segment, key))
    evidence = {}
    for day in days:
        future = {}
        for strike, units in segment['keys']:
            if units not in future:
                future[units] = read_leg(inputs[day, symbol], units, metadata['quote_depth'])
            options = [f"{metadata['market_universe']['option_month']}-{kind}-{strike}" for kind in 'CP']
            items = [inputs[day, name] for name in [symbol, *options]]
            books = [future[units]] + [read_leg(item, units * 2, metadata['quote_depth']) for item in items[1:]]
            frame = align_available_books(books, strike)
            key = f'{symbol}/{strike}/{units}'
            policy = metadata['strategy_policy']
            accumulate_day(states[key], frame, output, key, day, policy['open_threshold_points'], policy['exit_threshold_points'])
            for item in items:
                evidence[item['path']] = dict(day=day, symbol=item['symbol'], sha256=item['sha256'], path=item['path'])
        print(f'READ {symbol} {day} series={len(states)}', flush=True)
    payloads = {key: build_series(state, segment, key) for key, state in states.items()}
    return payloads, list(evidence.values())


def generate(args):
    """固定来源后顺序生成五段，主HTML自带所有分钟图，日全点单独存放。"""
    if args.output.exists():
        raise ValueError('输出目录必须不存在；保留原图及已有结果')
    folders = sorted(path for path in args.report.iterdir() if (path / 'cycles.csv').exists())
    segments = [load_segment(path) for path in folders]
    args.output.mkdir(parents=True)
    manifest = dict(state='running', source_reports={}, sources=[], series={},
                    generator_sha256={name: file_digest(Path(__file__).with_name(name)) for name in
                    ('analyze_year_spreads.py', 'year_spread_viewer.html', 'spread_observations.py', 'spread_statistics.py', 'spread_midpoint.py', 'spread_candles.py')})
    bank, summary, all_cycles = {}, [], []
    for segment in segments:
        payloads, evidence = process_segment(segment, args.output)
        for key, payload in payloads.items():
            bank[key] = pack(payload)
            manifest['series'][key] = dict(days=payload['days'], points=payload['statistics']['points'])
        symbol, metadata = segment['symbol'], segment['metadata']
        summary.append(dict(symbol=symbol, start=metadata['start'], end=metadata['end'],
                            default_key=segment['default_key'], focus_session=segment['focus_session'],
                            keys=list(payloads), entry=metadata['strategy_policy']['open_threshold_points'],
                            exit=metadata['strategy_policy']['exit_threshold_points'], depth=metadata['quote_depth']))
        all_cycles.extend(segment['cycles'])
        manifest['sources'].extend(evidence)
        manifest['source_reports'][symbol] = dict(path=str(segment['folder'].resolve()),
            hashes={name: file_digest(segment['folder'] / name) for name in ('run-metadata.json', 'cycles.csv', 'decisions.csv', 'orders.csv', 'fills.csv')})
    data = dict(segments=summary, series=bank, cycles=all_cycles, flags=FLAG_NAMES, minute_columns=MINUTES)
    (args.output / 'payload.json.gz').write_bytes(gzip.compress(json.dumps(data, ensure_ascii=False, separators=(',', ':')).encode(), mtime=0))
    render(args.output, data)
    manifest.update(state='completed', trading_days=len({item['day'] for item in manifest['sources']}),
                    report_sha256=file_digest(args.output / 'report.html'), payload_sha256=file_digest(args.output / 'payload.json.gz'))
    (args.output / 'manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    (args.output / '.gitignore').write_text('/_days/\n', encoding='utf8')
    (args.output / '.gitattributes').write_text('* -text whitespace=blank-at-eol,blank-at-eof,space-before-tab,cr-at-eol\n', encoding='utf8')
    print(f"DONE days={manifest['trading_days']} series={len(bank)} cycles={len(all_cycles)} sources={len(manifest['sources'])}", flush=True)


def render(output, data):
    template = Path(__file__).with_name('year_spread_viewer.html').read_text(encoding='utf8')
    document = template.replace('__PLOTLY__', get_plotlyjs()).replace('__PAYLOAD__', json.dumps(data, ensure_ascii=False, separators=(',', ':'), allow_nan=False))
    (output / 'report.html').write_text(document, encoding='utf8')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    generate(parser.parse_args())
