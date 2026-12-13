"""从既有已核验日全点追加三条价差OHLC，保留旧曲线和交易记录。"""
import argparse
import gzip
import json
from pathlib import Path

import pandas as pd
from analyze_year_spreads import pack, read_json, render
from analyze_period_spreads import render_period
from spread_candles import CANDLE_COLUMNS, candle_minutes
from spread_observations import file_digest, source_path
from upgrade_spread_midpoint import archive_frame, unpack

SOURCES = ('upgrade_spread_candles.py', 'spread_candles.py', 'year_spread_viewer.html',
           'analyze_year_spreads.py', 'analyze_period_spreads.py')


def append_candles(output, value):
    """逐日计算，避免同时展开全年；原16列与所有事件字段不变。"""
    summaries = []
    for day in value['days']:
        frame = archive_frame(output, day, value['key'])
        summaries.append(candle_minutes(frame))
    combined = pd.concat(summaries, ignore_index=True).set_index('time')
    if not combined.index.is_unique:
        raise ValueError('分钟时间重复')
    selected = combined.loc[[row[0] for row in value['minutes']], CANDLE_COLUMNS]
    additions = json.loads(selected.to_json(orient='values', double_precision=4))
    value['minutes'] = [row + extra for row, extra in zip(value['minutes'], additions)]
    return value


def upgrade(output):
    """要求已归档上一版来源，核验全部日文件后才更新主图和完成清单。"""
    manifest = read_json(output / 'manifest.json')
    if manifest.get('candle_upgrade'):
        raise ValueError('本图已包含K线，拒绝重复追加')
    if not (output / 'before-candles-sources.json.gz').exists():
        raise ValueError('需先归档上一版生成源码，禁止覆盖未留证报告')
    if (output / 'before-candles-manifest.json').read_bytes() != (output / 'manifest.json').read_bytes():
        raise ValueError('升级前清单与当前文件不一致')
    if file_digest(output / 'payload.json.gz') != manifest['payload_sha256']:
        raise ValueError('原载荷哈希不符')
    data = json.loads(gzip.decompress((output / 'payload.json.gz').read_bytes()))
    for key, encoded in data['series'].items():
        value = unpack(encoded)
        if any(len(row) != 16 for row in value['minutes']):
            raise ValueError('来源必须是16列的Line3观察图')
        data['series'][key] = pack(append_candles(output, value))
        print(f'OHLC {key} days={len(value["days"])}', flush=True)
    data['minute_columns'] += CANDLE_COLUMNS
    (output / 'payload.json.gz').write_bytes(gzip.compress(json.dumps(data, ensure_ascii=False, separators=(',', ':')).encode(), mtime=0))
    if 'capital_policy' in data:
        render_period(output, data, source_path(next(iter(manifest['source_reports'].values()))['path']))
    else:
        render(output, data)
    manifest['candle_upgrade'] = dict(original_manifest='before-candles-manifest.json',
        original_sources='before-candles-sources.json.gz',
        source_sha256={name: file_digest(Path(__file__).with_name(name)) for name in SOURCES},
        method='valid pointwise OHLC; exact decision price; display bucket alignment')
    manifest.update(report_sha256=file_digest(output / 'report.html'), payload_sha256=file_digest(output / 'payload.json.gz'))
    newline = '\r\n' if b'\r\n' in (output / 'manifest.json').read_bytes() else '\n'
    text = (json.dumps(manifest, ensure_ascii=False, indent=2)+'\n').replace('\n', newline)
    (output / 'manifest.json').write_bytes(text.encode())
    print(f'DONE {output.name} series={len(data["series"])}', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('reports', nargs='+', type=Path)
    for output in parser.parse_args().reports:
        upgrade(output)
