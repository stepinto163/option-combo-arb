"""实际源CSV→价格对照HTML→Edge双图、公式、条件标记及时间轴验收。"""
import csv
import datetime as dt
import hashlib
import json
import math
from pathlib import Path
import sys

from playwright.sync_api import sync_playwright

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'tools'))
from plot_backtest import local_path

report = root / 'docs/reports/2026-05-11-probability-10ms'
metadata = json.loads((report / 'run-metadata.json').read_text(encoding='utf8'))
html = (report / 'price-comparison.html').read_text(encoding='utf8')
data, _ = json.JSONDecoder().raw_decode(html.split('const DATA = ', 1)[1])
manifest = json.loads((report / 'price-comparison-metadata.json').read_text(encoding='utf8'))
assert hashlib.sha256((report / 'price-comparison.html').read_bytes()).hexdigest() == manifest['interactive_sha256']
expected = {}
for observed in ['2026-05-11T09:30:30.600000', '2026-05-11T09:30:44.100000']:
    books = {}
    for item in metadata['inputs']:
        if item['day'] != '20260511' or item['symbol'] not in ['IM2606', 'MO2606-C-8700', 'MO2606-P-8700']:
            continue
        with local_path(item['path']).open(encoding='utf-8-sig', newline='') as stream:
            for row in csv.DictReader(stream):
                if dt.datetime.fromisoformat(row['exch_time']) > dt.datetime.fromisoformat(observed):
                    break
                books[item['symbol']] = row
    future, call, put = [books[name] for name in ['IM2606', 'MO2606-C-8700', 'MO2606-P-8700']]
    values = dict(future_bid=float(future['bid_price_1']), future_ask=float(future['ask_price_1']),
                  synthetic_bid=8700 + float(call['bid_price_1']) - float(put['ask_price_1']),
                  synthetic_ask=8700 + float(call['ask_price_1']) - float(put['bid_price_1']))
    values['line1'] = values['synthetic_bid'] - values['future_ask']
    values['line2'] = values['future_bid'] - values['synthetic_ask']
    point = data[0]['time'].index(observed)
    for name, value in values.items():
        assert math.isclose(data[0][name][point], value, abs_tol=1e-8), (observed, name)
    expected[observed] = values
assert data[0]['flags1'][data[0]['time'].index('2026-05-11T09:30:30.600000')] & 4
assert math.isclose(expected['2026-05-11T09:30:44.100000']['line1'], 7.6, abs_tol=1e-8)
count = 0
for cycle in data:
    for index, time in enumerate(cycle['time']):
        if cycle['future_bid'][index] is None:
            assert all(cycle[key][index] is None for key in ['future_ask', 'synthetic_bid', 'synthetic_ask', 'line1', 'line2'])
            continue
        assert math.isclose(cycle['synthetic_bid'][index] - cycle['future_ask'][index], cycle['line1'][index], abs_tol=1e-8)
        assert math.isclose(cycle['future_bid'][index] - cycle['synthetic_ask'][index], cycle['line2'][index], abs_tol=1e-8)
        count += 1
assert count == manifest['price_line_checks']

