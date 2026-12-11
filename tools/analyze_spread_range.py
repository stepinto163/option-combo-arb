"""固定执行价全区间价差图与震荡诊断；读取已有回测证据，不重跑或修改策略。"""
import argparse
import base64
import csv
import gzip
import json
from pathlib import Path

import numpy as np
import pandas as pd
from plotly.offline import get_plotlyjs

from spread_observations import FLAG_NAMES, align_books, file_digest, minute_summary, read_leg
from spread_statistics import daily_distributions, historical_position, regime_distributions, stationarity, waiting_statistics


def read_rows(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def timestamp(day, clock):
    return int(pd.Timestamp(f'{day[:4]}-{day[4:6]}-{day[6:]} {clock}').value // 1000000)


def archive_day(frame, output, day):
    """全观察点按日压缩；单日按需加载，季度总览不一次渲染百万点。"""
    packed = gzip.compress(frame.to_json(orient='values', double_precision=4).encode(), mtime=0)
    target = output / '_days' / f'{day}.js'
    target.write_text(f'window.spreadDayData={json.dumps(base64.b64encode(packed).decode())};\n', encoding='utf8')
    return {'day': day, 'points': len(frame), 'file': f'_days/{day}.js', 'sha256': file_digest(target)}


def extract_events(report, cycles, strike):
    """图中只标同一执行价的真实模拟事件；不同执行价不能拼接为同一曲线。"""
    chosen = {row['session'] for row in cycles if int(row['strike']) == strike}
    result = []
    for filename, kind in (('orders.csv', '报单'), ('fills.csv', '模拟成交')):
        for row in read_rows(report / filename):
            if row['session'] not in chosen:
                continue
            event_kind = '撤单' if row.get('action') == 'cancel' else kind
            stage = '开仓' if row['offset'] == '0' else '平仓'
            price = row.get('limit_points', row.get('price_points', ''))
            result.append({'time': timestamp(row['day'], row['time']), 'kind': event_kind,
                           'session': row['session'], 'stage': stage, 'quantity': row['quantity'],
                           'description': f"组合{row['session']} {stage} {event_kind} 合约ID{row['instrument']} {row['side']} {row['quantity']}手 @{price}"})
    return result


def reconstruct(metadata, strike, units, output, opening_ms, closing_ms, entry_threshold, exit_threshold):
    """一日三文件顺序处理；只把分钟汇总、退出时刻和日首信号保留到区间结束。"""
    universe = metadata['market_universe']
    symbols = [universe['future_symbol'], f"{universe['option_month']}-C-{strike}", f"{universe['option_month']}-P-{strike}"]
    selected = [item for item in metadata['inputs'] if item['symbol'] in symbols]
    days = sorted({item['day'] for item in metadata['inputs']})
    minutes, archives, exits, origins, evidence = [], [], [], [], []
    counts = {'points': 0, 'valid1': 0, 'valid2': 0, 'within_holding_exit_hits': 0}
    checks = []
    for day in days:
        items = {item['symbol']: item for item in selected if item['day'] == day}
        if set(items) != set(symbols):
            raise ValueError(f'{day} 三腿来源不完整')
        books = [read_leg(items[symbol], units * quantity, metadata['quote_depth'])
                 for symbol, quantity in zip(symbols, (1, 2, 2))]
        frame = align_books(books, strike)
        archives.append(archive_day(frame, output, day))
        minutes.append(minute_summary(frame))
        for number in (1, 2):
            counts[f'valid{number}'] += int((frame[f'flags{number}'] == 0).sum())
        counts['points'] += len(frame)
        eligible_exit = (frame['flags2'] == 0) & (frame['line2'] >= exit_threshold - 1e-8)
        exits.append(frame.loc[eligible_exit, 'time'].to_numpy())
        counts['within_holding_exit_hits'] += int((eligible_exit & (frame['time'] > opening_ms)
                                                   & (frame['time'] < closing_ms)).sum())
        clock = frame['time'] % 86400000
        eligible_entry = frame[(frame['flags1'] == 0) & (frame['line1'] >= entry_threshold - 1e-8)
                               & (clock >= 34500000)]
        if len(eligible_entry):
            first = eligible_entry.iloc[0]
            origins.append({'day': day, 'time': int(first['time']), 'line1': float(first['line1'])})
        # 对实际开平决策时点记录重建值；成交时刻由事件日志另外表示。
        for moment in (opening_ms, closing_ms):
            match = frame[frame['time'] == moment]
            if len(match):
                checks.append(json.loads(match.to_json(orient='records'))[0])
        evidence.extend({'day': day, 'symbol': symbol, 'sha256': items[symbol]['sha256']} for symbol in symbols)
        print(f'READ {day} points={len(frame)}', flush=True)
    return pd.concat(minutes, ignore_index=True), archives, exits, origins, evidence, counts, checks


def generate(args):
    """组装可复算数据、统计与离线页面；所有输出写新目录。"""
    report, output = args.report.resolve(), args.output.resolve()
    if report == output:
        raise ValueError('分析输出必须使用独立目录，保留原回测证据')
    output.mkdir(parents=True, exist_ok=True)
    (output / '_days').mkdir(exist_ok=True)
    metadata = json.loads((report / 'run-metadata.json').read_text(encoding='utf8'))
    if metadata.get('depth_retained_percent', 100) != 100:
        raise ValueError('本分析仅接原始深度，不能套用压力缩量报告')
    cycles = read_rows(report / 'cycles.csv')
    cycle = next(row for row in cycles if row['session'] == args.session)
    if cycle['flat_verified'] != '1' or cycle['direction'] != 'sell_synthetic':
        raise ValueError('当前持仓诊断要求已平的卖合成周期')
    strike, units = int(cycle['strike']), int(cycle['units'])
    decisions = [row for row in read_rows(report / 'decisions.csv') if row['session'] == args.session]
    opening = next(row for row in decisions if row['kind'] == '0' and row['issue'] == 'valid')
    closing = next(row for row in decisions if row['kind'] == '1' and row['issue'] == 'valid')
    opening_ms, closing_ms = [timestamp(row['day'], row['time']) for row in (opening, closing)]
    entry_threshold, exit_threshold = float(opening['threshold_points']), float(closing['threshold_points'])
    minutes, archives, exits, origins, evidence, counts, checks = reconstruct(
        metadata, strike, units, output, opening_ms, closing_ms, entry_threshold, exit_threshold)
    for moment, line, decision in ((opening_ms, 'line1', opening), (closing_ms, 'line2', closing)):
        sample = next(row for row in checks if row['time'] == moment)
        if abs(sample[line] - float(decision['line_points'])) > 1e-6 or sample['flags' + line[-1]] != 0:
            raise ValueError('重建盘口与实际开平决策不一致，不能发布解释图')
    daily = daily_distributions(minutes)
    statistics = {'focus': cycle, 'opening_ms': opening_ms, 'closing_ms': closing_ms,
                  'closing_line': float(closing['line_points']),
                  'entry_threshold': entry_threshold, 'exit_threshold': exit_threshold,
                  'history': historical_position(minutes, opening_ms, float(opening['line_points']), args.lookback_days),
                  'history_exit': historical_position(minutes, opening_ms, exit_threshold, args.lookback_days, 'line2'),
                  'daily': daily, 'stationarity': {f'line{i}': stationarity(daily, f'line{i}') for i in (1, 2)},
                  'waiting': waiting_statistics(origins, exits, int(minutes['time'].max())), 'counts': counts,
                  'decision_checks': checks}
    statistics['whole_range'] = {f'line{i}': distribution_for_minutes(minutes, i) for i in (1, 2)}
    changes = [day for result in statistics['stationarity'].values() for day in result['breaks']]
    statistics['regimes'] = regime_distributions(minutes, changes)
    minutes.to_csv(output / 'minutes.csv', index=False, float_format='%.6f')
    (output / 'statistics.json').write_text(json.dumps(statistics, ensure_ascii=False, indent=2, allow_nan=False) + '\n', encoding='utf8')
    payload = {'symbol': metadata['market_universe']['future_symbol'], 'strike': strike, 'units': units,
               'depth': metadata['quote_depth'],
               'statistics': statistics, 'minutes': json.loads(minutes.to_json(orient='records', double_precision=4)),
               'days': archives, 'events': extract_events(report, cycles, strike), 'flag_names': FLAG_NAMES}
    template = Path(__file__).with_name('spread_range_viewer.html')
    html = template.read_text(encoding='utf8').replace('__PLOTLY__', get_plotlyjs()).replace(
        '__PAYLOAD__', json.dumps(payload, ensure_ascii=False, separators=(',', ':'), allow_nan=False))
    (output / 'report.html').write_text(html, encoding='utf8')
    (output / '.gitignore').write_text('/_days/\n/minutes.csv\n', encoding='utf8')
    manifest = {'sources': evidence, 'original_report': str(report), 'days': archives,
                'report_sha256': file_digest(output / 'report.html'), 'minute_sha256': file_digest(output / 'minutes.csv'),
                'statistics_sha256': file_digest(output / 'statistics.json'),
                'evidence_sha256': {name: file_digest(report / name) for name in ['run-metadata.json', 'cycles.csv', 'orders.csv', 'fills.csv', 'decisions.csv']},
                'generator_sha256': {name: file_digest(Path(__file__).with_name(name)) for name in [
                    'analyze_spread_range.py', 'spread_observations.py', 'spread_statistics.py', 'spread_range_viewer.html']}}
    (output / 'manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    print('DONE ' + json.dumps({'history': statistics['history'], 'counts': counts, 'whole_range': statistics['whole_range']}, ensure_ascii=False))


def distribution_for_minutes(minutes, number):
    from spread_statistics import distribution
    return distribution(minutes[f'line{number}_median'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--session', default='2')
    parser.add_argument('--lookback-days', type=int, default=5)
    arguments = parser.parse_args()
    if arguments.lookback_days < 1:
        parser.error('历史窗口至少一个交易日')
    generate(arguments)
