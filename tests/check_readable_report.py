from pathlib import Path
from playwright.sync_api import sync_playwright
import json

root = Path.cwd()
with sync_playwright() as p:
    browser = p.chromium.launch(channel='msedge', headless=True)
    page = browser.new_page(viewport={'width': 1440, 'height': 1000}, timezone_id='Asia/Shanghai')
    errors=[]
    page.on('pageerror',lambda error: errors.append(str(error)))
    page.goto((root/'docs/reports/2026-05-11-probability-10ms/spread-interactive.html').as_uri())
    page.wait_for_selector('.plotly .main-svg')
    assert page.locator('#facts tr').count() == 7
    assert '09:30' in page.evaluate("document.getElementById('chart').layout.xaxis.range[0]")
    page.screenshot(path=str(root/'build/readable-open.png'), full_page=True)
    box=page.locator('.nsewdrag').first.bounding_box()
    before=page.evaluate("JSON.stringify(document.getElementById('chart').layout.xaxis.range)")
    page.mouse.move(box['x']+box['width']*.25,box['y']+box['height']*.2)
    page.mouse.down()
    page.mouse.move(box['x']+box['width']*.75,box['y']+box['height']*.8,steps=12)
    page.mouse.up()
    page.wait_for_function("JSON.stringify(document.getElementById('chart').layout.xaxis.range)!=="+json.dumps(before))
    page.locator('#reset').click()
    assert page.evaluate("JSON.stringify(document.getElementById('chart').layout.xaxis.range)")==before
    page.locator('#close').click()
    page.wait_for_function("document.getElementById('close').classList.contains('active')")
    assert page.locator('#facts tr').count() == 13
    page.screenshot(path=str(root/'build/readable-close.png'), full_page=True)
    page.locator('#all').click()
    page.wait_for_function("document.getElementById('chart').layout.xaxis.rangebreaks.length===3")
    assert page.locator('#facts tr').count() == 19
    page.screenshot(path=str(root/'build/readable-all.png'), full_page=True)
    page.locator('#cycle').select_option('3')
    page.locator('#close').click()
    assert '尚未触发平仓' in page.locator('#caption').inner_text()
    page.locator('#open').click()
    page.wait_for_selector('.plotly .main-svg')
    assert page.locator('#facts tr').count() == 7
    page.goto((root/'docs/reports/2026-05-11-probability-10ms/report.html').as_uri())
    assert page.locator('img').count() == 4
    assert page.locator('a[href="spread-interactive.html"]').count() == 1
    assert page.evaluate('Array.from(document.images).every(i=>i.complete && i.naturalWidth>0)')
    assert not errors, errors
    browser.close()
print('PASS Edge: open/close/all/unfinished cycle, four report images, Asia/Shanghai timestamps; no JS errors')
