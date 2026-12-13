"""从已核验的日全点增补Line3；保留原交易、Line1/2统计及原生成来源。"""
import argparse
import base64
import copy
import gzip
import json
from pathlib import Path

import pandas as pd
from analyze_year_spreads import cycle_markers, pack, read_json, render, rows
from analyze_period_spreads import render_period
from spread_midpoint import MIDPOINT_COLUMNS, midpoint_minutes
from spread_observations import file_digest, source_path

SOURCES = ('upgrade_spread_midpoint.py', 'spread_midpoint.py', 'year_spread_viewer.html',
           'analyze_year_spreads.py', 'analyze_period_spreads.py')


def unpack(value):
    return json.loads(gzip.decompress(base64.b64decode(value)))


def archive_frame(output, day, key):
    """复用已核验全点，逐日验证哈希；不重跑撮合、不把分钟中位数冒充tick。"""
    path = output / day['path']
    if file_digest(path) != day['sha256']:
        raise ValueError(f'日全点来源已变化：{path}')
    value = json.loads(path.read_text(encoding='utf-8').split('=', 1)[1].rstrip(';\n'))
    if value['key'] != f"{key}/{day['day']}":
        raise ValueError('日全点系列身份不符')
    return pd.DataFrame(unpack(value['compressed']), columns=['time', 'line1', 'line2', 'flags1', 'flags2'])


def markers_from_decisions(data, manifest):
    """按原交易方向重新取已达标的决策，修复旧图反向开仓误取第一条valid的问题。"""
    markers = {}
    for symbol, info in manifest['source_reports'].items():
        folder = source_path(info['path'])
        for name, expected in info['hashes'].items():
            if file_digest(folder / name) != expected:
                raise ValueError(f'原交易来源已变化：{folder / name}')
        segment = dict(cycles=[row for row in data['cycles'] if row['symbol'] == symbol],
                       decisions=rows(folder / 'decisions.csv'))
        for key in data['series']:
            if key.startswith(symbol + '/'):
                markers[key] = cycle_markers(segment, key)
    return markers


def observe_markers(frame, markers):
    """中轴投影使用相同观察时刻；缺双侧价格时保持空值。"""
    selected = frame[frame['time'].isin([row['time'] for row in markers])]
    for marker in markers:
        sample = selected[selected['time'] == marker['time']]
        if sample.empty:
            continue
        row = sample.iloc[0]
        number = marker['line']
        midpoint = (row['line1'] - row['line2']) / 2
        marker.update(observed_value=float(row[f'line{number}']) if pd.notna(row[f'line{number}']) else None,
                      observed_flags=int(row[f'flags{number}']),
                      midpoint_value=float(midpoint) if pd.notna(midpoint) else None,
                      midpoint_flags=int(row['flags1']) | int(row['flags2']))


def upgrade_series(output, value, markers):
    """每次只展开一日；追加列不改变原11列和原统计，不跨日或跨K填补缺口。"""
    summaries = []
    for day in value['days']:
        frame = archive_frame(output, day, value['key'])
        summaries.append(midpoint_minutes(frame))
        observe_markers(frame, markers)
    summary = pd.concat(summaries, ignore_index=True).set_index('time')
    if not summary.index.is_unique:
        raise ValueError('分钟时间重复')
    selected = summary.loc[[row[0] for row in value['minutes']], MIDPOINT_COLUMNS]
    extra = json.loads(selected.to_json(orient='values', double_precision=4))
    value['minutes'] = [row + addition for row, addition in zip(value['minutes'], extra)]
    value['markers'] = markers
    return value


def upgrade(output):
    """先全部成功计算，再替换报告；旧报告及原生成源码已单独归档。"""
    manifest = read_json(output / 'manifest.json')
    if manifest.get('line3_upgrade'):
        raise ValueError('已经增补Line3，拒绝重复追加列')
    original = json.loads(gzip.decompress((output / 'payload.json.gz').read_bytes()))
    if file_digest(output / 'payload.json.gz') != manifest['payload_sha256']:
        raise ValueError('原载荷哈希不符')
    data = copy.deepcopy(original)
    markers = markers_from_decisions(data, manifest)
    changed_markers = 0
    for key, encoded in original['series'].items():
        value = unpack(encoded)
        old_open = [(row['session'], row['line'], row['value']) for row in value['markers'] if row['kind'] == '开仓决策']
        new_open = [(row['session'], row['line'], row['value']) for row in markers[key] if row['kind'] == '开仓决策']
        changed_markers += sum(a != b for a, b in zip(old_open, new_open))
        data['series'][key] = pack(upgrade_series(output, value, markers[key]))
        print(f'LINE3 {key} days={len(value["days"])}', flush=True)
    data['minute_columns'] += MIDPOINT_COLUMNS
    data['line3_definition'] = '(Line1 - Line2) / 2; same-time target-quantity midquote; not executable'
    payload = gzip.compress(json.dumps(data, ensure_ascii=False, separators=(',', ':')).encode(), mtime=0)
    (output / 'payload.json.gz').write_bytes(payload)
    if 'capital_policy' in data:
        render_period(output, data, source_path(next(iter(manifest['source_reports'].values()))['path']))
    else:
        render(output, data)
    manifest['line3_upgrade'] = dict(original_manifest='before-line3-manifest.json',
        original_sources='before-line3-sources.json.gz',
        source_sha256={name: file_digest(Path(__file__).with_name(name)) for name in SOURCES},
        corrected_opening_markers=changed_markers, method='pointwise midpoint then minute quantiles')
    manifest.update(report_sha256=file_digest(output / 'report.html'),
                    payload_sha256=file_digest(output / 'payload.json.gz'))
    (output / 'manifest.json').write_bytes((json.dumps(manifest, ensure_ascii=False, indent=2)+'\n').encode())
    print(f'DONE {output.name} series={len(data["series"])} corrected_markers={changed_markers}', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('reports', nargs='+', type=Path)
    for output in parser.parse_args().reports:
        upgrade(output)
