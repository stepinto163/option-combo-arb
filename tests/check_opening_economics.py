"""真实原报告→源盘口→经济账单→Edge验收；独立核算，不执行新策略。"""
import csv
import gzip
import hashlib
import json
import math
import sys
from collections import defaultdict
from datetime import datetime
from decimal import Decimal, ROUND_HALF_UP
from pathlib import Path
from playwright.sync_api import sync_playwright

ROOT=Path(__file__).resolve().parents[1]


def read(path):return json.loads(path.read_text(encoding='utf8'))
def digest(path):return hashlib.sha256(path.read_bytes()).hexdigest()
def close(a,b):assert math.isclose(a,b,abs_tol=.011), (a,b)


def source_path(path):
    return Path(path[5].upper()+':/'+path[7:]) if path.startswith('/mnt/') and sys.platform=='win32' else Path(path)


def check_bill(b,config):
    s=b['signal'];d=b['evidence']['decision'];q=s['quantities'];p=s['prices'];k=b['strike']
    assert d['direction']==b['direction'] and float(d['line_points'])>=float(d['threshold_points'])
    assert (q[0]>0)==(b['direction']=='sell_synthetic') and q[1]==-2*q[0] and q[2]==2*q[0]
    for settlement in (k*.8,k,k*1.2):
        payoff=q[0]*200*(settlement-p[0])+q[1]*100*(max(settlement-k,0)-p[1])+q[2]*100*(max(k-settlement,0)-p[2])
        close(payoff,s['terminal_gross_yuan'])
    days=(datetime.fromisoformat(b['expiry']+'T15:00:00')-datetime.fromisoformat(b['opened_at'])).total_seconds()/86400
    interest=1500000*.03*days/365
    close(interest,s['interest_to_expiry_yuan'])
    upper=s['terminal_gross_yuan']-s['opening_fee_yuan']-interest
    reserve=p[0]*200*abs(q[0])*.0001+8*abs(q[0])
    close(upper,s['net_upper_before_delivery_yuan']);close(upper-reserve,s['net_scenario_yuan'])
    expected='upper_negative' if upper<0 else 'fee_scenario_negative' if upper-reserve<0 else 'positive_unverified'
    assert expected==s['classification']
    assert all(abs(delta)<1e-6 for delta in s['raw_minus_decision_points'])
    for quote, quantity, expected_price in zip(b['evidence']['quotes'],q,p):
        side='ask' if quantity>0 else 'bid'; left=abs(quantity); cost=0
        for level in range(1,6):
            take=min(left,int(quote[f'{side}_volume_{level}']))
            if take: cost+=take*float(quote[f'{side}_price_{level}']);left-=take
        assert left==0
        close(cost/abs(quantity),expected_price)
    expected_fee=float((Decimal(str(p[0]))*abs(q[0])*200*Decimal('0.000023')).quantize(Decimal('.01'),rounding=ROUND_HALF_UP))+sum(abs(x) for x in q[1:])*15
    close(expected_fee,s['opening_fee_yuan'])
    before=s['pre_account'];f=before['frame'];o=b['evidence']['first_order']
    assert int(f['mono_ns'])<=int(o['mono_ns']) and int(f['order_event_count'])<=before['order_index']
    assert int(f['fill_count'])==before['first_fill_index'] and float(f['margin_cents'])==0 and float(f['frozen_cents'])==0
    a=b['actual']
    if not a['complete']:
        assert 'terminal_gross_yuan' not in a
        return
    actual_prices=[]
    for symbol in b['symbols']:
        index=b['symbols'].index(symbol)
        instrument='1' if index==0 else next(x['instrument'] for x in a['opening_fills'] if (int(x['instrument'])%2==0)==(index==1) and x['instrument']!='1')
        fs=[x for x in a['opening_fills'] if x['instrument']==instrument]
        assert sum(int(x['quantity']) for x in fs)==abs(q[index])
        actual_prices.append(sum(float(x['price_points'])*int(x['quantity']) for x in fs)/abs(q[index]))
    for x,y in zip(actual_prices,a['prices']):close(x,y)
    close(sum(int(x['fee_cents']) for x in a['opening_fills'])/100,a['opening_fee_yuan'])


