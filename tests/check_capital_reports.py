"""在本机Edge打开两个真实历史资金报告，核对展示、链接和源日志；需Playwright。"""
import csv
import json
import sys
from pathlib import Path
from playwright.sync_api import sync_playwright

root = Path(__file__).resolve().parents[1]
with sync_playwright() as playwright:
    browser = playwright.chromium.launch(channel='msedge', headless=True)
    page = browser.new_page(viewport={'width': 1500, 'height': 1100})
    errors = []
    page.on('pageerror', lambda error: errors.append(str(error)))
    for name in sys.argv[1:] or ['2026-05-11-capital-1m', '2026-05-11-capital-validation-4m']:
        report = root / 'docs/reports' / name
        summary = json.loads((report / 'capital-summary.json').read_text(encoding='utf8'))
        verification = json.loads((report / 'capital-verification.json').read_text(encoding='utf8'))
        assert verification['fee_interest_margin_check'] == 'passed'
        page.goto((report / 'report.html').as_uri(), timeout=30000)
        body = page.locator('body').inner_text()
        assert f"{summary['net_pnl_cents']/100:,.2f}" in body
        assert f"{summary['initial_cents']/100:,.2f}" in body
        with (report / 'cycles.csv').open(encoding='utf8', newline='') as stream:
            cycles = list(csv.DictReader(stream))
        metadata = json.loads((report / 'run-metadata.json').read_text(encoding='utf8'))
        if metadata.get('exit_mode') == 'spread-only':
            assert '取消定时退出；保留价差、资金风险及异常退出' in body
            assert all(cycle['exit_reason'] != 'schedule' for cycle in cycles)
        if cycles:
            units = int(cycles[0]['units'])
            assert f'{units}（{units}:{2*units}:{2*units}）' in body
            if any(cycle['flat_verified'] != '1' for cycle in cycles):
                assert '仍有敞口/在途' in body
        else:
            assert summary['fee_cents'] == 0
        for link in page.locator('a[href]').all():
            href = link.get_attribute('href')
            if not href.startswith(('https://', 'http://', '#')):
                assert (report / href.split('#')[0]).exists(), href
        page.get_by_role('heading', name='资金、融资成本与强制减仓风险', exact=True).scroll_into_view_if_needed()
        page.screenshot(path=str(root / 'build' / f'{name}.png'))
    assert not errors, errors
    browser.close()
print('PASS actual capital reports: batch quantities, net P&L, account capital, local evidence links and browser rendering')
