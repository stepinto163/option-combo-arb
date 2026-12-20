"""核验真实峰谷数据与离线页面交互；从项目根目录运行，需本机Edge。"""
import datetime as dt
import hashlib
import json
from pathlib import Path
from playwright.sync_api import sync_playwright

folder=Path('docs/reports/2025-drawdown-diagnosis').resolve()
data=json.loads((folder/'chart-data.json').read_text(encoding='utf-8'))
evidence=json.loads((folder/'evidence.json').read_text(encoding='utf-8'))
for case, item in zip(data,evidence):
    trough=item['snapshots'][-1]
    moment=dt.datetime.fromisoformat(case['trough'])
    frame=next(row for row in case['capital'] if row['frame']==trough['capital']['frame'])
    assert abs(frame['equity']-float(trough['capital']['equity_cents'])/100)<1e-7
    for leg, source in zip(case['legs'],trough['legs']):
        source_path=Path(source['source']['path'].replace('/mnt/d/', 'D:/'))
        assert hashlib.sha256(source_path.read_bytes()).hexdigest()==leg['source_sha256']
        point=[p for p in leg['points'] if dt.datetime.fromisoformat(p['time'])<=moment][-1]
        for side in ['bid','ask']:
            quantity=int(source['quote'][side+'_volume_1'])
            expected=float(source['quote'][side+'_price_1']) if quantity else None
            assert point[side]==expected,(case['key'],leg['symbol'],side,point[side],expected)
errors=[]
remote=[]
with sync_playwright() as runtime:
    browser=runtime.chromium.launch(channel='msedge',headless=True)
    page=browser.new_page(viewport={'width':1440,'height':1000})
    page.on('pageerror',lambda e:errors.append(str(e)))
    page.on('request',lambda req:remote.append(req.url) if req.url.startswith('http') else None)
    page.goto((folder/'report.html').as_uri())
    assert page.locator('figure img').count()==3
    for image in page.locator('figure img').all():
        image.scroll_into_view_if_needed()
        image.evaluate('(e)=>e.decode()')
        assert image.evaluate('(e)=>e.naturalWidth>1500')
    for case in data:
        page.get_by_role('link',name='打开'+case['key']+'交互图：放大时段、隐藏曲线、查看每张报价及数量').click()
        page.wait_for_function("document.querySelector('.js-plotly-plot')?.data?.length===10")
        page.locator('.legendtoggle').first.click()
        page.wait_for_function("document.querySelector('.js-plotly-plot').data[0].visible==='legendonly'")
        old=page.evaluate("document.querySelector('.js-plotly-plot').layout.xaxis.range")
        box=page.locator('.nsewdrag').first.bounding_box()
        page.mouse.move(box['x']+box['width']*.2,box['y']+box['height']*.2)
        page.mouse.down()
        page.mouse.move(box['x']+box['width']*.65,box['y']+box['height']*.8,steps=10)
        page.mouse.up()
        page.wait_for_function('(old)=>JSON.stringify(document.querySelector(".js-plotly-plot").layout.xaxis.range)!==JSON.stringify(old)',arg=old)
        ranges=page.evaluate("[1,2,3,4].map(i=>document.querySelector('.js-plotly-plot').layout['xaxis'+(i===1?'':i)].range)")
        assert all(r==ranges[0] for r in ranges)
        if case['key']=='IM2512':
            page.screenshot(path=str(Path('build/drawdown-browser-preview.png').resolve()),full_page=True)
        page.goto((folder/'report.html').as_uri())
    page.set_viewport_size({'width':390,'height':844})
    assert page.evaluate('document.documentElement.scrollWidth<=window.innerWidth')
    browser.close()
assert not errors,errors
assert not remote,remote
result={'date':'2026-12-16','source_hash_checks':6,'trough_quote_checks':12,'capital_trough_checks':2,'images_loaded':3,'interactive_charts':2,'legend_clicks':2,'mouse_zoom_shared_axes':2,'browser':'Edge','mobile_report_width':390,'js_errors':errors,'remote_requests':remote,'report_sha256':hashlib.sha256((folder/'report.html').read_bytes()).hexdigest(),'scope':'原行情/资金快照→绘图→报告→Edge实际加载、图例与缩放；未重跑策略或实盘'}
(folder/'chart-verification.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
print(json.dumps(result,ensure_ascii=False))