def check_raw_quotes(segment):
    metadata=read(ROOT/segment['spec']['path']/'run-metadata.json')
    files={(x['day'],x['symbol']):x for x in metadata['inputs']}
    queries=defaultdict(list)
    for b in segment['bills']:
        for symbol,quote in zip(b['symbols'],b['evidence']['quotes']):
            item=files[b['evidence']['decision']['day'],symbol]
            queries[item['path']].append((datetime.fromisoformat(b['opened_at']),quote,item['sha256']))
    for name,targets in queries.items():
        path=source_path(name);assert digest(path)==targets[0][2]
        targets.sort(key=lambda x:x[0]);pos=0;last=None
        with path.open(encoding='utf-8-sig',newline='') as stream:
            for row in csv.DictReader(stream):
                time=datetime.fromisoformat(row['exch_time'])
                while pos<len(targets) and time>targets[pos][0]:
                    assert last==targets[pos][1]
                    pos+=1
                if pos==len(targets):break
                last=row
        while pos<len(targets):
            assert last==targets[pos][1];pos+=1
    return len(queries)


def verify_data(output):
    manifest=read(output/'manifest.json');payload=read(output/'bills.json');count=0
    assert manifest['state']=='completed'
    assert digest(ROOT/'configs/opening-economics-study.json')==manifest['config_sha256']
    for name,value in manifest['source_sha256'].items():assert digest(ROOT/'tools'/name)==value
    for name,value in manifest['artifacts'].items():assert digest(output/name)==value
    for seg in payload['segments']:
        for name,value in seg['source_hashes'].items():assert digest(ROOT/seg['spec']['path']/name)==value
        with (ROOT/seg['spec']['path']/'fills.csv').open(encoding='utf8') as stream: fills=list(csv.DictReader(stream))
        capital=read(ROOT/seg['spec']['path']/'capital-summary.json')
        for b in seg['bills']:
            check_bill(b,payload['config'])
            previous=fills[:b['signal']['pre_account']['first_fill_index']]
            elapsed=(datetime.fromisoformat(b['opened_at'])-datetime(1970,1,1)).total_seconds()-capital['start_calendar_seconds']
            cash=1500000+sum(int(f['realized_cents'])-int(f['fee_cents']) for f in previous)/100-1500000*.03*elapsed/86400/365
            close(cash,b['signal']['pre_account']['collateral_yuan'])
        count+=check_raw_quotes(seg)
    bills=[b for s in payload['segments'] for b in s['bills']]
    assert len(bills)==87 and sum(b['actual']['complete'] for b in bills)==86
    assert sum(b['signal']['classification']=='upper_negative' for b in bills)==84
    assert sum(b['signal']['classification']=='fee_scenario_negative' for b in bills)==2
    assert sum(b['signal']['classification']=='positive_unverified' for b in bills)==1
    print(f'DATA PASS 87 bills / 86 complete; {count} raw CSV files; directions, cashflows, financing and cutoff checks',flush=True)
    return payload


def verify_browser(output):
    with sync_playwright() as p:
        b=p.chromium.launch(channel='msedge',headless=True);page=b.new_page(viewport={'width':1500,'height':1100})
        errors=[];page.on('pageerror',lambda e:errors.append(str(e)))
        page.goto((output/'report.html').as_uri());assert page.locator('tbody.bill:visible').count()==87
        page.screenshot(path=str(ROOT/'build/opening-economics.png'))
        page.locator('#symbol').select_option('IM2512');assert page.locator('tbody.bill:visible').count()==19
        page.locator('#state').select_option('fee_scenario_negative');assert page.locator('tbody.bill:visible').count()==1
        row=page.locator('tbody.bill:visible');assert '7300/买合成' in row.inner_text();row.locator('summary').click();assert '实际建仓价差' in row.inner_text()
        page.locator('#clear').click();page.locator('#state').select_option('positive_unverified');assert page.locator('tbody.bill:visible').count()==1
        assert 'IM2606/73' in page.locator('tbody.bill:visible').inner_text()
        page.locator('tbody.bill:visible summary').click();page.screenshot(path=str(ROOT/'build/opening-economics-exception.png'))
        page.locator('#query').fill('不存在');assert page.locator('tbody.bill:visible').count()==0
        page.locator('#clear').click();page.set_viewport_size({'width':390,'height':844});assert page.evaluate('document.documentElement.scrollWidth<=innerWidth')
        assert not errors,errors;b.close()


if __name__=='__main__':
    output=Path(sys.argv[1]).resolve();verify_data(output);verify_browser(output)
    print('PASS Edge all rows, filters, reverse direction, exception detail and mobile')
