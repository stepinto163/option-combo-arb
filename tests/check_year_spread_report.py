"""全年图真实数据验收：所有系列来源/日归档，逐档标量复算，Edge实际交互。"""
import base64
import bisect
import csv
import gzip
import hashlib
import json
import math
from pathlib import Path
import sys

from playwright.sync_api import sync_playwright
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from analyze_spread_range import timestamp
from spread_observations import file_digest, source_path

ROOT = Path(__file__).resolve().parents[1]


def read(path):
    return json.loads(path.read_text(encoding='utf8'))


def unpack(value):
    return json.loads(gzip.decompress(base64.b64decode(value)))


def archive_rows(output, key, day):
    path = output / '_days' / key / f'{day}.js'
    payload = json.loads(path.read_text(encoding='utf8').split('=', 1)[1].rstrip(';\n'))
    assert payload['key'] == f'{key}/{day}'
    return unpack(payload['compressed'])


def scalar_price(rows, index, side, quantity):
    """与向量实现分离，独立按真实五档数量逐级凑足目标。"""
    remaining, amount = quantity, 0.0
    for level in range(1, 6):
        quantity_here = max(0, int(rows[index][f'{side}_volume_{level}']))
        take = min(remaining, quantity_here)
        if take:
            amount += take * float(rows[index][f'{side}_price_{level}'])
            remaining -= take
    return amount / quantity if remaining == 0 else None


