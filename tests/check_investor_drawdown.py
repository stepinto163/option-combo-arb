"""核验投资人回撤说明：独立复算持仓峰谷、成交费损及离线页面/压缩包。"""
import csv
import datetime as dt
from decimal import Decimal
import hashlib
import json
from pathlib import Path
import zipfile

from playwright.sync_api import sync_playwright

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / 'docs/investor-reports/2025-drawdown-explanation'
TITLE = '2025年极端行情与组合回撤说明'


def rows(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def check_april_position():
    """从全部当天资金持仓记录复算，不依赖报告写死的峰谷和数量。"""
    folder = ROOT / 'docs/reports/2025-IM2506-rolling-single-unit/dynamic'
    caps = {r['frame']: r for r in rows(folder / 'capital.csv') if r['day'] == '20250407'}
    grouped = {}
    for row in rows(folder / 'capital-positions.csv'):
        if row['frame'] in caps:
            grouped.setdefault(row['frame'], []).append(row)
    values = []
    for frame, legs in grouped.items():
        if {r['instrument'] for r in legs} != {'1', '34', '35'}:
            continue
        pnl = Decimal(0)
        for leg in legs:
            quantity = int(leg['quantity'])
            multiplier = 200 if leg['instrument'] == '1' else 100
            pnl += Decimal(leg['mark_points']) * quantity * multiplier
            pnl -= Decimal(leg['cost_cents']) / 100 * (1 if quantity > 0 else -1)
        values.append((frame, pnl))
    assert len(values) == 688
    assert min(pnl for _, pnl in values) == -163600
    assert max(pnl for _, pnl in values) == 4800
    first_low = next(frame for frame, pnl in values if pnl == -163600)
    stamp = dt.datetime.fromtimestamp(float(caps[first_low]['calendar_seconds']), dt.timezone.utc)
    assert stamp.strftime('%H:%M:%S.%f') == '14:27:02.400000'
    # 同一持仓期间，扣除该组合浮盈亏及利息后的账户余额应保持不变。
    balances = [Decimal(caps[f]['equity_cents']) / 100 - pnl + Decimal(caps[f]['interest_cents']) / 100 for f, pnl in values]
    assert max(balances) - min(balances) < Decimal('0.000001')
    return len(values)


def check_report():
    page_path = OUTPUT / (TITLE + '.html')
    manifest = json.loads((OUTPUT / 'source-manifest.json').read_text(encoding='utf-8'))
    assert hashlib.sha256(page_path.read_bytes()).hexdigest() == manifest['report_sha256']
    for name, digest in manifest['sources'].items():
        assert hashlib.sha256((ROOT / name).read_bytes()).hexdigest() == digest
    expected = []
    for folder, session in [('2025-IM2506-rolling-single-unit', '14'), ('2025-IM2512-rolling-opposite-study', '17')]:
        fills = [r for r in rows(ROOT / 'docs/reports' / folder / 'dynamic/fills.csv') if r['session'] == session]
        gross = sum(Decimal(r['realized_cents']) for r in fills) / 100
        fees = sum(Decimal(r['fee_cents']) for r in fills) / 100
        expected.extend([f'{gross:,.2f}', f'{fees:,.2f}', f'{gross-fees:,.2f}'])
    with zipfile.ZipFile(OUTPUT / (TITLE + '.zip')) as archive:
        assert archive.namelist() == [page_path.name]
        assert archive.read(page_path.name) == page_path.read_bytes()
    errors, network = [], []
    with sync_playwright() as runtime:
        browser = runtime.chromium.launch(channel='msedge', headless=True)
        page = browser.new_page(viewport={'width':1400, 'height':1000})
        page.on('pageerror', lambda error: errors.append(str(error)))
        page.on('request', lambda request: network.append(request.url) if request.url.startswith('http') else None)
        page.goto(page_path.as_uri())
        assert page.locator('a,script,iframe').count() == 0
        assert page.locator('h2').count() == 4
        assert page.locator('figure img').count() == 3
        for image in page.locator('figure img').all():
            image.evaluate('(e)=>e.decode()')
            assert image.evaluate('(e)=>e.naturalWidth>1500')
        text = page.locator('body').inner_text()
        for number in expected + ['168,401.68','165,455.68','163,600','164,240','36,120','24,520','8分24秒']:
            assert number in text, number
        for phrase in ['首个交易日','未分摊全账户融资利息','概率模型未经过实盘校准','无买盘','不能仅凭时间先后']:
            assert phrase in text, phrase
        page.screenshot(path=str(ROOT / 'build/investor-drawdown-desktop.png'))
        page.set_viewport_size({'width':390,'height':844})
        assert page.evaluate('document.documentElement.scrollWidth<=innerWidth')
        page.screenshot(path=str(ROOT / 'build/investor-drawdown-mobile.png'))
        browser.close()
    assert not errors and not network
    return {'browser':'Edge','images_loaded':3,'mobile_width':390,'external_links':0,'scripts':0,'network_requests':network,'js_errors':errors,'zip_matches_html':True}


def main():
    count = check_april_position()
    result = check_report()
    result.update(date='2026-12-16',april_position_snapshots=count,scope='真实归档→独立损益复算→投资人HTML→Edge及ZIP；未重跑策略或实盘')
    (OUTPUT / 'verification.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
    print(json.dumps(result,ensure_ascii=False))


if __name__ == '__main__':
    main()
