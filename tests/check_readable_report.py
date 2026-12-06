"""使用真实报告及源CSV验证逐点展示，并在Edge中操作滑块、缩放和悬停。"""
from pathlib import Path
from playwright.sync_api import sync_playwright
import csv
import datetime as dt
import json
import math
import sys

root = Path.cwd()
sys.path.insert(0, str(root / 'tools'))
from plot_backtest import local_path
report = root / 'docs/reports/2026-05-11-probability-10ms'
metadata = json.loads((report / 'run-metadata.json').read_text(encoding='utf8'))
# 从真实源文件分别寻找截至观察时点的最后一张盘口，不手工补充上游字段。
observed = '2026-05-11T09:30:30.600000'
books = {}
for item in metadata['inputs']:
    if item['day'] != '20260511' or item['symbol'] not in ('IM2606', 'MO2606-C-8700', 'MO2606-P-8700'):
        continue
    with local_path(item['path']).open(encoding='utf-8-sig', newline='') as handle:
        for row in csv.DictReader(handle):
            if dt.datetime.fromisoformat(row['exch_time']) > dt.datetime.fromisoformat(observed):
                break
            books[item['symbol']] = row
future, call, put = [books[name] for name in ('IM2606', 'MO2606-C-8700', 'MO2606-P-8700')]
assert int(call['bid_volume_1']) == 1
expected = 8700 + float(call['bid_price_1']) - float(put['ask_price_1']) - float(future['ask_price_1'])

