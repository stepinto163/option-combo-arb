"""生成两段回测的逐笔开仓经济账单；保留输入哈希，不修改原交易。"""
import argparse
import csv
import gzip
import json
from collections import Counter
from datetime import datetime
from pathlib import Path

from opening_economics import actual_opening, decision_prices, economics, moment, opening_fees, quote_at_entries, records, signal_margin, signs, vwap
from spread_observations import file_digest

ROOT = Path(__file__).resolve().parents[1]
FILES = ('run-metadata.json','cycles.csv','decisions.csv','orders.csv','fills.csv','opening-budgets.csv','capital-summary.json','summary.json')


def read(path):
    return json.loads(path.read_text(encoding='utf8'))


def source_data(spec):
    folder = ROOT/spec['path']
    meta = read(folder/'run-metadata.json')
    if meta['state'] != 'completed_and_independently_checked':
        raise ValueError('来源回测尚未核验完成')
    result = dict(folder=folder, metadata=meta)
    for name in ('cycles','decisions','orders','fills','opening-budgets'):
        result[name] = records(folder/(name+'.csv'))
    capital = folder/'capital.csv'
    if not capital.exists():
        capital = folder/'capital.csv.gz'
    result['capital'] = records(capital)
    result['hashes'] = {name:file_digest(folder/name) for name in FILES}
    result['hashes'][capital.name] = file_digest(capital)
    return result


def opening_items(source):
    instruments = {item['symbol']:item['instrument'] for item in source['metadata']['inputs']}
    future = next(name for name in instruments if name.startswith('IM'))
    month = 'MO'+future[2:]
    result, requests = [], []
    for cycle in source['cycles']:
        # 同时刻会检查两个方向；有效盘口不代表该方向达标或实际报单。
        decision = next(d for d in source['decisions'] if d['session']==cycle['session'] and d['kind']=='0' and d['issue']=='valid' and d['direction']==cycle['direction'] and float(d['line_points'])>=float(d['threshold_points'])-1e-8)
        order_index, order = next((i,o) for i,o in enumerate(source['orders']) if o['session']==cycle['session'] and o['action']=='submit' and o['offset']=='0')
        assert order['day']==decision['day'] and order['time']==decision['time']
        symbols = [future, f"{month}-C-{cycle['strike']}", f"{month}-P-{cycle['strike']}"]
        ids = [instruments[name] for name in symbols]
        future_order = next(o for o in source['orders'] if o['session']==cycle['session'] and o['action']=='submit' and o['offset']=='0' and o['instrument']==ids[0])
        if (future_order['side']=='buy') != (decision['direction']=='sell_synthetic'):
            raise ValueError('开仓决策方向与真实报单不一致')
        result.append(dict(cycle=cycle, decision=decision, first_order=order, order_index=order_index, instruments=ids, symbols=symbols))
        requests.extend((cycle['session'],decision['day'],decision['time'],instrument) for instrument in ids)
    return result, requests


def before_account(source, item):
    """使用首次报单前、当前周期首次成交前的账本；只向开仓时刻补计已知利息。"""
    order, cycle = item['first_order'], item['cycle']
    first_fill = next(i for i,f in enumerate(source['fills']) if f['session']==cycle['session'])
    eligible = [f for f in source['capital'] if int(f['mono_ns'])<=int(order['mono_ns']) and int(f['order_event_count'])<=item['order_index'] and int(f['fill_count'])<=first_fill]
    frame = eligible[-1]
    if int(frame['fill_count']) != first_fill or float(frame['margin_cents']) != 0 or float(frame['frozen_cents']) != 0:
        raise ValueError('开仓前账本不是已归零状态，需单独分摊存量风险')
    policy = source['metadata']['capital_policy']
    delta = (int(order['mono_ns']) % (86400*10**9))/1e9
    start = datetime.strptime(order['day'],'%Y%m%d')
    elapsed = (start-datetime(1970,1,1)).total_seconds()+delta-float(frame['calendar_seconds'])
    interest = policy['borrowed_cents']*(policy['annual_rate']+policy['funding_spread_bps']/10000)*elapsed/(policy['day_basis']*86400)
    return dict(frame=frame, collateral_yuan=(float(frame['collateral_cents'])-interest)/100,
                additional_interest_yuan=interest/100, order_index=item['order_index'], first_fill_index=first_fill)


def pretrade_bill(item, quotes, before, policy, expiry, config):
    """本函数没有接收未来成交/平仓结果；所有结论由开仓日志和当时资金条件决定。"""
    cycle, decision = item['cycle'], item['decision']
    units = int(decision['future_target'])
    if int(decision['option_target']) != 2*units or units!=int(cycle['units']):
        raise ValueError('三腿目标配比不一致')
    quantities = signs(decision['direction'], units)
    prices = decision_prices(decision)
    fees = opening_fees(prices,quantities,policy)
    start = moment(decision['day'],decision['time'])
    bill = economics(prices,quantities,int(cycle['strike']),start,expiry,fees,config)
    if abs(bill['entry_spread']-float(decision['line_points']))>1e-6:
        raise ValueError('三腿决策价量与信号价差不一致')
    raw_prices = [vwap(q,'ask' if n>0 else 'bid',abs(n)) for q,n in zip(quotes,quantities)]
    ages = [(start-datetime.fromisoformat(q['exch_time'])).total_seconds()*1000 for q in quotes]
    if min(ages)<0:
        raise ValueError('使用未来盘口')
    bill.update(raw_quote_prices=raw_prices, raw_minus_decision_points=[a-b for a,b in zip(raw_prices,prices)],
                quote_age_ms=ages, pre_account=before,
                capital=signal_margin(prices,quantities,int(cycle['strike']),quotes,policy,before['collateral_yuan'],fees))
    return bill


