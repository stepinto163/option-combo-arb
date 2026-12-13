"""单份IM2506报告验收：逐笔费息重算、实际页面金额与明细、压缩证据一致性。"""
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'tools'))
sys.path.insert(0, str(ROOT/'tests'))
from playwright.sync_api import sync_playwright
from check_rolling_opposite_report import verify_accounts
from check_rolling_period import archive_rules
from backtest_volatile_periods import archive_capital_evidence
from exit_schedule_comparison import digest
from run_rolling_single_unit import OUTPUT


def check_browser(comparison):
    """真实打开生成HTML并点击明细入口，核对金额与逐笔事件，不仅检查模板文本。"""
    errors = []
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge',headless=True)
        page = browser.new_page(viewport=dict(width=1500,height=1100))
        page.on('pageerror',lambda error:errors.append(str(error)))
        page.goto((OUTPUT/'report.html').resolve().as_uri())
        net = page.locator('tr').filter(has_text='扣费扣息已实现净损益')
        for result in comparison['results']:
            assert format(result['net_realized_yuan'],',.2f') in net.inner_text()
        assert page.locator('table').last.locator('tr').count()==len(comparison['entry_bills'])+1
        page.screenshot(path=str(ROOT/'build/rolling-single-unit.png'))
        page.get_by_role('link',name='单份完整交易及资金报告',exact=True).click()
        assert '开仓时锁定该笔历史目标' in page.locator('body').inner_text()
        page.go_back()
        page.get_by_role('link',name='原多份完整报告',exact=True).click()
        assert page.url.endswith('/IM2506/dynamic/report.html')
        page.go_back()
        page.set_viewport_size(dict(width=390,height=844))
        assert page.evaluate('document.documentElement.scrollWidth <= innerWidth+1')
        assert not errors, errors
        browser.close()
    return dict(browser='Edge',events=len(comparison['entry_bills']),width=390,errors=errors)


def main():
    """核验通过后归档；原CSV保留本机，统计与原始行情不纳入Git。"""
    comparison = verify_accounts(OUTPUT)
    evidence = dict(accounts_checked=2, browser=check_browser(comparison),
                    single_unit_checks=comparison['verification'])
    archive_capital_evidence(OUTPUT, threshold_bytes=1000000)
    archive_rules(OUTPUT)
    evidence['report_sha256'] = digest(OUTPUT/'report.html')
    evidence['comparison_sha256'] = digest(OUTPUT/'comparison.json')
    evidence['source_sha256'] = {name:digest(ROOT/name) for name in [
        'tools/report_rolling_single_unit.py', 'tests/check_rolling_single_unit.py']}
    (OUTPUT/'comparison-verification.json').write_bytes((json.dumps(evidence,ensure_ascii=False,indent=2)+'\n').encode())
    print(json.dumps(evidence,ensure_ascii=True))


if __name__=='__main__':
    main()
