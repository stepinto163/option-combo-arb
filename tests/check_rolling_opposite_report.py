"""实际历史规则、原始盘口、交易决策、资金净额和Edge页面的独立验收。"""
import argparse
import bisect
from collections import defaultdict
import csv
import hashlib
import json
import math
from pathlib import Path
import sys

import numpy as np
import pandas as pd
from playwright.sync_api import sync_playwright

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'tools'))
from exit_schedule_comparison import records, read, digest
from rolling_opposite_report import check_economic_rule, LABELS
from spread_observations import source_path


def verify_rules(output):
    """独立逐条重算压缩执行表；统计文件来自真实行情且全部核对生成时哈希。"""
    prepared = read(output/'preparation.json')
    assert digest(output/'rolling-filter.csv') == prepared['rule_sha256']
    capital = read(output/'baseline/run-metadata.json')['capital_policy']
    groups = defaultdict(list)
    for row in records(output/'rolling-filter.csv'):
        assert (int(row['history_day']), int(row['history_second'])) < (int(row['day']), int(row['second']))
        groups[int(row['strike']), int(row['units'])].append(row)
    checked = 0
    for item in prepared['statistics']:
        path = output/item['path']
        assert digest(path) == item['sha256']
        frame = pd.read_csv(path)
        assert len(frame) == item['rows']
        strike, units = path.name.split('.')[0].split('-u')
        for row in groups[int(strike[1:]), int(units)]:
            check_economic_rule(row, frame, prepared['settings'], capital)
            checked += 1
    assert checked == prepared['rules']
    return checked


def valid_row(row):
    """独立按交易所字段检查盘口形状与tick，不依赖统计生成器的布尔标记。"""
    for side in ['bid', 'ask']:
        last_price = None
        missing = False
        for level in range(1, 6):
            volume = float(row[f'{side}_volume_{level}'] or 'nan')
            if not math.isfinite(volume) or volume < 0 or volume != int(volume):
                return False
            if volume == 0:
                missing = True
                continue
            # 无量档可以没有价格；有量却空价必须判无效，不能补成零价。
            price = float(row[f'{side}_price_{level}'] or 'nan')
            if missing or not math.isfinite(price) or price < .2 or abs(price*5-round(price*5))>1e-7:
                return False
            if last_price is not None and ((side=='bid' and price>=last_price) or (side=='ask' and price<=last_price)):
                return False
            last_price = price
        if float(row[f'{side}_volume_1']) <= 0:
            return False
    return 0 <= float(row['ask_price_1'])-float(row['bid_price_1']) <= 100


def scalar_price(row, side, quantity):
    remaining, amount = quantity, 0.
    for level in range(1, 6):
        take = min(remaining, int(float(row[f'{side}_volume_{level}'])))
        if take:
            amount += take*float(row[f'{side}_price_{level}'])
            remaining -= take
    return amount/quantity if remaining==0 else None


def scalar_minute(books, times, start, strike, units):
    """只用此前最后一张盘口重建分钟所有观测，不插值、不填未来腿。"""
    observations = sorted({time for stamps in times for time in stamps if start <= time < start+60000})
    values = [[], []]
    cache = {}
    for time in observations:
        indexes = [bisect.bisect_right(stamps, time)-1 for stamps in times]
        if min(indexes)<0:
            continue
        stamps = [times[leg][index] for leg,index in enumerate(indexes)]
        if max(stamps)-min(stamps)>100 or time-min(stamps)>1000:
            continue
        chosen = [books[leg][index] for leg,index in enumerate(indexes)]
        for leg,index in enumerate(indexes):
            cache.setdefault((leg,index), valid_row(chosen[leg]))
        if not all(cache[leg,index] for leg,index in enumerate(indexes)):
            continue
        for direction,sides in enumerate([['ask','bid','ask'], ['bid','ask','bid']]):
            prices = [scalar_price(row, side, qty) for row,side,qty in zip(chosen,sides,[units,2*units,2*units])]
            if any(price is None for price in prices):
                continue
            future, call, put = prices
            values[direction].append(strike+call-put-future if direction==0 else future-strike-call+put)
    return [float(np.median(line)) if line else None for line in values]