def build_segment(spec, config):
    source = source_data(spec)
    policy = source['metadata']['capital_policy']
    if policy['initial_cents']!=150000000 or policy['borrowed_cents']/100!=config['borrowed_yuan'] or policy['annual_rate']!=config['annual_rate']:
        raise ValueError('来源账户资金口径与本次要求不符')
    items, requests = opening_items(source)
    quote_bank, quote_evidence = quote_at_entries(source['metadata'], requests)
    expiry = datetime.fromisoformat(spec['expiry']+'T15:00:00')
    bills = []
    for item in items:
        cycle, decision = item['cycle'], item['decision']
        quotes = [quote_bank[cycle['session'],i] for i in item['instruments']]
        signal = pretrade_bill(item,quotes,before_account(source,item),policy,expiry,config)
        budgets = [b for b in source['opening-budgets'] if b['session']==cycle['session'] and b['candidate']==decision['candidate'] and b['strike']==cycle['strike'] and b['day']==decision['day'] and b['time']==decision['time']]
        signal['opening_budget'] = budgets[-1] if budgets else None
        actual = actual_opening(cycle,source['fills'],item['instruments'],signal['quantities'],expiry,config)
        bills.append(dict(symbol=spec['name'],session=cycle['session'],strike=int(cycle['strike']),units=int(cycle['units']),
                          direction=cycle['direction'], opened_at=moment(decision['day'],decision['time']).isoformat(sep=' '),
                          expiry=spec['expiry'],symbols=item['symbols'],signal=signal,actual=actual,
                          evidence=dict(decision=decision,first_order=item['first_order'],quotes=quotes),
                          observed_result=dict(gross_yuan=int(cycle['realized_gross_cents'])/100,fees_yuan=int(cycle['fee_cents'])/100,
                                               closed_at=moment(cycle['close_day'],cycle['close_time']).isoformat(sep=' '),exit_reason=cycle['exit_reason'])))
    for name, expected in source['hashes'].items():
        if file_digest(source['folder']/name)!=expected:
            raise ValueError('处理期间来源报告发生变化')
    return dict(spec=spec,bills=bills,source_hashes=source['hashes'],source_quotes=quote_evidence,
                summary=dict(cycles=len(bills),signal_classes=dict(Counter(b['signal']['classification'] for b in bills)),
                             actual_complete=sum(b['actual']['complete'] for b in bills),
                             actual_classes=dict(Counter(b['actual']['classification'] for b in bills if b['actual']['complete'])),
                             quote_mismatch_bills=sum(any(abs(x)>1e-6 for x in b['signal']['raw_minus_decision_points']) for b in bills)))


def write_csv(output, segments):
    rows = []
    for segment in segments:
        for bill in segment['bills']:
            row = {key:bill[key] for key in ('symbol','session','strike','units','direction','opened_at','expiry')}
            for name in ('signal','actual'):
                row.update({name+'_'+key:value for key,value in bill[name].items() if value is None or isinstance(value,(str,int,float,bool))})
            row.update({'capital_'+key:value for key,value in bill['signal']['capital'].items() if isinstance(value,(int,float))})
            rows.append(row)
    fields = list(dict.fromkeys(key for row in rows for key in row))
    with (output/'bills.csv').open('w',encoding='utf-8-sig',newline='') as stream:
        writer = csv.DictWriter(stream,fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config',type=Path,default=ROOT/'configs/opening-economics-study.json')
    parser.add_argument('--output',type=Path,required=True)
    args = parser.parse_args()
    if args.output.exists():
        raise ValueError('保留原报告，请使用不存在的输出目录')
    config = read(args.config)
    source_names = ('opening_economics.py','build_opening_economics.py','opening_economics_report.py')
    source_hashes = {name:file_digest(Path(__file__).with_name(name)) for name in source_names}
    segments = [build_segment(spec,config) for spec in config['reports']]
    args.output.mkdir(parents=True)
    payload = dict(config=config,segments=segments)
    (args.output/'bills.json').write_bytes((json.dumps(payload,ensure_ascii=False,indent=2,allow_nan=False)+'\n').encode())
    write_csv(args.output,segments)
    from opening_economics_report import render
    render(args.output,payload)
    manifest = dict(state='completed',config_sha256=file_digest(args.config),source_sha256=source_hashes,
                    artifacts={name:file_digest(args.output/name) for name in ('bills.json','bills.csv','report.html','report.md')})
    (args.output/'manifest.json').write_bytes((json.dumps(manifest,ensure_ascii=False,indent=2)+'\n').encode())
    (args.output/'.gitattributes').write_bytes(b'* -text whitespace=cr-at-eol\n')
    print(json.dumps([dict(name=s['spec']['name'],**s['summary']) for s in segments],ensure_ascii=False),flush=True)


if __name__=='__main__':
    main()