with sync_playwright() as p:
    browser = p.chromium.launch(channel='msedge', headless=True)
    page = browser.new_page(viewport={'width': 1440, 'height': 1100}, timezone_id='Asia/Shanghai')
    errors = []
    page.on('pageerror', lambda error: errors.append(str(error)))
    page.goto((report / 'spread-interactive.html').as_uri(), timeout=60000)
    page.wait_for_function("document.querySelectorAll('#facts tr').length === 7", timeout=60000)
    with (report / 'cycles.csv').open(encoding='utf8', newline='') as stream:
        cycles = list(csv.DictReader(stream))
    with (report / 'orders.csv').open(encoding='utf8', newline='') as stream:
        orders = list(csv.DictReader(stream))
    for index, cycle in enumerate(cycles):
        page.locator('#cycle').select_option(str(index))
        page.wait_for_function('(n) => selected === n && document.querySelector("#direction").textContent.includes(DATA[n].entry_line + " ≥ 5")', arg=index)
        panel = page.locator('#direction').inner_text()
        opening_orders = [row for row in orders if row['session'] == cycle['session'] and row['action'] == 'submit' and row['offset'] == '0'][:3]
        assert [row['side'] for row in opening_orders] == ['buy', 'sell', 'buy']
        assert '实际开仓：方向1：买期货／卖合成期货' in panel
        assert '买Future、卖Call、买Put' in panel
        assert 'K + Call bid − Put ask − Future ask' in panel
        assert 'Future bid − K − Call ask + Put bid' in panel
        if cycle['exit_reason'] == 'schedule':
            assert '定时退出，不代表价差达到平仓阈值' in panel
        elif cycle['exit_reason'] == 'spread':
            assert '平仓价差达到当时阈值' in panel
        else:
            assert '尚未触发平仓' in panel
    # 当前历史四批都是方向1；方向2的映射单独检查，不冒称历史出现了该成交。
    reverse = page.evaluate("directionInfo({direction:'buy_synthetic'})")
    assert reverse['entry']['legs'] == '卖Future、买Call、卖Put'
    assert reverse['entry']['formula'] == 'Future bid − K − Call ask + Put bid'
    page.locator('#cycle').select_option('0')
    page.wait_for_function("document.querySelectorAll('#facts tr').length === 7")
    chart = "document.getElementById('chart')"
    def bounds():
        return page.evaluate(f'{chart}.layout.xaxis.range')
    def changed(before):
        page.wait_for_function(f'(expected) => {chart}.layout.xaxis.range.some((value, index) => +new Date(value) !== +new Date(expected[index]))', arg=before)
    def equal_range(expected):
        page.wait_for_function(f'(expected) => {chart}.layout.xaxis.range.every((value, index) => +new Date(value) === +new Date(expected[index]))', arg=expected)
    def settled_rows(count):
        page.wait_for_function(f"document.querySelectorAll('#facts tr').length === {count}")
    def drag(locator, offset):
        box = page.locator(locator).first.bounding_box()
        page.mouse.move(box['x'] + box['width'] / 2, box['y'] + box['height'] / 2)
        page.mouse.down()
        page.mouse.move(box['x'] + box['width'] / 2 + offset, box['y'] + box['height'] / 2, steps=10)
        page.mouse.up()
    initial = bounds()
    assert (dt.datetime.fromisoformat(initial[1]) - dt.datetime.fromisoformat(initial[0])).total_seconds() == 600
    assert '09:30' in initial[0]
    assert page.evaluate(f'{chart}.layout.xaxis.rangeslider.visible')
    assert page.evaluate(f'{chart}.data[0].x.length === DATA[0].time.length')
    actual = page.evaluate("""time => {
        const data = DATA[0], index = data.time.indexOf(time);
        const trace = document.getElementById('chart').data[0];
        return {raw: trace.y[index], qualified: data.entry[index], flag: data.entry_flags[index], symbol: trace.marker.symbol[index], reason: trace.customdata[index][0]};
    }""", observed)
    assert math.isclose(actual['raw'], expected, abs_tol=1e-8)
    assert actual['qualified'] is None and actual['flag'] == 4
    assert actual['symbol'] == 'square-open' and '数量不足' in actual['reason']
    # 已解释的61个时点全部显示，包括原先被隐藏的24个。
    assert page.evaluate("""() => {
        const data = DATA[0];
        const indices = data.time.map((_, i) => i).filter(i => data.time[i] >= '2026-05-11T09:30:29.100000' && data.time[i] <= '2026-05-11T09:30:59.100000');
        return indices.length === 61 && indices.every(i => data.raw_entry[i] !== null) && indices.filter(i => data.entry_flags[i] === 0).length === 37;
    }""")
    page.screenshot(path=str(root / 'build/readable-open.png'), full_page=True)
    page.locator('#next').click()
    changed(initial)
    page.locator('#previous').click()
    equal_range(initial)
    page.locator('#window').select_option('30')
    page.wait_for_function(f"new Date({chart}.layout.xaxis.range[1]) - new Date({chart}.layout.xaxis.range[0]) === 30000")
    # 实际鼠标悬停在此前隐藏的数量不足报价上。
    page.locator('#chart').scroll_into_view_if_needed()
    position = page.evaluate("""([time, value]) => {
        const chart = document.getElementById('chart'), box = chart.getBoundingClientRect();
        return {x: box.x + chart._fullLayout.xaxis._offset + chart._fullLayout.xaxis.d2p(time), y: box.y + chart._fullLayout.yaxis._offset + chart._fullLayout.yaxis.d2p(value)};
    }""", [observed, expected])
    page.mouse.move(position['x'], position['y'])
    page.wait_for_function("document.querySelector('.hoverlayer').textContent.includes('数量不足')")
    page.screenshot(path=str(root / 'build/readable-point-hover.png'), full_page=True)
    page.locator('#zoom').click()
    before = bounds()
    box = page.locator('.nsewdrag').first.bounding_box()
    page.mouse.move(box['x'] + box['width'] * .25, box['y'] + box['height'] * .2)
    page.mouse.down()
    page.mouse.move(box['x'] + box['width'] * .75, box['y'] + box['height'] * .8, steps=12)
    page.mouse.up()
    changed(before)
    page.locator('#reset').click()
    equal_range(before)
    page.locator('#close').click()
    settled_rows(13)
    page.screenshot(path=str(root / 'build/readable-close.png'), full_page=True)
    # 验证原先仅孤立出现的平仓点现在确实有标记。
    assert page.evaluate(f"{chart}.data[0].marker.symbol[DATA[0].time.indexOf('2026-05-12T14:49:55.900000')].startsWith('circle')")
    page.locator('#all').click()
    settled_rows(19)
    assert page.evaluate(f"{chart}.data.slice(0,2).every(trace => trace.x.length === DATA[0].time.length && trace.marker.symbol.length === trace.x.length)")
    full = bounds()
    drag('.rangeslider-grabarea-min', 120)
    changed(full)
    before = bounds()
    drag('.rangeslider-grabarea-max', -120)
    changed(before)
    before = bounds()
    drag('.rangeslider-slidebox', 30)
    changed(before)
    page.screenshot(path=str(root / 'build/readable-slider.png'), full_page=True)
    page.locator('#reset').click()
    equal_range(full)
    page.screenshot(path=str(root / 'build/readable-all.png'), full_page=True)
    page.locator('#cycle').select_option('3')
    page.locator('#close').click()
    page.wait_for_function("document.getElementById('caption').textContent.includes('尚未触发平仓')")
    page.locator('#open').click()
    settled_rows(7)
    page.goto((report / 'report.html').as_uri())
    assert page.locator('img').count() == 4
    assert page.locator('a[href="spread-interactive.html"]').count() == 1
    assert page.evaluate('Array.from(document.images).every(image => image.complete && image.naturalWidth > 0)')
    assert not errors, errors
    browser.close()
print('PASS: real CSV -> raw/qualified points -> Edge markers/hover; 61/61 points, 24 previously hidden; 10-minute/30-second windows, slider handles/pan, zoom/reset, full cycle, unfinished cycle, report images; no JS errors')