def verify_source_minutes(output):
    """跨月抽取同K的1至5份，独立复算真实分钟分布；不把夹具当历史行情证据。"""
    metadata = read(output/'baseline/run-metadata.json')
    source = {(row['day'],row['symbol']):row for row in metadata['inputs']}
    checks = 0
    for day in ['20250923','20251021','20251120','20251208']:
        books, times = [], []
        for symbol in ['IM2512','MO2512-C-7400','MO2512-P-7400']:
            item = source[day,symbol]
            path = source_path(item['path'])
            assert digest(path)==item['sha256']
            with path.open(encoding='utf-8-sig',newline='') as stream:
                rows = list(csv.DictReader(stream))
            books.append(rows)
            times.append([int(np.datetime64(row['exch_time'],'ms').astype('int64')) for row in rows])
        for units in range(1,6):
            frame = pd.read_csv(output/'statistics'/f'K7400-u{units}.csv.gz')
            valid = frame[(frame['day']==int(day)) & frame['line1'].notna() & frame['line2'].notna()]
            if valid.empty:
                continue
            chosen = valid.iloc[len(valid)//2]
            start = int(np.datetime64(day[:4]+'-'+day[4:6]+'-'+day[6:],'ms').astype('int64'))+int(chosen['second'])*1000
            expected = scalar_minute(books,times,start,7400,units)
            for direction,value in enumerate(expected):
                assert value is not None and abs(value-chosen[f'line{direction+1}'])<1e-7, (day,units,value,chosen)
                checks += 1
    assert checks >= 30
    return checks


def verify_accounts(output):
    comparison = read(output/'comparison.json')
    for result in comparison['results']:
        folder = Path(result['report'])
        capital = read(folder/'capital-summary.json')
        gross = sum(int(row['realized_gross_cents']) for row in records(folder/'cycles.csv'))
        fees = sum(int(row['fee_cents']) for row in records(folder/'cycles.csv'))
        interest = 150000000*.03*(capital['end_calendar_seconds']-capital['start_calendar_seconds'])/(365*86400)
        assert abs((gross-fees-interest)/100-result['net_realized_yuan'])<1e-5
        assert abs(capital['net_pnl_cents']/100-result['net_equity_yuan'])<1e-5
    return comparison


def verify_browser(output, comparison):
    errors = []
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge',headless=True)
        page = browser.new_page(viewport=dict(width=1600,height=1100))
        page.on('pageerror',lambda error:errors.append(str(error)))
        page.goto((output/'report.html').resolve().as_uri())
        net = page.locator('tr').filter(has_text='扣费扣息已实现净损益')
        for result in comparison['results']:
            assert format(result['net_realized_yuan'],',.2f') in net.inner_text()
        assert page.locator('table').last.locator('tr').count()==len(comparison['entry_bills'])+1
        page.screenshot(path=str(ROOT/'build/rolling-opposite-report.png'))
        page.get_by_role('link',name=LABELS[-1]+'完整报告',exact=True).click()
        assert '开仓时锁定该笔历史目标' in page.locator('body').inner_text()
        page.go_back()
        page.set_viewport_size(dict(width=390,height=844))
        assert page.evaluate('document.documentElement.scrollWidth <= innerWidth+1')
        assert not errors, errors
        browser.close()
    return dict(browser='Edge',events=len(comparison['entry_bills']),narrow_width=390,errors=errors)


def main(output):
    comparison = verify_accounts(output)
    result = dict(rules=verify_rules(output), source_prices=verify_source_minutes(output),
                  browser=verify_browser(output,comparison))
    (output/'comparison-verification.json').write_bytes((json.dumps(result,ensure_ascii=False,indent=2)+'\n').encode())
    print(json.dumps(result,ensure_ascii=True))


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output',type=Path)
    main(parser.parse_args().output)
