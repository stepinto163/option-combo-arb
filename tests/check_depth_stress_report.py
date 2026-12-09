"""核对实际20日容量压力产物及Edge页面，不代替源CSV逐笔独立验证。"""
import json
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / 'tools'))
from run_depth_stress import validate_comparison


def main():
    output = Path(sys.argv[1]).resolve()
    validate_comparison(output)
    results = json.loads((output / 'comparison.json').read_text(encoding='utf8'))
    assert [row['retained_percent'] for row in results] == [100, 50, 20]
    assert results[0]['repair_check_cycles'] == 4 and results[0]['repair_cycles'] == 3
    assert all(row['rows'] == 19625500 and row['verification'] == 'completed_and_independently_checked' for row in results)
    old = REPO / 'docs/reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4'
    compared = []
    for path in (output / 'baseline').iterdir():
        if path.suffix == '.csv' or path.name in ('engine-summary.json', 'capital-summary.json'):
            assert path.read_bytes() == (old / path.name).read_bytes(), path.name
            compared.append(path.name)
    for row in results:
        folder = output / row['name']
        assert abs(row['net_equity_yuan'] - row['net_realized_yuan'] - row['unrealized_yuan']) < .001
        for filename, expected in row['evidence_sha256'].items():
            from run_depth_stress import digest
            assert digest(folder / filename) == expected

    # 真实生成页离线打开，逐个场景检查标题及实际订单/成交内容，不能只检查模板。
    from playwright.sync_api import sync_playwright
    screenshot = REPO / 'build/depth-stress-report-desktop.png'
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge', headless=True)
        page = browser.new_page(viewport={'width': 1440, 'height': 1150}, device_scale_factor=1)
        errors = []
        page.on('pageerror', lambda error: errors.append(str(error)))
        page.goto((output / 'report.html').as_uri())
        assert page.locator('table').count() == 1
        assert page.locator('a').count() == 3
        assert page.locator('tr').count() >= 17
        page.screenshot(path=str(screenshot), full_page=True)
        for link in page.locator('a').evaluate_all('(nodes) => nodes.map(n => n.href)'):
            child = browser.new_page()
            child.goto(link)
            text = child.locator('body').inner_text()
            assert '开仓' in text and '成交' in text and '资金' in text
            if 'baseline/' not in link:
                assert '容量压力情景' in child.locator('h1').inner_text()
            child.close()
        page.set_viewport_size({'width': 390, 'height': 844})
        assert page.evaluate('document.documentElement.scrollWidth <= innerWidth')
        page.screenshot(path=str(REPO / 'build/depth-stress-report-mobile.png'), full_page=True)
        assert not errors, errors
        browser.close()
    print(json.dumps(dict(status='passed', baseline_identical_files=compared,
                          checked_scenarios=3, browser='Edge desktop/mobile'), ensure_ascii=False))


if __name__ == '__main__':
    main()
