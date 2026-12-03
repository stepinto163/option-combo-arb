"""复核已有回测日志并刷新报告，不重新运行交易核心。"""
import argparse
import json
from pathlib import Path
from backtest_week import digest, report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    output = parser.parse_args().output.resolve()
    path = output / 'run-metadata.json'
    metadata = json.loads(path.read_text(encoding='utf8'))
    unchanged = {item.name: digest(item) for item in output.iterdir()
                 if item.suffix == '.csv' or item.name in ('engine-summary.json', 'summary.json')}
    report(output, metadata)
    if any(digest(output / name) != expected for name, expected in unchanged.items()):
        raise ValueError('刷新报告时原始日志或收益汇总发生变化')
    metadata.setdefault('report_render_history', []).append({
        'source_sha256': metadata.get('report_render_source_sha256'), 'note': metadata.get('report_render_note')})
    root = Path(__file__).resolve().parents[1]
    metadata['report_render_source_sha256'] = {name: digest(root / name) for name in
        ['tools/backtest_week.py', 'tools/report_events.py', 'tools/fee_scenario.py', 'tools/capital_report.py', 'tools/refresh_backtest_report.py']}
    metadata['report_render_note'] = '从既有日志及源CSV重新独立复核后刷新图文报告；未重新运行交易核心，原始日志和收益汇总哈希不变。'
    path.write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + '\n', encoding='utf8')


if __name__ == '__main__':
    main()
