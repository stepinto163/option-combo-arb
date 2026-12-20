"""验收2025投资人报告：原始归档到绩效、逐笔事件、HTML及外发包的完整链路。"""
import hashlib
import json
import math
from pathlib import Path
import re
import statistics
import sys
import zipfile

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
from playwright.sync_api import sync_playwright
from build_investor_year2025 import OUTPUT,FILENAME,ZIPNAME,load_cases
from build_investor_reports import load_case,CASES
from investor_report_events import render_events
from check_investor_reports import check_cycle_rows,check_event_counts


def verify_finance(data):
    """独立用日末权益重算收益、年化、样本夏普及借款自然秒利息。"""
    previous=150000000
    returns=[]
    for row in data['daily']:
        equity=float(row['equity_cents'])
        returns.append(equity/previous-1)
        previous=equity
    capital,metrics=data['capital'],data['metrics']
    duration=capital['end_calendar_seconds']-capital['start_calendar_seconds']
    interest=150000000*.03*duration/(365*86400)
    gross=sum(int(row['realized_gross_cents']) for row in data['cycles'])
    fees=sum(int(row['fee_cents']) for row in data['cycles'])
    assert abs(interest-capital['interest_cents'])<.01
    assert abs((gross-fees-interest)-metrics['net_realized_cents'])<.01
    assert abs(metrics['account_return']-(previous/150000000-1))<1e-12
    assert abs(metrics['annualized_account_return']-metrics['account_return']*365*86400/duration)<1e-12
    sharpe=statistics.mean(returns)/statistics.stdev(returns)*math.sqrt(252)
    assert abs(sharpe-metrics['sharpe'])<1e-12


def verify_segment(page,data):
    """逐周期检查金额和事件数量，展开真实目标锁定行及未平/亏损记录。"""
    section=page.locator(f".segment[data-symbol={data['symbol']}]")
    check_cycle_rows(section,data['cycles'])
    check_event_counts(section,data['cycles'],data['orders'],data['fills'],data['decisions'])
    text=section.inner_text()
    assert f"{data['metrics']['annualized_account_return']:.4%}" in text
    assert f"{data['metrics']['sharpe']:.4f}" in text
    assert f"{data['metrics']['net_realized_cents']/100:,.2f}" in text
    for index,cycle in enumerate(data['cycles']):
        panel=section.locator('.cycle-detail').nth(index)
        locks=[r for r in data['decisions'] if r['session']==cycle['session'] and r['kind']=='5']
        assert len(locks)==1
        assert panel.locator('tr').filter(has_text='锁定本周期平仓目标').count()==1
        assert f"锁定为{locks[0]['threshold_points']}点" in panel.locator('.event-table').text_content()
        special=index==0 or cycle['flat_verified']!='1' or int(cycle['realized_gross_cents'])<int(cycle['fee_cents'])
        if special:
            panel.locator('summary').click()
            assert panel.get_attribute('open') is not None
            if cycle['flat_verified']!='1':
                assert '期末未平仓' in panel.inner_text()
            panel.locator('summary').click()


def verify_browser(data):
    """无外链、无联网，实际点击展开；桌面和手机视口均可查看。"""
    failures=[]
    with sync_playwright() as p:
        browser=p.chromium.launch(channel='msedge',headless=True)
        page=browser.new_page(viewport={'width':1450,'height':1100})
        page.on('pageerror',lambda e:failures.append(str(e)))
        page.on('request',lambda r:failures.append(r.url) if r.url.startswith(('http:','https:')) else None)
        page.goto((OUTPUT/FILENAME).as_uri())
        assert page.locator('a,script,link,iframe,object').count()==0
        assert page.locator('img').evaluate('(e)=>e.complete && e.naturalWidth>1000')
        text=page.locator('body').inner_text()
        assert not re.search(r'\b(ChatGPT|GPT|Codex|AI)\b|独立核验|run-metadata|/mnt/|D:/|IM2603',text)
        assert '64,414.67' in text and '63,534.67' in text and '231' in text
        assert '未模拟连续换月' in text and '不是严格未见样本' in text
        page.screenshot(path=str(ROOT/'build/investor-2025-top.png'))
        for item in data:
            verify_segment(page,item)
        page.get_by_role('heading',name='分段账户净值',exact=True).scroll_into_view_if_needed()
        page.screenshot(path=str(ROOT/'build/investor-2025-chart.png'))
        page.set_viewport_size({'width':390,'height':844})
        assert page.evaluate('document.documentElement.scrollWidth<=innerWidth')
        page.evaluate('window.scrollTo(0,0)')
        page.screenshot(path=str(ROOT/'build/investor-2025-mobile.png'))
        assert not failures,failures
        browser.close()
    return {'browser':'Edge','mobile_width':390,'external_requests_or_js_errors':failures}


def main():
    """外发包仅含报告；维护清单与核验记录留在本机项目，不混入ZIP。"""
    data=load_cases()
    for item in data:
        verify_finance(item)
    with zipfile.ZipFile(OUTPUT/ZIPNAME) as archive:
        assert archive.namelist()==[FILENAME]
        assert archive.read(FILENAME)==(OUTPUT/FILENAME).read_bytes()
    # 动态事件新增“锁定”文案，原固定策略事件渲染须逐字节保持原样。
    for name,_,_,filename in CASES:
        previous=(ROOT/'docs/investor-reports/2026-05-11-to-06-05'/filename).read_text(encoding='utf-8')
        assert render_events(load_case(name)) in previous
    result={'finance_segments':4,'cycles':sum(len(x['cycles']) for x in data),'closed_complete':sum(x['summary']['completed_held_cycles'] for x in data),'trading_days':sum(len(x['daily']) for x in data),'browser':verify_browser(data),'fixed_report_event_compatibility':3}
    result['source_sha256'] = {name:hashlib.sha256((ROOT/name).read_bytes()).hexdigest() for name in ['tools/build_investor_year2025.py','tools/investor_report_events.py','tests/check_investor_year2025.py']}
    result['report_sha256']=hashlib.sha256((OUTPUT/FILENAME).read_bytes()).hexdigest()
    result['zip_sha256']=hashlib.sha256((OUTPUT/ZIPNAME).read_bytes()).hexdigest()
    (OUTPUT/'verification.json').write_bytes((json.dumps(result,ensure_ascii=False,indent=2)+'\n').encode())
    print(json.dumps(result,ensure_ascii=True))


if __name__=='__main__':
    main()
