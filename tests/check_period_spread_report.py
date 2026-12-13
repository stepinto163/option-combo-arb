"""2026二十日图验收：真实CSV复算、原交易归属、完整事件与实际页面。"""
import gzip
import hashlib
import json
import sys
from collections import Counter
from pathlib import Path

from playwright.sync_api import sync_playwright
from check_year_spread_report import file_digest, read, unpack, verify_series_prices, wait_series
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from analyze_year_spreads import rows, timestamp
from analyze_period_spreads import load_period

ROOT = Path(__file__).resolve().parents[1]


def verify_events(data, source, payloads):
    """所有原始订单/成交逐项匹配系列、会话、时间和事件类型，避免跨K标错。"""
    cycles = rows(source / 'cycles.csv')
    original = {row['session']: row for row in cycles}
    assert len(data['cycles']) == len(cycles) == 68
    for cycle in data['cycles']:
        assert all(cycle[key] == value for key, value in original[cycle['session']].items())
        assert cycle['flat_verified'] == '1'
    expected = []
    for name, kind in [('orders.csv', '报单'), ('fills.csv', '模拟成交')]:
        for event in rows(source / name):
            owner = original[event['session']]
            key = f"IM2606/{owner['strike']}/{owner['units']}"
            actual_kind = '撤单' if event.get('action') == 'cancel' else kind
            expected.append((key, event['session'], timestamp(event['day'], event['time']), actual_kind))
    actual = [(key, row['session'], row['time'], row['kind']) for key, value in payloads.items() for row in value['events']]
    assert Counter(expected) == Counter(actual)
    decisions = rows(source / 'decisions.csv')
    for key, value in payloads.items():
        for marker in value['markers']:
            kind = '0' if marker['kind'] == '开仓决策' else '1'
            source_row = next(row for row in decisions if row['session'] == marker['session'] and row['kind'] == kind and row['issue'] == 'valid')
            assert marker['time'] == timestamp(source_row['day'], source_row['time'])
            assert marker['value'] == float(source_row['line_points'])
            assert marker['line'] == (1 if source_row['direction'] == 'sell_synthetic' else 2)
            assert key == f"IM2606/{original[marker['session']]['strike']}/1"
    return len(actual)


def verify_data(output):
    manifest = read(output / 'manifest.json')
    assert manifest['state'] == 'completed' and manifest['trading_days'] == 20
    for name, expected in manifest['generator_sha256'].items():
        snapshot = manifest.get('source_snapshots', {}).get(name)
        if snapshot:
            assert hashlib.sha256(gzip.decompress((output / snapshot).read_bytes())).hexdigest() == expected
            assert file_digest(ROOT / 'tools' / name) == manifest['postrun_source_sha256'][name]
        else:
            assert file_digest(ROOT / 'tools' / name) == expected
    for name in ('report.html', 'payload.json.gz'):
        assert file_digest(output / name) == manifest['report_sha256' if name.endswith('html') else 'payload_sha256']
    info = manifest['source_reports']['IM2606']
    source = Path(info['path'])
    for name, expected in info['hashes'].items():
        assert file_digest(source / name) == expected
    data = json.loads(gzip.decompress((output / 'payload.json.gz').read_bytes()))
    assert len(data['segments']) == 1 and len(data['series']) == 10
    assert data['capital_policy']['initial_cents'] == 150000000
    assert data['strategy_policy']['open_threshold_points'] == 7 and data['strategy_policy']['exit_threshold_points'] == -4
    assert data['latency_ms'] == 0.5
    segment = load_period(source)
    payloads = {key: unpack(value) for key, value in data['series'].items()}
    checked = 0
    for key, value in payloads.items():
        assert len(value['days']) == len(value['statistics']['daily']) == 20
        assert value['days'][0]['day'] == '20260511' and value['days'][-1]['day'] == '20260605'
        for day in value['days']:
            assert file_digest(output / day['path']) == day['sha256']
        checked += verify_series_prices(output, key, value, segment['metadata'])
    events = verify_events(data, source, payloads)
    print(f'DATA PASS 20 days / 10 strikes / 68 cycles / {checked} raw-price checks / {events} original events', flush=True)
    return data


def verify_browser(output, data):
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge', headless=True)
        page = browser.new_page(viewport={'width':1500, 'height':1200})
        errors = []
        page.on('pageerror', lambda error: errors.append(str(error)))
        page.goto((output / 'report.html').as_uri())
        key = data['segments'][0]['default_key']
        wait_series(page, key)
        assert '2026-05-11—2026-06-05 · 20个交易日' in page.locator('#coverage').inner_text()
        assert '账户150万元' in page.locator('.notice').first.inner_text()
        assert '2025' not in page.locator('h1').inner_text()
        assert page.locator('#cycleRows tr').count() == 68 and page.locator('#day option').count() == 21
        page.locator('#segment').select_option('IM2606')
        wait_series(page, key)
        assert page.locator('#series option').count() == 10
        for series in data['series']:
            page.locator('#series').select_option(series)
            wait_series(page, series)
        verify_focus(page, data)
        page.locator('#year').click()
        wait_series(page, key)
        page.screenshot(path=str(ROOT / 'build/period-spread-overview.png'))
        page.set_viewport_size({'width':390, 'height':844})
        page.wait_for_function('document.documentElement.scrollWidth <= innerWidth')
        page.get_by_role('link', name='原资金与交易报告').click()
        page.wait_for_url('**/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/report.html')
        assert '26,467.76' in page.locator('body').inner_text()
        assert not errors, errors
        browser.close()


def verify_focus(page, data):
    # 跨日交易及未建齐即退出均能定位，不把全部68周期写成完整持仓。
    cycle = data['cycles'][0]
    page.locator(f'[data-cycle="IM2606/{cycle["session"]}"]').click()
    page.wait_for_function('session => selectedCycle?.session===session', arg=cycle['session'])
    assert page.evaluate('shown[0].key') == cycle['key']
    page.screenshot(path=str(ROOT / 'build/period-spread-focus.png'))
    page.locator('#line2').uncheck()
    page.wait_for_function("!document.getElementById('chart').data.some(t=>t.name?.startsWith('Line2'))")
    page.locator('#line2').check()
    page.locator('#day').select_option(f"{cycle['key']}/20260511")
    page.wait_for_function("document.getElementById('status').textContent.startsWith('单日全部')")
    assert page.evaluate("document.getElementById('chart').data[0].x.length > 10000")
    page.locator('#invalid').check()
    page.locator('#fit').click()
    page.locator('#all').click()
    page.wait_for_function("document.getElementById('status').textContent.startsWith('分钟总览')")
    page.locator('#band').check()
    page.wait_for_function("document.querySelectorAll('#chart .js-fill').length >= 2")
    page.locator('#band').uncheck()
    repair = next(row for row in data['cycles'] if row['reached_holding'] != '1')
    page.locator(f'[data-cycle="IM2606/{repair["session"]}"]').click()
    page.wait_for_function('session => selectedCycle?.session===session', arg=repair['session'])
    assert page.evaluate('shown[0].key') == repair['key']


if __name__ == '__main__':
    output = Path(sys.argv[1]).resolve()
    data = verify_data(output)
    verify_browser(output, data)
    print('PASS Edge all strikes, cycle focus, full-day points, line controls, mobile and original report link')
