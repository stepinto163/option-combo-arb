"""Line3真实数据及浏览器验收：既有全点、独立分位计算、开平投影及显示开关。"""
import argparse
import copy
import gzip
import json
import math
import statistics
import sys
from collections import defaultdict
from pathlib import Path

from playwright.sync_api import sync_playwright
from check_year_spread_report import unpack, archive_rows, read, verify_generation_sources, wait_series
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from spread_observations import file_digest

ROOT = Path(__file__).resolve().parents[1]


def percentile(values, fraction):
    """独立标量线性插值分位，不调用被测Pandas汇总函数。"""
    ordered = sorted(values)
    position = (len(ordered) - 1) * fraction
    lower = math.floor(position)
    upper = math.ceil(position)
    return ordered[lower] + (ordered[upper] - ordered[lower]) * (position - lower)


def verify_minutes(output, value):
    """每个固定K/份数取实际开仓日，核对每分钟中轴而非只比公式文本。"""
    day = value['statistics']['cycles'][0]['open_day']
    observations = archive_rows(output, value['key'], day)
    groups = defaultdict(lambda: [[], []])
    for time, first, second, flag1, flag2 in observations:
        sample = groups[time // 60000 * 60000]
        if first is None or second is None:
            continue
        midpoint = (first - second) / 2
        sample[1].append(midpoint)
        if flag1 == 0 and flag2 == 0:
            sample[0].append(midpoint)
    count = 0
    for row in value['minutes']:
        if row[0] not in groups:
            continue
        valid, reference = groups[row[0]]
        expected = [statistics.median(valid), percentile(valid, .1), percentile(valid, .9)] if valid else [None]*3
        expected += [statistics.median(reference) if reference else None, len(valid)]
        for actual, target in zip(row[11:], expected):
            assert actual is None if target is None else math.isclose(actual, target, abs_tol=0.00011)
        count += 1
    return count


def verify_preserved(output, data):
    """本次本机交付核对全部原11列、统计、事件、日文件列表和交易周期不变。"""
    backup = ROOT / 'build/line3-backup' / output.name / 'payload.json.gz'
    if not backup.exists():
        print('SKIP original-payload comparison: local pre-upgrade backup absent', flush=True)
        return
    previous = json.loads(gzip.decompress(backup.read_bytes()))
    assert data['cycles'] == previous['cycles']
    for key, encoded in previous['series'].items():
        original = unpack(encoded)
        current = unpack(data['series'][key])
        current['minutes'] = [row[:11] for row in current['minutes']]
        current.pop('markers')
        original.pop('markers')
        assert current == original, key
    print('PASS original Line1/2, statistics, cycles and order/fill events unchanged', flush=True)


def verify_data(output):
    manifest = read(output / 'manifest.json')
    verify_generation_sources(output, manifest)
    assert file_digest(output / 'report.html') == manifest['report_sha256']
    assert file_digest(output / 'payload.json.gz') == manifest['payload_sha256']
    data = json.loads(gzip.decompress((output / 'payload.json.gz').read_bytes()))
    verify_preserved(output, data)
    cycles = {(row['symbol'], row['session']): row for row in data['cycles']}
    count = 0
    for key, encoded in data['series'].items():
        value = unpack(encoded)
        count += verify_minutes(output, value)
        for marker in value['markers']:
            owner = cycles[key.split('/')[0], marker['session']]
            if marker['kind'] == '开仓决策':
                assert marker['line'] == (1 if owner['direction'] == 'sell_synthetic' else 2)
                assert math.isclose(marker['value'], float(owner['entry_line']), abs_tol=1e-4)
            day = owner['open_day'] if marker['kind'] == '开仓决策' else owner['close_day']
            observed = next((row for row in archive_rows(output, key, day) if row[0] == marker['time']), None)
            if observed and observed[1] is not None and observed[2] is not None:
                assert math.isclose(marker['midpoint_value'], (observed[1]-observed[2])/2, abs_tol=1e-7)
                assert marker['midpoint_flags'] == observed[3] | observed[4]
    print(f'DATA PASS {output.name}: {len(data["series"])} series / {count} independent minute checks', flush=True)
    return data


def verify_day_chart(page, key, day):
    """只显示Line3仍能看到原始点和开平投影；无效盘口以参考叉号区别。"""
    page.locator('#line1').uncheck()
    page.locator('#line2').uncheck()
    page.locator('#day').select_option(f'{key}/{day}')
    page.wait_for_function('activeDay !== null && document.getElementById("status").textContent.startsWith("单日")')
    assert page.evaluate("""() => {
      const trace = el('chart').data.find(t => t.name.startsWith('Line3 价差中轴'));
      let count = 0;
      for (const row of activeDay.rows) {
        if (row[3] !== 0 || row[4] !== 0 || row[1] === null || row[2] === null) continue;
        const i = trace.x.indexOf(stamp(row[0]));
        if (i < 0 || Math.abs(trace.y[i] - (row[1]-row[2])/2) > 1e-7) return false;
        if (++count >= 30) break;
      }
      return count > 0 && trace.line.color === '#111' && trace.line.dash === 'dashdot';
    }""")
    page.locator('#invalid').check()
    page.wait_for_function("el('chart').data.some(t=>t.name==='Line3 条件未满足')")
    page.locator('#line3').uncheck()
    page.wait_for_function("el('chart').data.every(t=>!t.name.startsWith('Line3'))")
    page.locator('#line3').check()
    page.wait_for_function("el('chart').data.some(t=>t.name.startsWith('Line3 价差中轴'))")
    page.locator('#fit').click()


def verify_browser(output, data):
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge', headless=True)
        page = browser.new_page(viewport={'width':1500, 'height':1100})
        errors = []
        page.on('pageerror', lambda error: errors.append(str(error)))
        page.goto((output / 'report.html').resolve().as_uri())
        page.wait_for_function("el('chart').data?.length > 0")
        if page.locator('#chartMode').count():
            page.locator('#chartMode').select_option('median')
        page.wait_for_function("el('chart').data?.some(t=>t.name.startsWith('Line3 价差中轴'))")
        symbol = 'IM2512' if len(data['segments']) > 1 else 'IM2606'
        segment = next(row for row in data['segments'] if row['symbol'] == symbol)
        page.locator('#segment').select_option(symbol)
        wait_series(page, segment['default_key'])
        page.locator('#band').check()
        page.wait_for_function("el('chart').data.some(t=>t.fill==='tonexty' && t.fillcolor==='rgba(0,0,0,.10)')")
        page.locator('#band').uncheck()
        key = segment['default_key']
        cycle = next(row for row in data['cycles'] if row['key'] == key)
        verify_day_chart(page, key, cycle['open_day'])
        page.locator('#all').click()
        wait_series(page, key)
        page.locator('#chart').screenshot(path=str(ROOT / 'build' / f'line3-{symbol}.png'))
        if symbol == 'IM2512':
            page.locator('[data-cycle="IM2512/33"]').click()
            page.wait_for_function("selectedCycle?.session==='33'")
            assert page.evaluate("shown[0].markers.some(m=>m.session==='33' && m.kind==='开仓决策' && m.line===2 && m.value===7.5)")
        page.set_viewport_size({'width':390, 'height':844})
        page.wait_for_function('document.documentElement.scrollWidth <= innerWidth')
        assert not errors, errors
        browser.close()
    print(f'EDGE PASS {symbol}: Line3, daily raw points, filters, markers, zoom and mobile', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('reports', nargs='+', type=Path)
    for output in parser.parse_args().reports:
        verify_browser(output, verify_data(output))
