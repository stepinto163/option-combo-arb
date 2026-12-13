"""用实际回测产物和Edge验证退出规则对照，不运行模拟占位行情。"""
import argparse
import csv
import gzip
import hashlib
import json
from pathlib import Path

from playwright.sync_api import sync_playwright


def read(path):
    return json.loads(path.read_text(encoding='utf-8'))


def verify_account(folder, expected):
    """逐笔加总和自然日利息独立复算，核对报告生成链的最终净值。"""
    capital = read(folder / 'capital-summary.json')
    performance = read(folder / 'performance-metrics.json')
    with (folder / 'cycles.csv').open(encoding='utf-8-sig', newline='') as stream:
        cycles = list(csv.DictReader(stream))
    gross = sum(int(row['realized_gross_cents']) for row in cycles)
    fees = sum(int(row['fee_cents']) for row in cycles)
    elapsed = capital['end_calendar_seconds'] - capital['start_calendar_seconds']
    interest = 150000000 * .03 * elapsed / (365 * 86400)
    net = (gross - fees - interest) / 100
    assert abs(net - expected['net_realized_yuan']) < .00001
    assert abs(net * 100 - performance['net_realized_cents']) < .001
    assert abs(interest - capital['interest_cents']) < .001
    assert abs(expected['net_equity_yuan'] * 100 - capital['net_pnl_cents']) < .001
    assert fees == capital['fee_cents']
    assert sum(row['flat_verified'] == '1' for row in cycles) == expected['closed']
    return dict(cycles=len(cycles), net_yuan=net, interest_yuan=interest / 100)


def verify_archives(output):
    """压缩前后哈希一致才视为审计明细已保存；原始行情不在归档范围。"""
    records = read(output / 'capital-evidence-archive.json')
    for row in records:
        archive = output / row['archive']
        assert hashlib.sha256(archive.read_bytes()).hexdigest() == row['archive_sha256']
        with gzip.open(archive, 'rb') as stream:
            assert hashlib.file_digest(stream, 'sha256').hexdigest() == row['sha256']
    return len(records)


def verify_browser(output, screenshot, results):
    """实际打开对照、原报告和新报告，检查关键净额、全部周期和窄屏布局。"""
    errors = []
    screenshot.parent.mkdir(parents=True, exist_ok=True)
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel='msedge', headless=True)
        page = browser.new_page(viewport=dict(width=1440, height=1000))
        page.on('pageerror', lambda error: errors.append(str(error)))
        page.goto((output / 'report.html').resolve().as_uri())
        row = page.locator('tr').filter(has_text='扣费扣息净损益，不含浮动')
        assert row.count() == 1
        for result in results:
            assert format(result['net_realized_yuan'], ',.2f') in row.inner_text()
        event_count = sum(result['attempts'] for result in results)
        assert page.locator('table').last.locator('tr').count() == event_count + 1
        page.screenshot(path=str(screenshot), full_page=False)
        names = ['原固定−4、无定时退出', '分时放宽＋次日强退', '仅分时放宽、不定时强退']
        for name, result in zip(names, results):
            page.get_by_role('link', name=name + '完整报告', exact=True).click()
            assert format(result['net_realized_yuan'], ',.2f') in page.locator('body').inner_text()
            page.go_back()
        page.set_viewport_size(dict(width=390, height=844))
        assert page.evaluate('document.documentElement.scrollWidth <= window.innerWidth + 1')
        assert not errors, errors
        browser.close()
    return dict(browser='Edge', account_values=True, events=event_count, report_links=len(results), narrow_width=390, page_errors=errors)


def main(output, screenshot, relaxed=None):
    comparison = read(output / 'comparison.json')
    baseline = Path('docs/reports/2025-full-calendar-1.5m-open7-exit4/IM2512')
    folders = [baseline, output / 'restored']
    if relaxed is not None:
        folders.append(relaxed / 'restored')
    assert len(folders) == len(comparison['results'])
    accounts = [verify_account(folder, result) for folder, result in zip(folders, comparison['results'])]
    source = read(output / 'restored' / 'summary.json')['verification']
    assert source['source_quote_check'] == 'passed'
    assert source['order_limit_quantity_latency_check'] == 'passed'
    audit = comparison['schedule_audit']
    assert audit['scheduled_cycles'] == 21
    assert audit['stage_changes'] == {'10:30:00': 21, '13:30:00': 21, '14:30:00': 21}
    if relaxed is not None:
        assert audit['relaxed']['scheduled_cycles'] == 0
        source_relaxed = read(relaxed / 'restored' / 'summary.json')['verification']
        assert source_relaxed['source_quote_check'] == 'passed'
        assert source_relaxed['order_limit_quantity_latency_check'] == 'passed'
        source = dict(forced=source, relaxed=source_relaxed)
    archive_count = verify_archives(output)
    if relaxed is not None:
        archive_count += verify_archives(relaxed)
    result = dict(accounts=accounts, source_verification=source, schedule_audit=audit,
                  archives=archive_count, browser=verify_browser(output, screenshot, comparison['results']))
    (output / 'comparison-verification.json').write_bytes((json.dumps(result, ensure_ascii=False, indent=2) + '\n').encode())
    print(json.dumps(result, ensure_ascii=True))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--screenshot', type=Path, default=Path('build/exit-schedule-study.png'))
    parser.add_argument('--relaxed', type=Path)
    args = parser.parse_args()
    main(args.output, args.screenshot, args.relaxed)