with sync_playwright() as playwright:
    browser = playwright.chromium.launch(channel='msedge', headless=True)
    page = browser.new_page(viewport={'width': 1500, 'height': 1200}, timezone_id='Asia/Shanghai')
    errors = []
    page.on('pageerror', lambda error: errors.append(str(error)))
    page.goto((report / 'price-comparison.html').as_uri(), timeout=60000)
    page.wait_for_function("document.getElementById('chart').data?.length === 6")
    chart = "document.getElementById('chart')"
    assert page.evaluate(f"{chart}.data.slice(0,4).every(trace=>trace.yaxis==='y') && {chart}.data.slice(4).every(trace=>trace.yaxis==='y2')")
    assert page.evaluate(f"{chart}.data.every(trace=>trace.x.length===DATA[0].time.length)")
    assert page.evaluate(f"{chart}.data[4].marker.symbol[DATA[0].time.indexOf('2026-05-11T09:30:30.600000')]==='x'")
    assert '定时退出' in page.locator('#selection').inner_text()
    page.screenshot(path=str(root / 'build/price-comparison-open.png'), full_page=True)
    initial = page.evaluate(f'{chart}._fullLayout.xaxis.range')
    page.locator('#next').click()
    page.wait_for_function(f'(previous)=>{chart}._fullLayout.xaxis.range[0]!==previous[0]', arg=initial)
    page.locator('#window').select_option('30')
    page.wait_for_function(f"new Date({chart}._fullLayout.xaxis.range[1])-new Date({chart}._fullLayout.xaxis.range[0])===30000")
    page.wait_for_function(f"+new Date({chart}._fullLayout.xaxis.range[0])===+new Date(DATA[0].opening)-15000")
    page.locator('#chart').scroll_into_view_if_needed()
    position = page.evaluate("""([time,value])=>{
        const chart=document.getElementById('chart'), box=chart.getBoundingClientRect();
        return {x:box.x+chart._fullLayout.xaxis._offset+chart._fullLayout.xaxis.d2p(time),y:box.y+chart._fullLayout.yaxis._offset+chart._fullLayout.yaxis.d2p(value)};
    }""", ['2026-05-11T09:30:44.100000', expected['2026-05-11T09:30:44.100000']['future_bid']])
    page.mouse.move(position['x'], position['y'])
    page.wait_for_function("document.querySelector('.hoverlayer').textContent.includes('实际期货买一')")
    page.screenshot(path=str(root / 'build/price-comparison-hover.png'), full_page=True)
    page.locator('#close').click()
    page.wait_for_function(f"String({chart}._fullLayout.xaxis.range[0]).includes('2026-05-12')")
    page.locator('#all').click()
    page.wait_for_function(f"+new Date({chart}._fullLayout.xaxis.range[0])===+new Date(DATA[0].time[0])")
    page.locator('#chart').scroll_into_view_if_needed()
    before = page.evaluate(f'{chart}._fullLayout.xaxis.range')
    box = page.locator('.rangeslider-grabarea-min').first.bounding_box()
    page.mouse.move(box['x']+box['width']/2, box['y']+box['height']/2)
    page.mouse.down()
    page.mouse.move(box['x']+box['width']/2+130, box['y']+box['height']/2, steps=10)
    page.mouse.up()
    page.wait_for_function(f'(previous)=>{chart}._fullLayout.xaxis.range[0]!==previous[0]', arg=before)
    page.locator('#cycle').select_option('2')
    page.wait_for_function("document.getElementById('selection').textContent.includes('价差触发退出')")
    page.locator('#cycle').select_option('3')
    page.wait_for_function("document.getElementById('close').disabled")
    assert '尚未退出' in page.locator('#selection').inner_text()
    # 从真实HTML操作每个开关，检查曲线、时间窗口和周期切换后的状态。
    page.locator('#cycle').select_option('0')
    page.wait_for_function("document.getElementById('selection').textContent.includes('周期1')")
    keys = ['future_bid', 'future_ask', 'synthetic_bid', 'synthetic_ask', 'line1', 'line2']
    for index, key in enumerate(keys):
        before = page.evaluate(f'{chart}._fullLayout.xaxis.range')
        page.locator(f'[data-line="{key}"]').uncheck()
        page.wait_for_function(f'{chart}.data[{index}].visible===false')
        assert page.evaluate(f'{chart}._fullLayout.xaxis.range') == before
        page.locator(f'[data-line="{key}"]').check()
        page.wait_for_function(f'{chart}.data[{index}].visible===true')
    presets = {'none': [], 'future': [0, 1], 'synthetic': [2, 3], 'line1': [4], 'line2': [5],
               'compare1': [1, 2, 4], 'compare2': [0, 3, 5], 'all': list(range(6))}
    for name, indices in presets.items():
        page.locator(f'[data-preset="{name}"]').click()
        page.wait_for_function(f'(indices)=>{chart}.data.every((trace,index)=>trace.visible===indices.includes(index))', arg=indices)
        assert [page.locator(f'[data-line="{key}"]').is_checked() for key in keys] == [index in indices for index in range(6)]
    all_lines_lower = page.evaluate(f'{chart}._fullLayout.yaxis2.range[0]')
    page.locator('[data-preset="compare1"]').click()
    page.wait_for_function(f'(previous)=>{chart}.data[5].visible===false && {chart}._fullLayout.yaxis2.range[0]>previous', arg=all_lines_lower)
    page.screenshot(path=str(root / 'build/price-comparison-selected.png'), full_page=True)
    page.locator('#next').click()
    page.locator('#cycle').select_option('2')
    page.wait_for_function("document.getElementById('selection').textContent.includes('周期3')")
    page.wait_for_function(f'{chart}.data[0].x.length===DATA[2].time.length')
    assert page.evaluate(f'{chart}.data.map(trace=>trace.visible)') == [False, True, True, False, True, False]
    page.locator('[data-preset="none"]').click()
    page.wait_for_function(f'{chart}.data.every(trace=>trace.visible===false)')
    assert '隐藏全部六条' in page.locator('#visible-lines').inner_text()
    page.locator('[data-preset="all"]').click()
    page.wait_for_function(f'{chart}.data.every(trace=>trace.visible===true)')
    page.goto((report / 'report.html').as_uri(), timeout=60000)
    page.locator('a[href="price-comparison.html"]').click()
    page.wait_for_function("document.getElementById('chart').data?.length === 6")
    assert not errors, errors
    browser.close()
print(f'PASS {count} price/Line identities; source bid/ask checks; Edge hover, range/slider, six visibility controls, eight presets, rescaling and persistence across cycles')
