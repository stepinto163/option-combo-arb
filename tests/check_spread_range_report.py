"""真实IM2512源盘口→分析文件→Edge页面核验；不能用模拟夹具替代这条链路。"""
import base64
import bisect
import csv
import gzip
import json
import math
import sys
from pathlib import Path

from playwright.sync_api import sync_playwright

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from analyze_spread_range import timestamp
from spread_observations import file_digest, source_path


def load_json(path):
    return json.loads(path.read_text(encoding='utf8'))


def scalar_quote(rows, position, side, quantity):
    """独立从原字段累加价量，不调用绘图的向量计算。"""
    remaining, cost = quantity, 0
    for level in range(1, 6):
        row = rows[position]
        take = min(remaining, int(row[f'{side}_volume_{level}']))
        cost += take * float(row[f'{side}_price_{level}'])
        remaining -= take
    return cost / quantity if remaining == 0 else None


def verify_source(report, output):
    """独立检查开平两日的决定时刻及确定性抽样，回查原始三腿CSV。"""
    statistics = load_json(output / 'statistics.json')
    metadata = load_json(report / 'run-metadata.json')
    symbols = ['IM2512', 'MO2512-C-7400', 'MO2512-P-7400']
    checks = 0
    for day in ('20250918', '20251021'):
        javascript = (output / '_days' / f'{day}.js').read_text(encoding='utf8')
        packed = json.loads(javascript.split('=', 1)[1].rstrip(';\n'))
        observations = json.loads(gzip.decompress(base64.b64decode(packed)))
        source, times = [], []
        for symbol in symbols:
            item = next(item for item in metadata['inputs'] if item['symbol'] == symbol and item['day'] == day)
            with source_path(item['path']).open(encoding='utf-8-sig', newline='') as stream:
                rows = list(csv.DictReader(stream))
            source.append(rows)
            times.append([timestamp(day, row['exch_time'].split(' ')[1]) for row in rows])
        chosen = observations[::max(1, len(observations) // 100)]
        chosen += [row for row in observations if row[0] in [statistics['opening_ms'], statistics['closing_ms']]]
        for observed in chosen:
            positions = [bisect.bisect_right(stamps, observed[0]) - 1 for stamps in times]
            if min(positions) < 0:
                assert int(observed[3]) & 32
                continue
            for number, sides in [(1, ('ask', 'bid', 'ask')), (2, ('bid', 'ask', 'bid'))]:
                prices = [scalar_quote(rows, position, side, quantity)
                          for rows, position, side, quantity in zip(source, positions, sides, (1, 2, 2))]
                if any(price is None for price in prices):
                    assert observed[number] is None
                    continue
                future, call, put = prices
                expected = 7400 + call - put - future if number == 1 else future - 7400 - call + put
                assert math.isclose(expected, observed[number], abs_tol=1e-4), (day, observed, expected)
                checks += 1
    return checks


def verify_browser(output):
    """实际点击选线、全点详情、窗口缩放与移动端，留截图供人工复核。"""
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge', headless=True)
        page = browser.new_page(viewport={'width': 1500, 'height': 1100})
        errors = []
        page.on('pageerror', lambda error: errors.append(str(error)))
        page.goto((output / 'report.html').as_uri())
        page.wait_for_function("document.getElementById('chart').data?.length > 0")
        page.wait_for_function("document.querySelectorAll('#dailyChart .js-fill').length >= 2")
        assert 'IM2512' in page.locator('h1').inner_text()
        page.locator('#focus').click()
        page.locator('#line2').uncheck()
        page.wait_for_function("!document.getElementById('chart').data.some(t=>t.name==='Line2')")
        page.locator('#line2').check()
        page.locator('#day').select_option('20250918')
        page.wait_for_function("document.getElementById('status').textContent.startsWith('单日全部')")
        assert page.evaluate("document.getElementById('chart').data[0].x.length > 10000")
        page.locator('#invalid').check()
        page.wait_for_function("document.getElementById('chart').data.some(t=>t.name.includes('条件未满足'))")
        page.locator('#fit').click()
        assert page.evaluate("document.getElementById('chart').layout.yaxis.range.every(Number.isFinite)")
        page.locator('#invalid').uncheck()
        page.locator('#all').click()
        page.wait_for_function("document.getElementById('status').textContent.startsWith('全区间')")
        page.locator('#band').check()
        page.wait_for_function("document.getElementById('chart').data.some(t=>t.fill==='tonexty')")
        page.wait_for_function("document.querySelectorAll('#chart .js-fill').length >= 2")
        page.locator('#band').uncheck()
        screenshot = Path(__file__).resolve().parents[1] / 'build' / 'IM2512-spread-range.png'
        page.screenshot(path=str(screenshot), full_page=False)
        page.locator('#dailyChart').screenshot(path=str(screenshot.with_name('IM2512-spread-daily.png')))
        page.set_viewport_size({'width': 390, 'height': 844})
        page.wait_for_timeout(300)
        assert page.evaluate('document.documentElement.scrollWidth <= innerWidth')
        assert not errors, errors
        browser.close()


def main():
    output = Path(sys.argv[1]).resolve()
    manifest = load_json(output / 'manifest.json')
    report = Path(manifest['original_report'])
    for name, digest in manifest['evidence_sha256'].items():
        assert file_digest(report / name) == digest
    assert file_digest(output / 'report.html') == manifest['report_sha256']
    assert file_digest(output / 'statistics.json') == manifest['statistics_sha256']
    assert file_digest(output / 'minutes.csv') == manifest['minute_sha256']
    assert len(manifest['days']) == 59 and len(manifest['sources']) == 177
    for day in manifest['days']:
        assert file_digest(output / day['file']) == day['sha256']
    for name, digest in manifest['generator_sha256'].items():
        assert file_digest(Path(__file__).resolve().parents[1] / 'tools' / name) == digest
    checks = verify_source(report, output)
    verify_browser(output)
    print(f'PASS real source checks={checks}; 59 days; archived evidence unchanged; Edge interactions and mobile layout')


if __name__ == '__main__':
    main()