def verify_series_prices(output, key, payload, metadata):
    """每条系列取真实开仓日，包含1份/2份和两个方向；不预先补价格。"""
    day = payload['statistics']['cycles'][0]['open_day']
    symbol, strike, units = key.split('/')
    strike, units = int(strike), int(units)
    names = [symbol, f"{metadata['market_universe']['option_month']}-C-{strike}", f"{metadata['market_universe']['option_month']}-P-{strike}"]
    books, times = [], []
    for name in names:
        item = next(row for row in metadata['inputs'] if row['day'] == day and row['symbol'] == name)
        path = source_path(item['path'])
        assert file_digest(path) == item['sha256']
        with path.open(encoding='utf-8-sig', newline='') as stream:
            values = list(csv.DictReader(stream))
        books.append(values)
        times.append([timestamp(day, row['exch_time'].split(' ')[1]) for row in values])
    samples = [row for row in archive_rows(output, key, day) if row[3] == 0 and row[4] == 0]
    samples = samples[::max(1, len(samples) // 25)]
    assert samples, (key, day)
    checked = 0
    for sample in samples:
        indexes = [bisect.bisect_right(stamps, sample[0]) - 1 for stamps in times]
        assert min(indexes) >= 0
        for number, sides in ((1, ('ask', 'bid', 'ask')), (2, ('bid', 'ask', 'bid'))):
            prices = [scalar_price(book, index, side, quantity) for book, index, side, quantity in zip(books, indexes, sides, (units, 2 * units, 2 * units))]
            assert all(value is not None for value in prices)
            future, call, put = prices
            expected = strike + call - put - future if number == 1 else future - strike - call + put
            assert math.isclose(sample[number], expected, abs_tol=1e-4), (key, day, sample, expected)
            checked += 1
    return checked


def verify_generation_sources(output, manifest):
    """旧行情生成与本次图形增补分开追溯，不把新模板当作历史执行源码。"""
    candles = manifest.get('candle_upgrade')
    candle_sources = {}
    if candles:
        candle_sources = json.loads(gzip.decompress((output / candles['original_sources']).read_bytes()))
        before = read(output / candles['original_manifest'])
        assert before['line3_upgrade'] == manifest['line3_upgrade']
        for name, expected in candles['source_sha256'].items():
            assert file_digest(ROOT / 'tools' / name) == expected
    upgrade = manifest.get('line3_upgrade')
    if upgrade:
        archive = json.loads(gzip.decompress((output / upgrade['original_sources']).read_bytes()))
        previous = read(output / upgrade['original_manifest'])
        assert previous['generator_sha256'] == manifest['generator_sha256']
        for name, expected in manifest['generator_sha256'].items():
            assert hashlib.sha256(base64.b64decode(archive[name])).hexdigest() == expected
        for name, expected in upgrade['source_sha256'].items():
            raw = base64.b64decode(candle_sources[name]) if candles else (ROOT / 'tools' / name).read_bytes()
            assert hashlib.sha256(raw).hexdigest() == expected
        return
    for name, expected in manifest['generator_sha256'].items():
        snapshot = manifest.get('source_snapshots', {}).get(name)
        raw = gzip.decompress((output / snapshot).read_bytes()) if snapshot else (ROOT / 'tools' / name).read_bytes()
        assert hashlib.sha256(raw).hexdigest() == expected


def verify_data(output):
    """核对243日及全部117个周期归属，不把末仓丢弃或把不同份数合并。"""
    manifest = read(output / 'manifest.json')
    assert manifest['state'] == 'completed' and manifest['trading_days'] == 243
    assert file_digest(output / 'report.html') == manifest['report_sha256']
    assert file_digest(output / 'payload.json.gz') == manifest['payload_sha256']
    verify_generation_sources(output, manifest)
    data = json.loads(gzip.decompress((output / 'payload.json.gz').read_bytes()))
    assert len(data['segments']) == 5 and len(data['series']) == 40 and len(data['cycles']) == 117
    assert sum(row['flat_verified'] != '1' for row in data['cycles']) == 1
    assert {row['units'] for row in data['cycles']} == {'1', '2'}
    assert {row['direction'] for row in data['cycles']} == {'sell_synthetic', 'buy_synthetic'}
    metadata, original = {}, []
    for symbol, info in manifest['source_reports'].items():
        folder = source_path(info['path'])
        for name, expected in info['hashes'].items():
            assert file_digest(folder / name) == expected
        metadata[symbol] = read(folder / 'run-metadata.json')
        with (folder / 'cycles.csv').open(encoding='utf8', newline='') as stream:
            original += [(symbol, row) for row in csv.DictReader(stream)]
    for symbol, row in original:
        copied = next(item for item in data['cycles'] if item['symbol'] == symbol and item['session'] == row['session'])
        assert all(copied[key] == value for key, value in row.items())
    count = 0
    for key, encoded in data['series'].items():
        payload = unpack(encoded)
        assert key == payload['key']
        assert len(payload['days']) == len(payload['statistics']['daily'])
        assert payload['statistics']['points'] == sum(row['points'] for row in payload['days'])
        for day in payload['days']:
            assert day['day'].startswith('2025') and file_digest(output / day['path']) == day['sha256']
        count += verify_series_prices(output, key, payload, metadata[key.split('/')[0]])
    return data, count


def wait_series(page, key):
    page.wait_for_function("key => shown.length===1 && shown[0].key===key && document.getElementById('chart').data?.some(t=>t.name?.includes(key.split('/')[0])) && document.getElementById('status').textContent.startsWith('分钟总览')", arg=key)


def verify_browser(output, data):
    """单个Edge实例依次核验；不并行渲染全年全部系列。"""
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge', headless=True)
        page = browser.new_page(viewport={'width':1500, 'height':1250})
        errors = []
        page.on('pageerror', lambda error: errors.append(str(error)))
        page.goto((output / 'report.html').as_uri())
        page.wait_for_function("shown.length===5 && document.getElementById('status').textContent.startsWith('分钟总览')")
        if page.locator('#chartMode').count():
            page.locator('#chartMode').select_option('median')
        assert page.locator('#day option').count() == 244
        assert page.locator('#cycleRows tr').count() == 117
        page.screenshot(path=str(ROOT / 'build/year-spread-overview.png'))
        for segment in data['segments']:
            page.locator('#segment').select_option(segment['symbol'])
            wait_series(page, segment['default_key'])
            assert page.locator('#series option').count() == len(segment['keys'])
        verify_focus_controls(page)
        two = next(row for row in data['cycles'] if row['units'] == '2')
        page.locator('#segment').select_option(two['symbol'])
        page.locator('#series').select_option(two['key'])
        wait_series(page, two['key'])
        assert '2份' in page.locator('#selectionNote').inner_text()
        page.locator('#segment').select_option('IM2603')
        wait_series(page, 'IM2603/7000/1')
        page.locator('[data-cycle="IM2603/1"]').click()
        page.wait_for_function("selectedCycle?.symbol==='IM2603'")
        assert '期末未平' in page.locator('#cards').inner_text()
        assert page.evaluate("document.getElementById('chart').data.filter(t=>t.name==='平仓决策').every(t=>t.x.length===0)")
        page.screenshot(path=str(ROOT / 'build/year-spread-unclosed.png'))
        page.locator('#year').click()
        page.wait_for_function("shown.length===5 && document.getElementById('status').textContent.startsWith('分钟总览')")
        page.set_viewport_size({'width':390, 'height':844})
        page.wait_for_function('document.documentElement.scrollWidth <= innerWidth')
        page.screenshot(path=str(ROOT / 'build/year-spread-mobile.png'))
        assert not errors, errors
        browser.close()


def verify_focus_controls(page):
    """复现原IM2512图的重点持仓，再检查日全点、隐藏线和缩放。"""
    page.locator('#segment').select_option('IM2512')
    wait_series(page, 'IM2512/7400/1')
    page.locator('[data-cycle="IM2512/2"]').click()
    page.wait_for_function("selectedCycle?.symbol==='IM2512' && selectedCycle.session==='2'")
    assert '7.20' in page.locator('#cards').inner_text()
    page.screenshot(path=str(ROOT / 'build/year-spread-focus.png'))
    page.locator('#line2').uncheck()
    page.wait_for_function("!document.getElementById('chart').data.some(t=>t.name?.startsWith('Line2'))")
    page.locator('#line2').check()
    page.locator('#day').select_option('IM2512/7400/1/20250918')
    page.wait_for_function("document.getElementById('status').textContent.startsWith('单日全部')")
    assert page.evaluate("document.getElementById('chart').data[0].x.length > 10000")
    page.locator('#invalid').check()
    page.wait_for_function("document.getElementById('chart').data.some(t=>t.name?.includes('条件未满足'))")
    page.locator('#fit').click()
    page.locator('#all').click()
    page.wait_for_function("document.getElementById('status').textContent.startsWith('分钟总览')")
    page.locator('#band').check()
    page.wait_for_function("document.querySelectorAll('#chart .js-fill').length >= 2")
    page.locator('#band').uncheck()


if __name__ == '__main__':
    output = Path(sys.argv[1]).resolve()
    data, count = verify_data(output)
    print(f'DATA PASS {count} independent raw-price checks', flush=True)
    verify_browser(output, data)
    print(f'PASS 243 days / 40 series / 117 cycles; {count} independent raw-price checks; all day hashes and Edge controls')
