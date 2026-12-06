"""资金与整批多份的CSV端到端用例；不是历史行情或真实柜台验收。"""
import csv
import datetime as dt
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
from backtest_fixtures import fixture
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from capital_report import load_policy, verify_capital
from backtest_week import verify_results

binary = sys.argv[1]
source = Path(__file__).resolve().parents[1] / 'configs/capital-borrowed-1m.cfg'
base = source.read_text(encoding='utf8')

def policy(path, changes):
    lines = []
    for line in base.splitlines():
        key = line.split('=', 1)[0]
        lines.append(f'{key}={changes[key]}' if key in changes else line)
    path.write_text('\n'.join(lines)+'\n', encoding='utf8')

def deepen(folder, shock=False, partial=False):
    for path in folder.glob('*.csv'):
        with path.open(newline='') as stream:
            reader = csv.DictReader(stream)
            fields = reader.fieldnames
            rows = list(reader)
        for index, row in enumerate(rows):
            for key in row:
                if '_volume_' in key:
                    row[key] = '2' if partial and index == 1 else '20'
            if shock and path.stem == 'IM2606' and index >= 3:
                row['price'] = '6800'
                for level in range(1, 6):
                    row[f'bid_price_{level}'] = f'{6800 - .2*(level-1):.1f}'
                    row[f'ask_price_{level}'] = f'{6800.2 + .2*(level-1):.1f}'
        with path.open('w', newline='') as stream:
            writer = csv.DictWriter(stream, fields)
            writer.writeheader()
            writer.writerows(rows)

def run(root, output, config, start='20260511', end='20260511', legacy=False, exit_mode='scheduled'):
    command=[binary,str(root),start,end,str(output),'10','0','0','next-quote' if legacy else 'probability-bridge','1','20261201','.5','1000',str(config)]
    if exit_mode != 'scheduled':
        command.append(exit_mode)
    result=subprocess.run(command,capture_output=True,text=True,timeout=30)
    assert result.returncode == 0, result.stderr
    inputs=[]
    symbols=['IM2606']+[f'MO2606-{side}-{strike}' for strike in range(7600,9501,100) for side in 'CP']
    for path in sorted(root.glob('*/*/*.csv')):
        inputs.append(dict(day=path.parent.name,instrument=str(symbols.index(path.stem)+1),path=str(path)))
    metadata=dict(capital_policy=load_policy(config),inputs=inputs,latency_ms=10,model='next-quote' if legacy else 'probability-bridge',loss_weight=1,shared_fraction=.5,seed=20261201,max_bridge_gap_ms=1000)
    verify_results(output,inputs,10,metadata)
    verify_capital(output,metadata)
    return json.loads((output/'engine-summary.json').read_text()),json.loads((output/'capital-summary.json').read_text())

