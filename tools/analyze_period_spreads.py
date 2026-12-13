"""从单份已完成回测生成同款价差区间图，兼容早期缺少合约元信息的报告。"""
import argparse
import gzip
import html
import json
import os
import re
from pathlib import Path

from plotly.offline import get_plotlyjs
from analyze_year_spreads import MINUTES, FLAG_NAMES, extract_events, pack, process_segment, read_json, rows, timestamp
from spread_observations import file_digest

SOURCES = ('analyze_period_spreads.py', 'analyze_year_spreads.py', 'year_spread_viewer.html',
           'analyze_spread_range.py', 'spread_observations.py', 'spread_statistics.py', 'spread_midpoint.py', 'spread_candles.py')
EVIDENCE = ('run-metadata.json', 'cycles.csv', 'decisions.csv', 'orders.csv', 'fills.csv',
            'capital-summary.json', 'summary.json')


def load_period(folder):
    """从实际输入合约名推导早期报告未保存的元信息，不修改源报告或预设IM2606。"""
    metadata = read_json(folder / 'run-metadata.json')
    if metadata['state'] != 'completed_and_independently_checked' or metadata.get('depth_retained_percent', 100) != 100:
        raise ValueError('来源必须为已核验的原始深度回测')
    symbols = {row['symbol'] for row in metadata['inputs']}
    futures = {name for name in symbols if re.fullmatch(r'IM\d{4}', name)}
    months = {name.split('-')[0] for name in symbols if re.fullmatch(r'MO\d{4}-[CP]-\d+', name)}
    if len(futures) != 1 or len(months) != 1:
        raise ValueError('区间图需要唯一IM期货和MO期权月份')
    symbol, month = next(iter(futures)), next(iter(months))
    if symbol[2:] != month[2:]:
        raise ValueError('三腿必须同月份')
    metadata['market_universe'] = dict(future_symbol=symbol, option_month=month)
    cycles = rows(folder / 'cycles.csv')
    if not cycles:
        raise ValueError('没有可标注的交易周期')
    end = timestamp(metadata['end'].replace('-', ''), '15:00:00')
    for cycle in cycles:
        cycle.update(symbol=symbol, key=f"{symbol}/{cycle['strike']}/{cycle['units']}",
                     opening_ms=timestamp(cycle['open_day'], cycle['open_time']))
        cycle['closing_ms'] = timestamp(cycle['close_day'], cycle['close_time']) if cycle['flat_verified'] == '1' else None
    focus = max(cycles, key=lambda row: (row['closing_ms'] or end) - row['opening_ms'])
    return dict(symbol=symbol, metadata=metadata, cycles=cycles,
                keys=sorted({(int(row['strike']), int(row['units'])) for row in cycles}),
                default_key=focus['key'], focus_session=focus['session'],
                decisions=rows(folder / 'decisions.csv'), events=extract_events(folder, cycles), folder=folder)


def period_payload(segment, payloads):
    metadata, policy = segment['metadata'], segment['metadata']['strategy_policy']
    summary = dict(symbol=segment['symbol'], start=metadata['start'], end=metadata['end'],
                   default_key=segment['default_key'], focus_session=segment['focus_session'],
                   keys=list(payloads), entry=policy['open_threshold_points'],
                   exit=policy['exit_threshold_points'], depth=metadata['quote_depth'])
    return dict(segments=[summary], series={key: pack(value) for key, value in payloads.items()},
                cycles=segment['cycles'], flags=FLAG_NAMES, minute_columns=MINUTES,
                capital_policy=metadata['capital_policy'], strategy_policy=policy,
                latency_ms=metadata['latency_ms'],
                trading_days=len({row['day'] for row in metadata['inputs']}))


