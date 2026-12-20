"""CSV→实际引擎：分钟生效、低于固定门槛、锁定退出、缺份数及未来规则拒绝。"""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from backtest_fixtures import fixture

ROOT = Path(__file__).resolve().parents[1]
HEADER = 'day,second,strike,units,direction,history_day,history_second,min_open_points,exit_points,allowed\n'


def rows(path):
    with path.open(newline='') as stream:
        return list(csv.DictReader(stream))


def run(binary, root, name, contents):
    rule = root / (name + '.csv')
    rule.write_text(HEADER + contents)
    command = [binary, str(root/'data'), '20260511', '20260512', str(root/name), '10', '0', '0',
        'probability-bridge', '1', '20261201', '.5', '1000',
        str(root/'capital.cfg'), 'spread-only', str(root/'strategy.cfg'),
        '100', str(root/'universe.cfg'), str(rule)]
    return subprocess.run(command, capture_output=True, text=True, timeout=30)


with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    fixture(root/'data', 20260511, ['09:30:00.100000', '09:30:00.600000', '09:31:00.100000', '09:31:00.600000', '09:31:01.100000'])
    fixture(root/'data', 20260512, ['09:30:00.100000', '09:30:00.600000', '09:30:01.100000', '09:30:01.600000', '09:30:02.100000'], closing=True)
    (root/'universe.cfg').write_text('future_symbol=IM2606\noption_month=MO2606\nfirst_strike=7600\nlast_strike=9500\nexpiry=20260619\n')
    (root/'capital.cfg').write_text((ROOT/'configs/capital-borrowed-1.5m.cfg').read_text())
    strategy = (ROOT/'configs/strategy.cfg').read_text()
    strategy = '\n'.join('open_threshold_points=100' if line.startswith('open_threshold_points=') else line for line in strategy.splitlines())
    (root/'strategy.cfg').write_text(strategy+'\n')
    # 第二日规则改为-100且禁止新开；旧仓仍必须等自己的-1，不可随新目标提前平仓。
    content = '20260511,34260,8700,1,0,20260511,34259,4,-1,1\n20260512,34200,8700,1,0,20260511,53999,100,-100,0\n'
    result = run(sys.argv[1], root, 'locked', content)
    assert result.returncode == 0, result.stderr
    cycles = rows(root/'locked/cycles.csv')
    assert len(cycles) == 1 and cycles[0]['open_time'] >= '09:31:00', cycles
    assert cycles[0]['close_day'] == '20260512' and cycles[0]['close_time'] >= '09:30:01.100', cycles
    assert cycles[0]['flat_verified'] == '1', cycles
    decisions = rows(root/'locked/decisions.csv')
    assert [float(row['threshold_points']) for row in decisions if row['kind']=='1'] == [-1]
    assert [float(row['threshold_points']) for row in decisions if row['kind']=='5'] == [-1]
    invalid = content.replace('20260511,34259', '20260511,34260')
    assert run(sys.argv[1], root, 'future', invalid).returncode != 0
    result = run(sys.argv[1], root, 'missing_units', content.replace(',8700,1,', ',8700,5,'))
    assert result.returncode == 0, result.stderr
    assert json.loads((root/'missing_units/engine-summary.json').read_text())['orders'] == 0
    # 资金充足且五档可交易时，不能让旧固定100点门槛把动态批量份数压成1。
    capital = (root/'capital.cfg').read_text().replace('initial_cents=150000000', 'initial_cents=1000000000')
    # 此用例明确验证五份；不能继承实际账户后来收紧到一份的限制。
    capital = capital.replace('max_batch_units=1', 'max_batch_units=5')
    (root/'capital.cfg').write_text(capital)
    (root/'strategy.cfg').write_text(strategy.replace('quote_depth=1', 'quote_depth=5')+'\n')
    result = run(sys.argv[1], root, 'batch', content.replace(',8700,1,', ',8700,5,'))
    assert result.returncode == 0, result.stderr
    batch = rows(root/'batch/cycles.csv')
    assert len(batch) == 1 and batch[0]['units'] == '5', batch
    # 反向开仓价差为负但历史对边足够高，仍应允许交易；不能隐含加零下限。
    (root/'capital.cfg').write_text((ROOT/'configs/capital-borrowed-1.5m.cfg').read_text())
    signed = '20260511,34260,8700,1,1,20260511,34259,-7,20,1\n'
    result = run(sys.argv[1], root, 'signed', signed)
    assert result.returncode == 0, result.stderr
    signed_cycles = rows(root/'signed/cycles.csv')
    assert len(signed_cycles) == 1 and signed_cycles[0]['direction'] == 'buy_synthetic', signed_cycles
    assert float(signed_cycles[0]['entry_line']) < 0, signed_cycles
    print('PASS dynamic minute boundary / replaces fixed floor / locked exit across days / missing units / future rejection')
