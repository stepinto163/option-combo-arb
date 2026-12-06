"""用真实归档记录验收三份外发HTML：事件完整性、会计金额及浏览器展开行为。"""
import csv
from decimal import Decimal
import json
from pathlib import Path
import re
import sys
import zipfile

from playwright.sync_api import sync_playwright

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from build_investor_reports import CASES


def csv_rows(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def check_cycle_rows(page, cycles):
    """逐周期汇总须与原金额一致，包括未平周期已发生费用，不能只挑盈利周期。"""
    rows = page.locator('.cycle-table tbody tr')
    assert rows.count() == len(cycles)
    for index, cycle in enumerate(cycles):
        cells = rows.nth(index).locator('td').all_inner_texts()
        expected = [int(cycle['realized_gross_cents']), int(cycle['fee_cents'])]
        expected.append(expected[0] - expected[1])
        for position, cents in enumerate(expected, 3):
            assert Decimal(cells[position].replace(',', '')) * 100 == cents


def check_event_counts(page, cycles, orders, fills, decisions):
    """逐周期而非仅全局计数，防止把同名合约的不同周期成交串在一起。"""
    assert page.locator('.cycle-detail').count() == len(cycles)
    for index, cycle in enumerate(cycles):
        panel = page.locator('.cycle-detail').nth(index)
        session = cycle['session']
        counts = {
            'order': sum(row['session'] == session and row['action'] == 'submit' for row in orders),
            'cancel': sum(row['session'] == session and row['action'] == 'cancel' for row in orders),
            'fill': sum(row['session'] == session for row in fills),
            'decision': sum(row['session'] == session and row['kind'] != '6' for row in decisions),
            'closed': int(cycle['flat_verified'] == '1'),
        }
        for kind, count in counts.items():
            assert panel.locator(f'[data-event-type="{kind}"]').count() == count, (index, kind)


def check_display(page, index, source):
    """点击展开真实交易周期，覆盖亏损、撤单与未平仓的页面表达和移动端宽度。"""
    page.screenshot(path=str(ROOT / f'build/investor-events-{index+1}-top.png'))
    page.get_by_role('heading', name='开平仓记录', exact=True).evaluate('(element) => element.scrollIntoView()')
    page.screenshot(path=str(ROOT / f'build/investor-events-{index+1}-overview.png'))
    panel = page.locator('.cycle-detail').first
    panel.locator('summary').click()
    assert panel.get_attribute('open') is not None
    assert '开仓条件' in panel.inner_text() and '成交（模拟）' in panel.inner_text()
    panel.evaluate('(element) => element.scrollIntoView()')
    page.screenshot(path=str(ROOT / f'build/investor-events-{index+1}-expanded.png'))
    cycles = csv_rows(source / 'cycles.csv')
    for position, cycle in enumerate(cycles):
        special = cycle['flat_verified'] != '1' or (int(cycle['realized_gross_cents']) < int(cycle['fee_cents']))
        if special:
            detail = page.locator('.cycle-detail').nth(position)
            if detail.get_attribute('open') is None:
                detail.locator('summary').click()
            text = detail.inner_text()
            if cycle['flat_verified'] != '1':
                assert '期末未平仓' in text and detail.locator('[data-event-type="closed"]').count() == 0
            else:
                assert '扣费后损益-' in text
    page.set_viewport_size({'width': 390, 'height': 844})
    assert page.evaluate('document.documentElement.scrollWidth <= window.innerWidth')
    page.screenshot(path=str(ROOT / f'build/investor-events-{index+1}-mobile.png'))


def main():
    output = ROOT / 'docs/investor-reports/2026-05-11-to-06-05'
    with zipfile.ZipFile(output / '三组回测报告_20260511-20260605.zip') as archive:
        assert set(archive.namelist()) == {case[3] for case in CASES}
        for name in archive.namelist():
            assert archive.read(name) == (output / name).read_bytes()
    totals = {'cycles': 0, 'fills': 0, 'orders': 0, 'cancels': 0}
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge', headless=True)
        for index, (source_name, _, _, filename) in enumerate(CASES):
            source = ROOT / 'docs/reports' / source_name
            cycles, orders, fills, decisions = (csv_rows(source / f'{name}.csv')
                                               for name in ('cycles', 'orders', 'fills', 'decisions'))
            metrics = json.loads((source / 'performance-metrics.json').read_text(encoding='utf8'))
            page = browser.new_page(viewport={'width': 1450, 'height': 1080})
            failures = []
            page.on('pageerror', lambda error: failures.append(str(error)))
            page.on('request', lambda request: failures.append(request.url) if request.url.startswith(('http:', 'https:')) else None)
            page.goto((output / filename).as_uri())
            assert page.locator('a,script,link,iframe,object').count() == 0
            assert page.locator('.kpi').count() == 5
            assert page.locator('.kpi').nth(3).locator('strong').inner_text() == f"{metrics['annualized_account_return']:.4%}"
            assert page.locator('.kpi').nth(4).locator('strong').inner_text() == f"{metrics['sharpe']:.4f}"
            assert page.locator('img').evaluate('(element) => element.complete && element.naturalWidth > 1000')
            body = page.locator('body').inner_text()
            assert '尚未扣融资利息、未计浮动损益' in body
            assert not re.search(r'\b(ChatGPT|GPT|Codex|AI)\b|独立核验|run-metadata|/mnt/|D:/', body)
            check_cycle_rows(page, cycles)
            check_event_counts(page, cycles, orders, fills, decisions)
            check_display(page, index, source)
            assert not failures, failures
            totals['cycles'] += len(cycles)
            totals['fills'] += len(fills)
            totals['orders'] += sum(row['action'] == 'submit' for row in orders)
            totals['cancels'] += sum(row['action'] == 'cancel' for row in orders)
            page.close()
        browser.close()
    print('PASS 3 reports: headline annualization/Sharpe, cycle amounts, native expansion, mobile, no links, ZIP;', totals)


if __name__ == '__main__':
    main()