def render_period(output, data, source):
    """只替换共用全年模板的范围文案；价格算法及交互共用，旧年度文件保持原字节。"""
    template = Path(__file__).with_name('year_spread_viewer.html').read_text(encoding='utf8')
    segment, capital, policy = data['segments'][0], data['capital_policy'], data['strategy_policy']
    title = f"{segment['start']}—{segment['end']} 双向价差区间分析"
    replacements = {
        '2025全年双向价差区间分析': title,
        '2025-01-02—2025-12-31 · 243个交易日': f"{segment['start']}—{segment['end']} · {data['trading_days']}个交易日",
        '全年包含5个合约区间，换合约处断开。总览每段默认展示最长持仓对应的固定行权价及份数；这是事后看图选择，不是当时的交易信号。可切换该段所有实际交易过的行权价和份数。五段独立账户不拼成年化收益或连续换月账户。':
        '本图对应一份既有回测，交易标注来自该回测原记录。默认展示最长持仓对应的固定行权价及份数，这是事后看图选择；可切换所有实际交易过的组合，不把不同K拼成连续价差。',
        '全年总览': '区间总览', '返回全年': '返回区间', '全年分段参考系列：': '区间参考系列：',
    }
    for old, new in replacements.items():
        if old not in template:
            raise ValueError(f'共用模板结构已变化，需核对区间文案：{old[:30]}')
        template = template.replace(old, html.escape(new))
    source_link = Path(os.path.relpath(source / 'report.html', output)).as_posix()
    note = (f"账户{capital['initial_cents']/10000_00:g}万元；借款{capital['borrowed_cents']/10000_00:g}万元，"
            f"年息{capital['annual_rate']*100:g}%；开仓≥{policy['open_threshold_points']:g}，"
            f"反向平仓≥{policy['exit_threshold_points']:g}；{segment['depth']}档，模拟延迟{data['latency_ms']:g}ms。"
            '此页复用原交易，不重新运行撮合；不是实盘成交。')
    template = template.replace('<p id="coverage"></p>', '<p id="coverage"></p><p class="notice">' +
                                html.escape(note) + f' <a href="{html.escape(source_link)}">原资金与交易报告</a></p>')
    document = template.replace('__PLOTLY__', get_plotlyjs()).replace('__PAYLOAD__', json.dumps(data, ensure_ascii=False, separators=(',', ':'), allow_nan=False))
    (output / 'report.html').write_text(document, encoding='utf8')


def generate(args):
    """单进程逐日生成，来源与源码先固定，完成后才写成功清单。"""
    if args.output.exists():
        raise ValueError('输出目录必须不存在，避免覆盖旧报告')
    segment = load_period(args.report)
    hashes = {name: file_digest(args.report / name) for name in EVIDENCE}
    sources = {name: file_digest(Path(__file__).with_name(name)) for name in SOURCES}
    args.output.mkdir(parents=True)
    payloads, evidence = process_segment(segment, args.output)
    data = period_payload(segment, payloads)
    payload_file = args.output / 'payload.json.gz'
    payload_file.write_bytes(gzip.compress(json.dumps(data, ensure_ascii=False, separators=(',', ':')).encode(), mtime=0))
    render_period(args.output, data, args.report)
    if any(file_digest(args.report / name) != expected for name, expected in hashes.items()):
        raise ValueError('生成期间原报告变化，不能发布完成状态')
    manifest = dict(state='completed', trading_days=data['trading_days'], generator_sha256=sources,
                    source_reports={segment['symbol']: dict(path=str(args.report.resolve()), hashes=hashes)},
                    inferred_market_universe=segment['metadata']['market_universe'], sources=evidence,
                    series={key: dict(days=value['days'], points=value['statistics']['points']) for key, value in payloads.items()},
                    report_sha256=file_digest(args.output / 'report.html'), payload_sha256=file_digest(payload_file))
    (args.output / 'manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    (args.output / '.gitignore').write_text('/_days/\n', encoding='utf8')
    (args.output / '.gitattributes').write_text('* -text whitespace=cr-at-eol\nreport.html -whitespace\n', encoding='utf8')
    print(f"DONE days={data['trading_days']} series={len(payloads)} cycles={len(data['cycles'])}", flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    generate(parser.parse_args())
