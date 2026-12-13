"""真实季度结果复核：历史表逐行独立重算、交易准入、资金恒等式及页面验收。"""
import csv
import base64
import gzip
import hashlib
import json
from pathlib import Path
import sys

import numpy as np
from playwright.sync_api import sync_playwright

ROOT = Path(__file__).resolve().parents[1]


def read(path):
    return json.loads(path.read_text(encoding='utf8'))


def csv_rows(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def verify_historical_table(output):
    """不用生产规则函数，从日统计独立重算窗口、成熟失败/成功和门槛。"""
    settings = read(output / 'experiment-plan.json')['settings']
    with gzip.open(output / 'historical-statistics.json.gz', 'rt', encoding='utf8') as stream:
        history = json.load(stream)
    days = sorted({row['day'] for row in history})
    lookup = {(row['day'], row['strike']): row['summary'] for row in history}
    diagnostics = {(str(row['day']), str(row['strike']), str(row['direction'])): row
                   for row in read(output / 'filter-diagnostics.json')}
    capital = read(output / 'baseline/run-metadata.json')['capital_policy']
    count = 0
    for row in csv_rows(output / 'rolling-filter.csv'):
        index = days.index(row['day'])
        assert int(row['history_through']) == (int(days[index - 1]) if index else 0)
        assert int(row['history_through']) < int(row['day'])
        detail = diagnostics[row['day'], row['strike'], row['direction']]
        if index < settings['warmup_days']:
            assert row['allowed'] == '0' and detail['reason'] == 'warmup'
            continue
        past = [lookup[day, int(row['strike'])] for day in days[index - settings['window_days']:index]]
        if any(item is None or min(map(len, item['lines'])) < settings['minimum_valid_minutes_per_day'] or not item['center'] for item in past):
            assert row['allowed'] == '0' and detail['reason'] == 'insufficient_quotes'
            continue
        verify_numeric_rule(row, detail, past, settings, capital)
        count += 1
    return count


def verify_numeric_rule(row, detail, past, settings, capital):
    """严格完成固定自然日观察窗后才入样；即使早已成功也不能提前入样。"""
    direction = int(row['direction'])
    cutoff = past[-1]['end_ms']
    horizon = settings['wait_natural_days'] * 86400000
    trials = hits = censored = 0
    for index, item in enumerate(past):
        event = item['observations'][direction]
        if event['origin'] is None:
            continue
        deadline = event['origin'] + horizon
        if deadline > cutoff:
            censored += 1
            continue
        trials += 1
        candidates = [event['same_day_hit']] + [later['observations'][direction]['first_exit'] for later in past[index + 1:]]
        hits += any(time is not None and event['origin'] < time <= deadline for time in candidates)
    assert (trials, hits, censored) == (detail['matured_origins'], detail['hit_origins'], detail['censored_origins'])
    recent = settings['recent_days']
    old = [value for item in past[:-recent] for value in item['center']]
    new = [value for item in past[-recent:] for value in item['center']]
    stable = abs(np.median(new) - np.median(old)) <= max(settings['minimum_center_band_points'], np.quantile(old, .9) - np.quantile(old, .1))
    expected_allowed = stable and trials >= settings['minimum_matured_origins'] and hits / max(trials, 1) >= settings['minimum_hit_fraction']
    assert bool(int(row['allowed'])) == expected_allowed
    own = [value for item in past for value in item['lines'][direction]]
    reverse = [value for item in past for value in item['lines'][1 - direction]]
    fee = max(item['future_high'] for item in past) * 200 * (capital['future_fee_rate'] + max(capital['future_fee_rate'], capital['future_close_today_rate'])) + 8 * capital['option_fee_cents'] / 100
    interest = capital['borrowed_cents'] / 100 * (capital['annual_rate'] + capital['funding_spread_bps'] / 10000) * settings['wait_natural_days'] / capital['day_basis']
    expected = max(settings['open_points'], np.quantile(own, settings['entry_quantile']),
                   (fee + interest + settings['safety_yuan']) / 200 - min(settings['exit_points'], np.quantile(reverse, settings['exit_quantile'])))
    assert abs(float(row['min_open_points']) - np.ceil((expected - 1e-9) * 10) / 10) < 1e-8


def verify_results(output):
    """三组同区间同融资；逐笔开仓核对方向和实际阈值，不删除未平仓或亏损。"""
    assert read(output / 'execution-plan.json')['state'] == 'completed_and_independently_checked'
    assert all(read(output / 'baseline-compatibility.json').values())
    results = read(output / 'comparison.json')
    with gzip.open(output / 'execution-source-snapshot.json.gz', 'rt', encoding='utf8') as stream:
        executed = json.load(stream)
    for item in executed.values():
        assert hashlib.sha256(base64.b64decode(item['base64'])).hexdigest() == item['sha256']
    provenance = read(output / 'report-render-provenance.json')
    assert hashlib.sha256((output / 'report.html').read_bytes()).hexdigest() == provenance['report_sha256']
    previous = None
    for result in results:
        folder = output / result['name']
        metadata = read(folder / 'run-metadata.json')
        signature = [metadata[key] for key in ('start', 'end', 'strategy_policy', 'capital_policy', 'backtest_policy', 'seed', 'binary_sha256')]
        assert previous is None or signature == previous
        previous = signature
        assert metadata['state'] == 'completed_and_independently_checked'
        for name, expected in metadata['source_sha256'].items():
            relative = name.split('/option-combo-arb/')[-1] if name.startswith('/mnt/') else name
            assert executed[relative]['sha256'] == expected

        assert result['rows'] == 52228158 and not result['stopped']
        assert abs(result['gross_yuan'] - result['fees_yuan'] - result['interest_yuan'] - result['net_realized_yuan']) < .001
        assert abs(result['net_realized_yuan'] + result['unrealized_yuan'] - result['net_equity_yuan']) < .001
        table = folder / 'entry-filter.csv'
        if table.exists():
            rules = {(row['day'], row['strike'], row['direction']): row for row in csv_rows(table)}
            for cycle in csv_rows(folder / 'cycles.csv'):
                direction = '0' if cycle['direction'] == 'sell_synthetic' else '1'
                rule = rules[cycle['open_day'], cycle['strike'], direction]
                assert rule['allowed'] == '1' and float(cycle['entry_line']) >= float(rule['min_open_points']) - 1e-6
        for name, expected in result['evidence_sha256'].items():
            assert hashlib.sha256((folder / name).read_bytes()).hexdigest() == expected
    assert max(row['interest_yuan'] for row in results) - min(row['interest_yuan'] for row in results) < .01
    return results


def check_page(output, results):
    """通过真实Edge打开生成报告，核对表格、明细链接与窄屏滚动。"""
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge', headless=True)
        page = browser.new_page(viewport={'width':1440, 'height':1050})
        errors = []
        page.on('pageerror', lambda error: errors.append(str(error)))
        page.goto((output / 'report.html').as_uri())
        assert page.locator('table').count() == 2
        for result in results:
            assert format(result['net_equity_yuan'], ',.2f') in page.locator('body').inner_text()
        screenshot = ROOT / 'build/entry-filter-comparison.png'
        page.screenshot(path=str(screenshot))
        for name in ('baseline', 'warmup', 'rolling'):
            page.locator(f'a[href="{name}/report.html"]').click()
            assert 'IM2512' in page.locator('h1').inner_text()
            if name != 'baseline':
                assert '盘前历史入场筛选' in page.locator('body').inner_text()
            page.go_back()
        page.set_viewport_size({'width':390, 'height':844})
        assert page.evaluate('document.documentElement.scrollWidth <= innerWidth')
        assert not errors
        browser.close()


if __name__ == '__main__':
    output = Path(sys.argv[1]).resolve()
    count = verify_historical_table(output)
    results = verify_results(output)
    check_page(output, results)
    print(f'PASS {count} historical numerical rules, three real replays, entries, financing, original compatibility and Edge pages')