with tempfile.TemporaryDirectory() as directory:
    temp=Path(directory)
    root=temp/'data'
    times=['09:30:00.100000','09:30:00.600000','09:30:01.100000','09:30:01.600000','09:30:02.100000']
    folder=fixture(root,20260511,times,closing=True)
    deepen(folder)
    config=temp/'capital.cfg'
    policy(config,dict(initial_cents=400000000,borrowed_cents=400000000,max_batch_units=3))
    summary,capital=run(root,temp/'multi',config)
    assert summary['active']==0 and summary['realized_gross_cents']==348000,summary
    with (temp/'multi/orders.csv').open() as stream:
        orders=list(csv.DictReader(stream))
    assert [int(row['quantity']) for row in orders[:3]]==[3,6,6],orders[:3]
    assert capital['interest_cents']>0 and capital['fee_cents']>0
    print('PASS batch sizing: 3 futures + 6 calls + 6 puts; normalized spread unchanged, complete close, fees/cash/margin checked')
    # 反转选中期权的报价，覆盖买合成/卖期货及卖方Put保证金。
    reverse_root=temp/'reversedata'
    reverse_folder=fixture(reverse_root,20260511,times,closing=True)
    deepen(reverse_folder)
    call_path=reverse_folder/'MO2606-C-8700.csv'
    put_path=reverse_folder/'MO2606-P-8700.csv'
    with call_path.open(newline='') as stream:
        reader=csv.DictReader(stream)
        fields=reader.fieldnames
        call_rows=list(reader)
    with put_path.open(newline='') as stream:
        put_rows=list(csv.DictReader(stream))
    for call_row,put_row in zip(call_rows,put_rows):
        for key in fields:
            if key=='price' or '_price_' in key:
                call_row[key],put_row[key]=put_row[key],call_row[key]
    for path,rows in [(call_path,call_rows),(put_path,put_rows)]:
        with path.open('w',newline='') as stream:
            writer=csv.DictWriter(stream,fields)
            writer.writeheader()
            writer.writerows(rows)
    summary,capital=run(reverse_root,temp/'reverse',config)
    with (temp/'reverse/cycles.csv').open() as stream:
        reverse_cycles=list(csv.DictReader(stream))
    assert summary['active']==0 and reverse_cycles[0]['direction']=='buy_synthetic',reverse_cycles
    assert reverse_cycles[0]['units']=='3' and capital['maximum_margin_cents']>0
    print('PASS reversed three-unit batch: short future, long call, short put; source quotes, put margin and flat close verified')
    policy(config,dict(initial_cents=10000000,borrowed_cents=10000000))
    summary,capital=run(root,temp/'blocked',config)
    assert summary['orders']==0 and summary['cycles']==0
    print('PASS insufficient capital blocks all three opening orders')
    policy(config,dict(initial_cents=400000000,borrowed_cents=0,max_batch_units=3))
    summary,capital=run(root,temp/'own',config)
    assert capital['interest_cents']==0
    # 保留多手部分成交，复核实际平仓量没有超过已开仓量。
    deepen(folder,partial=True)
    summary,capital=run(root,temp/'partial',config,legacy=True)
    assert summary['fill_events']>=6,summary
    print('PASS own-capital zero interest and partial multi-lot fills without over-closing')
    riskroot=temp/'riskdata'
    riskfolder=fixture(riskroot,20260511,times+['09:30:02.600000','09:30:03.100000','09:30:03.600000'],closing=False)
    deepen(riskfolder,shock=True)
    policy(config,dict(initial_cents=77000000,borrowed_cents=77000000,open_utilization=.85,warning_utilization=.86,stress_move=0,stress_time_value_multiplier=1,stress_margin_multiplier=1,max_batch_units=1))
    summary,capital=run(riskroot,temp/'risk',config)
    assert capital['risk_exit_triggers']==1,capital
    with (temp/'risk/cycles.csv').open() as stream:
        cycles=list(csv.DictReader(stream))
    assert cycles[0]['exit_reason']=='account_risk' and summary['active']==0,(summary,cycles)
    print('PASS adverse-price margin breach -> risk exit requests -> delayed simulated fills -> verified flat; no instant liquidation')
    summary,capital=run(riskroot,temp/'risk_no_schedule',config,exit_mode='spread-only')
    with (temp/'risk_no_schedule/cycles.csv').open() as stream:
        cycles=list(csv.DictReader(stream))
    assert capital['risk_exit_triggers']==1 and summary['active']==0 and cycles[0]['exit_reason']=='account_risk'
    print('PASS disabling scheduled exit preserves capital-risk liquidation and independent cash/margin checks')
    weekend=temp/'weekenddata'
    for day in [20260515,20260518]:
        deepen(fixture(weekend,day,times[:3],closing=False))
    policy(config,dict(initial_cents=100000000,borrowed_cents=100000000,max_batch_units=1))
    summary,capital=run(weekend,temp/'weekend',config,'20260515','20260518')
    elapsed=capital['end_calendar_seconds']-capital['start_calendar_seconds']
    assert elapsed>3*86400 and math.isclose(capital['interest_cents'],100000000*.013231*elapsed/365/86400,abs_tol=.001)
    print('PASS Friday-to-Monday calendar financing includes weekend')
    policy(config,dict(entry_mode='staged'))
    result=subprocess.run([binary,str(root),'20260511','20260511',str(temp/'unsupported'),'10','0','0','probability-bridge','1','20261201','.5','1000',str(config)],capture_output=True,text=True,timeout=10)
    assert result.returncode!=0 and 'entry_mode=batch' in result.stderr
    print('PASS unimplemented staged entry fails explicitly, no silent fallback')
