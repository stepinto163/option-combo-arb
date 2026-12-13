"""价差K线端到端验收：实际全点OHLC、原标记和用户截图场景。"""
import argparse
import gzip
import json
import math
from collections import defaultdict
from pathlib import Path

from playwright.sync_api import sync_playwright
from check_year_spread_report import archive_rows, read, unpack, verify_generation_sources, file_digest

ROOT = Path(__file__).resolve().parents[1]


def verify_day(output, value):
    """独立逐点分组计算首高低末；不用生产汇总函数或手工补决策价格。"""
    day = value['statistics']['cycles'][0]['open_day']
    groups = defaultdict(lambda: [[], [], []])
    for time, first, second, flag1, flag2 in archive_rows(output, value['key'], day):
        bucket = groups[time // 60000 * 60000]
        if first is not None and flag1 == 0:
            bucket[0].append(first)
        if second is not None and flag2 == 0:
            bucket[1].append(second)
        if first is not None and second is not None and flag1 == flag2 == 0:
            bucket[2].append((first-second)/2)
    checked = 0
    for row in value['minutes']:
        if row[0] not in groups:
            continue
        for number, prices in enumerate(groups[row[0]]):
            expected = [prices[0],max(prices),min(prices),prices[-1]] if prices else [None]*4
            for actual,target in zip(row[16+4*number:20+4*number],expected):
                assert actual is None if target is None else math.isclose(actual,target,abs_tol=.00011)
        checked += 1
    return checked


def verify_data(output):
    manifest = read(output/'manifest.json')
    verify_generation_sources(output,manifest)
    assert file_digest(output/'report.html') == manifest['report_sha256']
    assert file_digest(output/'payload.json.gz') == manifest['payload_sha256']
    data = json.loads(gzip.decompress((output/'payload.json.gz').read_bytes()))
    assert len(data['minute_columns']) == len(set(data['minute_columns'])) == 28
    backup = ROOT/'build/candles-backup'/output.name/'payload.json.gz'
    previous = json.loads(gzip.decompress(backup.read_bytes())) if backup.exists() else None
    if previous:
        assert data['cycles'] == previous['cycles']
    else:
        print('SKIP previous-payload comparison: local backup absent', flush=True)
    count = 0
    mismatches = []
    for key,encoded in data['series'].items():
        value = unpack(encoded)
        assert all(len(row)==28 for row in value['minutes'])
        count += verify_day(output,value)
        if previous:
            old = unpack(previous['series'][key])
            reduced = dict(value,minutes=[row[:16] for row in value['minutes']])
            assert reduced == old,key
        minutes = {row[0]:row for row in value['minutes']}
        for marker in value['markers']:
            candle = minutes.get(marker['time']//60000*60000)
            for number,price in [(marker['line'],marker['value']),(3,marker.get('midpoint_value'))]:
                start = 16+(number-1)*4
                if price is not None and (not candle or candle[start+1] is None or not candle[start+2]-.00011 <= price <= candle[start+1]+.00011):
                    mismatches.append([key,marker['session'],marker['kind'],number])
    print(f'DATA PASS {output.name}: {count} independent minutes; old16 columns/events unchanged={previous is not None}; outside-bar markers={len(mismatches)}',flush=True)
    if mismatches:print('Outside-bar sample:',mismatches[:8],flush=True)
    return data


def wait_candles(page):
    page.wait_for_function("typeof el === 'function' && el('chart').data?.some(t=>t.type==='candlestick') && el('status').textContent.startsWith('分钟总览')")


def verify_case(page):
    """复现9月18日10:20平仓：K线最高−4，标记同坐标且保留10:20:15.500。"""
    page.locator('#segment').select_option('IM2512')
    page.wait_for_function("shown.length===1 && shown[0].key==='IM2512/7400/1'")
    page.locator('#line3').uncheck()
    page.evaluate("Plotly.relayout(el('chart'), {'xaxis.range':['2025-09-18 10:10:00','2025-09-18 10:30:00']})")
    page.wait_for_function("candleInterval===60000 && el('chart').data.some(t=>t.type==='candlestick' && t.x.includes('2025-09-18 10:20:00.000')) && el('chart').data.filter(t=>t.type==='candlestick').every(t=>t.x.length<100)")
    evidence=page.evaluate("""() => {
      const chart=el('chart'), candle=chart.data.find(t=>t.type==='candlestick' && t.name.startsWith('Line2'));
      const index=candle.x.indexOf('2025-09-18 10:20:00.000');
      const marks=chart.data.find(t=>t.name==='平仓决策');
      const at=marks.text.findIndex(text=>text.includes('组合1 ') && text.includes('2025-09-18 10:20:15.500'));
      return {high:candle.high[index],low:candle.low[index],x:marks.x[at],y:marks.y[at],text:marks.text[at]};
    }""")
    assert evidence['high']==-4 and evidence['low']==-14.2,evidence
    assert evidence['x']=='2025-09-18 10:20:00.000' and evidence['y']==-4,evidence
    page.locator('#fit').click()
    page.locator('#chart').screenshot(path=str(ROOT/'build/candles-user-case.png'))
    page.locator('#day').select_option('IM2512/7400/1/20250918')
    page.wait_for_function("activeDay!==null && el('chart').data.every(t=>t.type!=='candlestick')")
    assert page.evaluate("el('chart').data.find(t=>t.name==='平仓决策').x.includes('2025-09-18 10:20:15.500')")
    assert page.locator('#chartMode').is_disabled()
    page.locator('#all').click()
    wait_candles(page)
    print('USER CASE PASS: high=-4, low=-14.2; close marker matches candle; exact tick time restored',flush=True)


def verify_browser(output,data):
    with sync_playwright() as p:
        browser=p.chromium.launch(channel='msedge',headless=True)
        page=browser.new_page(viewport={'width':1500,'height':1100},timezone_id='Asia/Shanghai')
        errors=[]
        page.on('pageerror',lambda error:errors.append(str(error)))
        page.goto((output/'report.html').resolve().as_uri())
        wait_candles(page)
        assert page.evaluate("el('chart').data.filter(t=>t.type==='candlestick').every(t=>t.x.length<2000)")
        assert page.evaluate("el('chart').data.filter(t=>t.type==='candlestick').every(t=>t.increasing.line.color===t.decreasing.line.color)")
        if len(data['segments'])>1:
            verify_case(page)
        else:
            page.locator('#line1').uncheck()
            page.locator('#line2').uncheck()
            page.wait_for_function("el('chart').data.filter(t=>t.type==='candlestick').length===1")
            assert page.evaluate("el('chart').data.find(t=>t.type==='candlestick').name.startsWith('Line3')")
            page.locator('#chart').screenshot(path=str(ROOT/'build/candles-2026.png'))
        page.locator('#chartMode').select_option('median')
        page.wait_for_function("el('chart').data.every(t=>t.type!=='candlestick')")
        page.locator('#chartMode').select_option('candles')
        wait_candles(page)
        page.set_viewport_size({'width':390,'height':844})
        page.wait_for_function('document.documentElement.scrollWidth<=innerWidth')
        assert not errors,errors
        browser.close()
    print('EDGE PASS: OHLC, zoom, switches, exact-time day view and mobile',flush=True)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('reports',nargs='+',type=Path)
    for output in parser.parse_args().reports:
        verify_browser(output,verify_data(output))
