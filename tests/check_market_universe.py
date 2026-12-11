"""不同月份/行权价贯通CSV、订单、持仓保证金及独立复核；空期权不得补行情。"""
import csv
import json
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / 'tools'))
from backtest_week import records, verify_results
from capital_report import load_policy, verify_capital
from market_universe import load_universe, save_universe, symbols_for, instrument_for_symbol
from backtest_fixtures import fixture

with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    folder = fixture(root, 20250401, ['09:30:00.100000','09:30:00.600000','09:30:01.100000',
                                    '09:30:01.600000','09:30:02.100000'], closing=True)
    contracts = []
    for old in list(folder.glob('*.csv')):
        future = old.stem == 'IM2606'
        strike = None if future else int(old.stem.rsplit('-',1)[1])-2600
        side = '' if future else old.stem.split('-')[1]
        symbol = 'IM2506' if future else f'MO2506-{side}-{strike}'
        data = records(old)
        for row in data:
            row['symbol'] = symbol
            if future:
                for key in ['price'] + [f'{s}_price_{n}' for s in ('bid','ask') for n in range(1,6)]:
                    row[key] = f'{float(row[key])-2600:.1f}'
        with (folder/f'{symbol}.csv').open('w',encoding='utf8',newline='') as stream:
            writer = csv.DictWriter(stream,fieldnames=data[0])
            writer.writeheader()
            if symbol != 'MO2506-C-5000':
                writer.writerows(data)
        old.unlink()
        contracts.append(dict(symbol=symbol,type='future' if future else 'option',strike=strike or '',cp=side))
    with (root/'contracts.csv').open('w',encoding='utf8',newline='') as stream:
        writer=csv.DictWriter(stream,fieldnames=['symbol','type','strike','cp'])
        writer.writeheader()
        writer.writerows(contracts)
    universe=load_universe(root,'2025-06-20')
    config=root/'universe.cfg'
    save_universe(config,universe)
    output=root/'output'
    capital=REPO/'configs/capital-borrowed-1.5m.cfg'
    command=[sys.argv[1],str(root),'20250401','20250401',str(output),'.5','0','0',
             'probability-bridge','1','20261201','.5','1000',str(capital),'spread-only',
             str(REPO/'configs/strategy.cfg'),'100',str(config)]
    run=subprocess.run(command,capture_output=True,text=True,timeout=30)
    assert run.returncode==0,run.stderr
    symbols=symbols_for(universe)
    inputs=[dict(day='20250401',instrument=str(symbols.index(p.stem)+1),symbol=p.stem,path=str(p))
            for p in sorted(folder.glob('*.csv'))]
    metadata=dict(inputs=inputs,model='probability-bridge',latency_ms=.5,loss_weight=1,seed=20261201,
                  shared_fraction=.5,max_bridge_gap_ms=1000,quote_depth=5,
                  capital_policy=load_policy(capital),market_universe=universe)
    assert verify_results(output,inputs,.5,metadata)['fill_events']>=6
    verify_capital(output,metadata)
    assert all(row['strike']=='6100' for row in records(output/'cycles.csv'))
    assert next(row for row in records(output/'inputs.csv') if row['symbol']=='MO2506-C-5000')['rows']=='0'
    # 真实涨跌停形状：建仓后买盘为空，或双侧为空；资金不能归零，撮合不可造价。
    future_path = folder/'IM2506.csv'
    original_future = records(future_path)
    for missing in ('bid', 'both'):
        data = [row.copy() for row in original_future]
        for row in data[2:]:
            for side in (('bid', 'ask') if missing == 'both' else ('bid',)):
                for level in range(1, 6):
                    row[f'{side}_price_{level}'] = ''
                    row[f'{side}_volume_{level}'] = '0'
        with future_path.open('w', encoding='utf8', newline='') as stream:
            writer = csv.DictWriter(stream, fieldnames=data[0])
            writer.writeheader()
            writer.writerows(data)
        empty_output = root/f'empty-{missing}'
        command[4] = str(empty_output)
        run = subprocess.run(command, capture_output=True, text=True, timeout=30)
        assert run.returncode == 0, run.stderr
        verify_results(empty_output, inputs, .5, metadata)
        capital_summary, _ = verify_capital(empty_output, metadata)
        assert capital_summary['ending_stale'] and records(empty_output/'positions.csv')
        marks = [row for row in records(empty_output/'capital-positions.csv') if row['instrument']=='1']
        assert all(float(row['mark_points']) > 6000 for row in marks)
        assert all(float(row['underlying_points']) > 6000 for row in marks)
    try:
        load_universe(root,'2025-09-19')
    except ValueError:
        pass
    else:
        raise AssertionError('错误到期月份未被拒绝')
    # 深虚值录制价位存在200点间隔时，真实ID保留空洞；ATM6100及资金K不得错位。
    with future_path.open('w',encoding='utf8',newline='') as stream:
        writer=csv.DictWriter(stream,fieldnames=original_future[0])
        writer.writeheader()
        writer.writerows(original_future)
    removed = {'MO2506-C-5100','MO2506-P-5100'}
    for symbol in removed:
        (folder/f'{symbol}.csv').unlink()
    with (root/'contracts.csv').open('w',encoding='utf8',newline='') as stream:
        writer=csv.DictWriter(stream,fieldnames=['symbol','type','strike','cp'])
        writer.writeheader()
        writer.writerows(row for row in contracts if row['symbol'] not in removed)
    sparse = load_universe(root,'2025-06-20')
    save_universe(config,sparse)
    sparse_output=root/'sparse'
    command[4]=str(sparse_output)
    run=subprocess.run(command,capture_output=True,text=True,timeout=30)
    assert run.returncode==0,run.stderr
    sparse_inputs=[dict(day='20250401',instrument=str(instrument_for_symbol(p.stem,sparse)),symbol=p.stem,path=str(p))
                   for p in sorted(folder.glob('*.csv'))]
    sparse_metadata=dict(metadata,inputs=sparse_inputs,market_universe=sparse)
    assert verify_results(sparse_output,sparse_inputs,.5,sparse_metadata)['fill_events']>=6
    verify_capital(sparse_output,sparse_metadata)
    assert all(row['strike']=='6100' for row in records(sparse_output/'cycles.csv'))
    assert len(records(sparse_output/'inputs.csv'))==39
    # 如果缺口进入实际ATM窗口，必须失败，不能跳过该日或伪造一个候选。
    removed.update({'MO2506-C-6100','MO2506-P-6100'})
    for symbol in ('MO2506-C-6100','MO2506-P-6100'):
        (folder/f'{symbol}.csv').unlink()
    with (root/'contracts.csv').open('w',encoding='utf8',newline='') as stream:
        writer=csv.DictWriter(stream,fieldnames=['symbol','type','strike','cp'])
        writer.writeheader()
        writer.writerows(row for row in contracts if row['symbol'] not in removed)
    save_universe(config,load_universe(root,'2025-06-20'))
    command[4]=str(root/'missing-atm')
    run=subprocess.run(command,capture_output=True,text=True,timeout=30)
    assert run.returncode!=0 and 'ATM五档窗口缺少真实录制合约' in run.stderr
    command[-1]=str(root/'missing.cfg')
    assert subprocess.run(command,capture_output=True,timeout=30).returncode != 0
    print('PASS IM2506 identity, strike 6100, empty/sparse options, source fills/capital audit and expiry rejection')
