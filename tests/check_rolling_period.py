"""跨区间真实规则、盘口、账户及浏览器报告核验；不使用人工补齐的市场字段。"""
import argparse
import csv
import gzip
import hashlib
import json
from pathlib import Path
import sys

import numpy as np
import pandas as pd
from playwright.sync_api import sync_playwright

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'tools'))
from exit_schedule_comparison import read, digest
from spread_observations import source_path
from check_rolling_opposite_report import verify_rules, verify_accounts, scalar_minute


def choose_sources(output, metadata):
    """等距覆盖实际交易日，每日从单位份数最完整的K选源，不强套IM2512日期和行权价。"""
    days = sorted({item['day'] for item in metadata['inputs']})
    chosen = sorted({days[index] for index in [min(5,len(days)-1), len(days)//3, 2*len(days)//3, len(days)-1]})
    candidates = []
    for path in (output/'statistics').glob('*-u1.csv.gz'):
        frame = pd.read_csv(path)
        strike = int(path.name.split('-')[0][1:])
        for day in chosen:
            count = int(((frame['day']==int(day)) & frame['line1'].notna() & frame['line2'].notna()).sum())
            candidates.append((day, count, strike))
    return [(day, max((count,strike) for candidate,count,strike in candidates if candidate==day)[1]) for day in chosen]


def source_minutes(output):
    """逐档逐时点独立复算抽中的1至5份双向分钟中位数，读源前核对哈希。"""
    metadata = read(output/'baseline/run-metadata.json')
    universe = metadata['market_universe']
    source = {(item['day'],item['symbol']):item for item in metadata['inputs']}
    cases = []
    for day, strike in choose_sources(output, metadata):
        symbols = [universe['future_symbol']] + [f"{universe['option_month']}-{side}-{strike}" for side in 'CP']
        books, times = [], []
        for symbol in symbols:
            item = source[day,symbol]
            path = source_path(item['path'])
            assert digest(path)==item['sha256']
            with path.open(encoding='utf-8-sig',newline='') as stream:
                rows = list(csv.DictReader(stream))
            books.append(rows)
            times.append([int(np.datetime64(row['exch_time'],'ms').astype('int64')) for row in rows])
        checks = 0
        for units in range(1,6):
            frame = pd.read_csv(output/'statistics'/f'K{strike}-u{units}.csv.gz')
            valid = frame[(frame['day']==int(day)) & frame['line1'].notna() & frame['line2'].notna()]
            if valid.empty:
                continue
            selected = valid.iloc[len(valid)//2]
            midnight = int(np.datetime64(day[:4]+'-'+day[4:6]+'-'+day[6:],'ms').astype('int64'))
            expected = scalar_minute(books,times,midnight+int(selected['second'])*1000,strike,units)
            for direction,value in enumerate(expected):
                assert value is not None and abs(value-selected[f'line{direction+1}'])<1e-7
                checks += 1
        assert checks>=2, (day,strike,'缺少可独立核验的有效分钟')
        cases.append(dict(day=day,strike=strike,checks=checks))
    return cases


def browser_check(output, comparison):
    """真实Edge核对可见金额、全部事件、子报告链接及窄屏。"""
    errors = []
    with sync_playwright() as driver:
        browser = driver.chromium.launch(channel='msedge',headless=True)
        page = browser.new_page(viewport=dict(width=1600,height=1100))
        page.on('pageerror',lambda error:errors.append(str(error)))
        page.goto((output/'report.html').resolve().as_uri())
        row = page.locator('tr').filter(has_text='扣费扣息已实现净损益')
        for result in comparison['results']:
            assert format(result['net_realized_yuan'],',.2f') in row.inner_text()
        assert page.locator('table').last.locator('tr').count()==len(comparison['entry_bills'])+1
        page.screenshot(path=str(ROOT/'build'/('rolling-'+output.name+'.png')))
        page.get_by_role('link',name='动态组完整报告',exact=True).click()
        assert '开仓时锁定该笔历史目标' in page.locator('body').inner_text()
        page.go_back()
        page.set_viewport_size(dict(width=390,height=844))
        assert page.evaluate('document.documentElement.scrollWidth <= innerWidth+1')
        assert not errors, errors
        browser.close()
    return dict(browser='Edge',events=len(comparison['entry_bills']),width=390,errors=errors)


def archive_rules(output):
    """保留原CSV本机，压缩件逐字节核对后入Git；完整分钟统计不上传。"""
    archives = []
    for name in ['rolling-filter.csv','dynamic/entry-filter.csv']:
        path = output/name
        archive = path.with_suffix('.csv.gz')
        archive.write_bytes(gzip.compress(path.read_bytes(),mtime=0))
        assert hashlib.sha256(gzip.decompress(archive.read_bytes())).hexdigest()==digest(path)
        archives.append(dict(path=name,sha256=digest(path),archive=archive.relative_to(output).as_posix(),archive_sha256=digest(archive)))
    for item in read(output/'capital-evidence-archive.json'):
        assert hashlib.sha256(gzip.decompress((output/item['archive']).read_bytes())).hexdigest()==item['sha256']
    ignored = (output/'.gitignore').read_text(encoding='utf-8').rstrip()+'\nstatistics/\nrolling-filter.csv\ndynamic/entry-filter.csv\n'
    (output/'.gitignore').write_bytes(ignored.encode())
    (output/'rule-evidence-archive.json').write_bytes((json.dumps(archives,indent=2)+'\n').encode())


def main(output):
    """成功状态最后写入，源行情、资金及页面任一失败均不算完成。"""
    comparison = verify_accounts(output)
    verification = dict(rules=verify_rules(output),source_minutes=source_minutes(output),accounts=len(comparison['results']),browser=browser_check(output,comparison))
    archive_rules(output)
    verification['source_sha256'] = {name:digest(Path(name)) for name in ['tests/check_rolling_period.py','tests/check_rolling_opposite_report.py','tools/rolling_opposite_report.py','tools/rolling_period_report.py']}
    verification['comparison_sha256'] = digest(output/'comparison.json')
    verification['report_sha256'] = digest(output/'report.html')
    (output/'comparison-verification.json').write_bytes((json.dumps(verification,indent=2)+'\n').encode())
    print(json.dumps(verification,ensure_ascii=True),flush=True)


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output',type=Path)
    main(parser.parse_args().output)
