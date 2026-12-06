"""从CSV文件贯通适配器、核心、模拟柜台与结果文件；不替代真实数据周回测。"""
import csv
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from backtest_week import verify_results, records
from report_events import event_sections, decision_calculation

from backtest_fixtures import fixture


def run(binary, root, through, output, probability=False):
    command = [binary, str(root), '20260511', str(through), str(output), '10' if probability else '50', '1000', '200']
    if probability:
        command += ['probability-bridge', '1', '20261201', '.5', '1000']
    return subprocess.run(command,
                          capture_output=True, text=True, timeout=25)


with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary) / 'data'
    times = ['09:30:00.100000', '09:30:00.600000', '09:30:01.100000', '09:30:01.600000', '09:30:02.100000']
    folder = fixture(root, 20260511, times, closing=True)
    output = Path(temporary) / 'roundtrip'
    result = run(sys.argv[1], root, 20260511, output)
    assert result.returncode == 0, result.stderr
    summary = json.loads((output / 'engine-summary.json').read_text())
    assert summary['cycles'] == 1 and summary['active'] == 0 and not summary['execution_stopped'], summary
    assert summary['realized_gross_cents'] == 116000 and summary['fee_cents'] == 3600, summary
    with (output / 'fills.csv').open() as handle:
        fills = list(csv.DictReader(handle))
    assert len(fills) == 6
    assert [int(row['quantity']) for row in fills] == [1, 2, 2, 1, 2, 2]
    assert fills[0]['time'] == '09:30:00.600' and fills[-1]['time'] == '09:30:01.600'
    assert sum(int(row['realized_cents']) for row in fills) == 116000
    assert summary['rows'] == 205
    print('PASS CSV -> portfolio -> next quote fills -> independent reconciliation -> realized P&L')

    probability_output = Path(temporary) / 'probability'
    result = run(sys.argv[1], root, 20260511, probability_output, probability=True)
    assert result.returncode == 0, result.stderr
    probability_summary = json.loads((probability_output / 'engine-summary.json').read_text())
    assert probability_summary['realized_gross_cents'] == 116000 and probability_summary['active'] == 0, probability_summary
    with (probability_output / 'fills.csv').open() as handle:
        probability_fills = list(csv.DictReader(handle))
    assert probability_fills[0]['time'] == '09:30:00.110' and probability_fills[-1]['time'] == '09:30:01.110'
    symbols = ['IM2606'] + [f'MO2606-{side}-{strike}' for strike in range(7600, 9501, 100) for side in 'CP']
    inputs = [dict(day='20260511', instrument=str(symbols.index(path.stem) + 1), path=str(path))
              for path in sorted(folder.glob('*.csv'))]
    metadata = dict(inputs=inputs, model='probability-bridge', latency_ms=10, loss_weight=1,
                    shared_fraction=.5, seed=20261201, max_bridge_gap_ms=1000)
    checked = verify_results(probability_output, inputs, 10, metadata)
    assert checked['realized_gross_cents'] == 116000 and checked['sampled_attempts'] == 6
    def event_text(directory):
        return '\n'.join(event_sections(records(directory / 'cycles.csv'), records(directory / 'decisions.csv'),
                                        records(directory / 'orders.csv'), records(directory / 'fills.csv'),
                                        {str(index + 1): symbol for index, symbol in enumerate(symbols)}))
    events = event_text(probability_output)
    assert '09:30:00.100 | 开仓条件' in events and '09:30:00.110 | 开仓成交（模拟）' in events
    assert '反向价差达标' in events and events.count('组合归零核对完成') == 1
    assert '1,160.00元' in events and events.count('成交（模拟）') == 6
    # 平仓检查方向取决策记录本身，不能照搬原开仓方向。
    close_check = next(row for row in records(probability_output / 'decisions.csv') if row['kind'] == '1')
    assert 'Future bid − K − Call ask + Put bid' in decision_calculation(close_check, '8700')
    # 从真实文件格式独立复算，并证明概率、随机值和预算被篡改时复核会失败。
    evidence_path = probability_output / 'probabilities.csv'
    evidence_bytes = evidence_path.read_bytes()
    with evidence_path.open() as handle:
        evidence_rows = list(csv.DictReader(handle))
    for field, value in [('unit_probability', '.123'), ('draws', '.123'), ('slot_start', '99')]:
        altered_evidence = [row.copy() for row in evidence_rows]
        altered_evidence[0][field] = value
        with evidence_path.open('w', newline='') as handle:
            writer = csv.DictWriter(handle, fieldnames=evidence_rows[0].keys())
            writer.writeheader()
            writer.writerows(altered_evidence)
        try:
            verify_results(probability_output, inputs, 10, metadata)
        except ValueError:
            pass
        else:
            raise AssertionError(f'未拒绝被篡改的概率证据：{field}')
        evidence_path.write_bytes(evidence_bytes)
    probability_repeat = Path(temporary) / 'probability-repeat'
    result = run(sys.argv[1], root, 20260511, probability_repeat, probability=True)
    assert result.returncode == 0, result.stderr
    for name in ['fills.csv', 'orders.csv', 'probabilities.csv', 'engine-summary.json']:
        assert (probability_output / name).read_bytes() == (probability_repeat / name).read_bytes()
    # 后盘口改变可以改变成交模拟，不能改变此前的信号订单。
    call_path = folder / 'MO2606-C-8700.csv'
    with call_path.open() as handle:
        original = list(csv.reader(handle))
    altered = [row.copy() for row in original]
    for column in range(7, 17):
        altered[2][column] = str(float(altered[2][column]) + 40)
    with call_path.open('w', newline='') as handle:
        csv.writer(handle).writerows(altered)
    changed_output = Path(temporary) / 'changed_future'
    result = run(sys.argv[1], root, 20260511, changed_output, probability=True)
    assert result.returncode == 0, result.stderr
    with (probability_output / 'orders.csv').open() as handle:
        first_orders = list(csv.DictReader(handle))[:3]
    with (changed_output / 'orders.csv').open() as handle:
        changed_orders = list(csv.DictReader(handle))[:3]
    assert first_orders == changed_orders
    with call_path.open('w', newline='') as handle:
        csv.writer(handle).writerows(original)
    print('PASS probability fills at +10ms, independent source verification, tampering rejection, repeatable seed and future-book decision isolation')

    # 保持周末未平头寸，不能为了漂亮的报告在文件结尾强行平仓。
    fixture(root, 20260511, times[:2], closing=False)
    output = Path(temporary) / 'open_end'
    result = run(sys.argv[1], root, 20260511, output)
    assert result.returncode == 0, result.stderr
    summary = json.loads((output / 'engine-summary.json').read_text())
    assert summary['active'] == 1 and summary['realized_gross_cents'] == 0 and not summary['execution_stopped']
    with (output / 'positions.csv').open() as handle:
        assert sorted(int(row['quantity']) for row in csv.DictReader(handle)) == [-2, 1, 2]
    events = event_text(output)
    assert '尚未触发退出；不虚构平仓事件' in events
    assert '组合归零核对完成' not in events and '平今成交（模拟）' not in events
    print('PASS end-of-range position retained without invented liquidation')

    # 第二天保留真实持有天数，14:50强退及平昨使用同一核心。
    fixture(root, 20260512, ['09:30:00.100000', '14:49:59.600000', '14:50:00.100000', '14:50:00.600000'])
    output = Path(temporary) / 'overnight'
    result = run(sys.argv[1], root, 20260512, output)
    assert result.returncode == 0, result.stderr
    summary = json.loads((output / 'engine-summary.json').read_text())
    assert summary['active'] == 0 and not summary['execution_stopped'], summary
    with (output / 'fills.csv').open() as handle:
        fills = list(csv.DictReader(handle))
    assert all(row['offset'] == '2' for row in fills[3:]) and len(fills) == 6
    with (output / 'cycles.csv').open() as handle:
        cycle = next(csv.DictReader(handle))
    assert cycle['exit_reason'] == 'schedule' and cycle['close_day'] == '20260512', cycle
    events = event_text(output)
    assert '第二个交易日14:50定时强退' in events and '不表示反向价差达标' in events
    assert events.count('平昨成交（模拟）') == 3
    print('PASS overnight rollover and second-day scheduled CloseYesterday')

    fixture(root, 20260511, times, closing=True)
    fixture(root, 20260512, times, closing=True, future_price=8500, target=8300)
    output = Path(temporary) / 'new_atm'
    result = run(sys.argv[1], root, 20260512, output)
    assert result.returncode == 0, result.stderr
    with (output / 'cycles.csv').open() as handle:
        cycles = list(csv.DictReader(handle))
    assert len(cycles) == 2 and cycles[1]['strike'] == '8300' and cycles[1]['flat_verified'] == '1', cycles
    print('PASS flat-day rollover refreshes all five ATM candidates')

    # 连续六个交易日跨周运行：周五未平头寸必须保留到下周一，不能按周重置。
    multi_root = Path(temporary) / 'multi_week'
    trading_days = [20260511, 20260512, 20260513, 20260514, 20260515, 20260518]
    counts = {}
    for day in trading_days:
        day_times = times if day != 20260518 else ['09:30:00.100000', '14:49:59.600000', '14:50:00.100000', '14:50:00.600000']
        fixture(multi_root, day, day_times, closing=day < 20260515)
        counts[str(day)] = len(day_times) * 41
    manifest_path = multi_root / 'pull_summary.json'
    manifest_path.write_text(json.dumps({'rows_per_day': counts}), encoding='utf8')
    multi_output = Path(temporary) / 'multi_result'
    project = Path(__file__).resolve().parents[1]
    command = [sys.executable, str(project / 'tools/backtest_week.py'), '--data-root', str(multi_root),
               '--start', '2026-05-11', '--end', '2026-05-18', '--binary', str(Path(sys.argv[1]).resolve()),
               '--output', str(multi_output)]
    result = subprocess.run(command, cwd=project, capture_output=True, text=True, timeout=25)
    assert result.returncode == 0, result.stderr
    multi_summary = json.loads((multi_output / 'summary.json').read_text())
    assert len(multi_summary['daily']) == 6 and not multi_summary['execution_stopped']
    assert any(cycle['open_day'] == '20260515' and cycle['close_day'] == '20260518'
               and cycle['flat_verified'] == '1' for cycle in multi_summary['cycles_detail'])
    counts['20260517'] = 1
    manifest_path.write_text(json.dumps({'rows_per_day': counts}), encoding='utf8')
    result = subprocess.run(command, cwd=project, capture_output=True, text=True, timeout=25)
    assert result.returncode != 0 and '清单内全部交易日' in result.stderr
    print('PASS continuous date-range CLI, six trading days, weekend position retained and missing manifest day rejected')

    # 关闭定时退出后经过第二日14:55仍保留完整持仓，第三日仍能按价差平仓。
    holding_root = Path(temporary) / 'long_holding'
    holding_counts = {}
    for day, day_times, closing in [
        (20260511, times[:2], False),
        (20260512, ['09:30:00.100000', '14:50:00.100000', '14:56:00.100000'], False),
        (20260513, times, True),
    ]:
        fixture(holding_root, day, day_times, closing=closing)
        holding_counts[str(day)] = len(day_times) * 41
    (holding_root / 'pull_summary.json').write_text(json.dumps({'rows_per_day': holding_counts}), encoding='utf8')
    holding_output = Path(temporary) / 'holding_result'
    result = subprocess.run([sys.executable, str(project / 'tools/backtest_week.py'), '--data-root', str(holding_root),
                             '--start', '2026-05-11', '--end', '2026-05-13', '--exit-mode', 'spread-only',
                             '--binary', str(Path(sys.argv[1]).resolve()), '--output', str(holding_output)],
                            cwd=project, capture_output=True, text=True, timeout=25)
    assert result.returncode == 0, result.stderr
    holding_summary = json.loads((holding_output / 'summary.json').read_text())
    assert not holding_summary['execution_stopped'] and holding_summary['active'] == 0
    assert holding_summary['daily'][1]['active'] == '1'
    assert len(holding_summary['cycles_detail']) == 1
    held_cycle = holding_summary['cycles_detail'][0]
    assert held_cycle['open_day'] == '20260511' and held_cycle['close_day'] == '20260513' and held_cycle['exit_reason'] == 'spread'
    assert all(row['offset'] == '2' for row in records(holding_output / 'fills.csv')[3:])
    print('PASS spread-only: retain position after day-two deadline, reconcile third day and close on spread with CloseYesterday')

    # 输入错误必须显式失败，不能无声排序、去重或替换为人工行情。
    path = folder / 'IM2606.csv'
    lines = path.read_text().splitlines()
    path.write_text('\n'.join(lines + [lines[-1]]) + '\n')
    result = run(sys.argv[1], root, 20260511, Path(temporary) / 'bad_input')
    assert result.returncode != 0
    print('PASS duplicate source timestamp rejected')
