"""核对真实选段报告的参数、金额、合约身份及Edge实际页面。"""
import json
import csv
import gzip
import hashlib
import sys
from pathlib import Path

from playwright.sync_api import sync_playwright


def main():
    output = Path(sys.argv[1]).resolve()
    read = lambda path: json.loads(path.read_text(encoding='utf8'))
    plan = read(output/'selection.json')
    assert plan['state'] == 'completed_and_independently_checked'
    results = read(output/'comparison.json')
    # 选段及全目录共用实际输出验收，合约身份取冻结的源目录审计。
    cases = [(period[0], next(item['future'] for item in plan['universe_audit']
                              if item['segment'] == period[1])) for period in plan['periods']]
    assert len(results) == len(cases)
    common = None
    observed_days = set()
    for name, future in cases:
        metadata = read(output/name/'run-metadata.json')
        summary = read(output/name/'summary.json')
        assert metadata['state'] == 'completed_and_independently_checked'
        assert metadata['market_universe']['future_symbol'] == future
        assert summary['verification']['source_quote_check'] == 'passed'
        if 'trading_days' in plan:
            period = next(item for item in plan['periods'] if item[0] == name)
            inventory = next(item for item in plan['universe_audit'] if item['segment'] == period[1])
            days = {item['day'] for item in inventory['days']}
            assert {item['day'] for item in metadata['inputs']} == days
            assert len(metadata['inputs']) == len(days) * inventory['contract_count']
            observed_days.update(days)
            expected_rows = sum(int(metadata['manifest']['rows_per_day'][day]) for day in days)
            assert read(output/name/'engine-summary.json')['rows'] == expected_rows
        with (output/name/'capital-positions.csv').open(encoding='utf8', newline='') as stream:
            assert all(float(row['mark_points']) > 0 for row in csv.DictReader(stream))
        signature = [metadata[key] for key in ('strategy_policy','capital_policy','backtest_policy','seed')]
        if plan.get('binary_compatibility'):
            compatibility = read(output/'binary-compatibility.json')
            assert compatibility == plan['binary_compatibility'] and compatibility['state']=='passed_byte_identical'
            assert metadata['binary_sha256'] in (compatibility['old_binary_sha256'],compatibility['new_binary_sha256'])
        else:
            signature.append(metadata['binary_sha256'])
        assert common is None or common == signature
        common = signature
    if 'trading_days' in plan:
        assert len(observed_days) == plan['trading_days']
    # 校验归档可无损恢复，而非仅确认压缩文件存在。
    for archive in read(output/'capital-evidence-archive.json'):
        digest = hashlib.sha256()
        with gzip.open(output/archive['archive'],'rb') as stream:
            while chunk := stream.read(1024*1024):
                digest.update(chunk)
        assert digest.hexdigest() == archive['sha256']
    for result in results:
        assert abs(result['net_realized_yuan'] + result['unrealized_yuan'] - result['net_equity_yuan']) < .001
    if plan.get('full_calendar'):
        assert plan['trading_days']==243 and len(cases)==5
        attribution = read(output/'loss-attribution.json')
        assert len(attribution)==len(results)
        for item, result in zip(attribution,results):
            assert abs(item['account_net_cents']/100-result['net_equity_yuan'])<.001
            assert abs(item['closed_trade_net_cents']+item['unfinished_realized_gross_cents']-
                       item['unfinished_fee_cents']-item['incurred_interest_cents']-item['realized_net_cents'])<.01
            for name, expected in item['evidence_sha256'].items():
                assert hashlib.sha256((output/item['name']/name).read_bytes()).hexdigest()==expected
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge',headless=True)
        page = browser.new_page(viewport={'width':1440,'height':1100})
        errors = []
        page.on('pageerror',lambda error: errors.append(str(error)))
        page.goto((output/'report.html').as_uri())
        assert page.locator('table').count() == (1 if 'trading_days' in plan else 2)
        screenshot = Path(__file__).resolve().parents[1]/'build'/f'{output.name}-desktop.png'
        page.screenshot(path=str(screenshot),full_page=True)
        for name, symbol in cases:
            page.goto((output/name/'report.html').as_uri())
            assert symbol in page.locator('h1').inner_text()
            assert '不可执行' in page.locator('body').inner_text()
        page.goto((output/'report.html').as_uri())
        page.set_viewport_size({'width':390,'height':844})
        assert page.evaluate('document.documentElement.scrollWidth <= innerWidth')
        if plan.get('full_calendar'):
            page.get_by_role('link',name='损益来源：已平仓、融资成本、浮动损益及条件性到期测算').click()
            assert '上限' in page.locator('body').inner_text()
            assert page.evaluate('document.documentElement.scrollWidth <= innerWidth')
            page.set_viewport_size({'width':1440,'height':1100})
            page.screenshot(path=str(screenshot.with_name(output.name+'-loss.png')),full_page=True)
        assert not errors
        browser.close()
    print(f'PASS {len(cases)} real reports: frozen parameters, contract identities, P&L identity and Edge desktop/mobile')


if __name__ == '__main__':
    main()
