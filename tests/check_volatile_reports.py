"""核对真实选段报告的参数、金额、合约身份及Edge实际页面。"""
import json
import csv
import sys
from pathlib import Path

from playwright.sync_api import sync_playwright


def main():
    output = Path(sys.argv[1]).resolve()
    read = lambda path: json.loads(path.read_text(encoding='utf8'))
    assert read(output/'selection.json')['state'] == 'completed_and_independently_checked'
    results = read(output/'comparison.json')
    common = None
    for name, future in [('april','IM2506'),('september','IM2509')]:
        metadata = read(output/name/'run-metadata.json')
        summary = read(output/name/'summary.json')
        assert metadata['state'] == 'completed_and_independently_checked'
        assert metadata['market_universe']['future_symbol'] == future
        assert summary['verification']['source_quote_check'] == 'passed'
        with (output/name/'capital-positions.csv').open(encoding='utf8', newline='') as stream:
            assert all(float(row['mark_points']) > 0 for row in csv.DictReader(stream))
        signature = [metadata[key] for key in ('strategy_policy','capital_policy','backtest_policy','seed','binary_sha256')]
        assert common is None or common == signature
        common = signature
    for result in results:
        assert abs(result['net_realized_yuan'] + result['unrealized_yuan'] - result['net_equity_yuan']) < .001
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge',headless=True)
        page = browser.new_page(viewport={'width':1440,'height':1100})
        errors = []
        page.on('pageerror',lambda error: errors.append(str(error)))
        page.goto((output/'report.html').as_uri())
        assert page.locator('table').count() == 2
        screenshot = Path(__file__).resolve().parents[1]/'build/volatile-report-desktop.png'
        page.screenshot(path=str(screenshot),full_page=True)
        for name, symbol in [('april','IM2506'),('september','IM2509')]:
            page.goto((output/name/'report.html').as_uri())
            assert symbol in page.locator('h1').inner_text()
            assert '不可执行' in page.locator('body').inner_text()
        page.goto((output/'report.html').as_uri())
        page.set_viewport_size({'width':390,'height':844})
        assert page.evaluate('document.documentElement.scrollWidth <= innerWidth')
        assert not errors
        browser.close()
    print('PASS two real reports: frozen parameters, contract identities, P&L identity and Edge desktop/mobile')


if __name__ == '__main__':
    main()
