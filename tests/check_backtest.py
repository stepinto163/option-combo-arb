"""从CSV文件贯通适配器、核心、模拟柜台与结果文件；不替代真实数据周回测。"""
import csv
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HEADER = ['trade_date', 'symbol', 'exch_time', 'price', 'volume', 'turnover', 'position']
HEADER += [f'{side}_{field}_{level}' for field in ('price', 'volume')
           for side in ('bid', 'ask') for level in range(1, 6)]


def fixture(root, day, times, closing=False, future_price=8700, target=8700):
    folder = root / 'week' / str(day)
    folder.mkdir(parents=True, exist_ok=True)
    symbols = ['IM2606'] + [f'MO2606-{side}-{strike}' for strike in range(7600, 9501, 100) for side in 'CP']
    for symbol in symbols:
        with (folder / f'{symbol}.csv').open('w', encoding='utf8', newline='') as handle:
            writer = csv.writer(handle)
            writer.writerow(HEADER)
            for index, time in enumerate(times):
                future = symbol == 'IM2606'
                call = '-C-' in symbol
                selected = symbol in (f'MO2606-C-{target}', f'MO2606-P-{target}')
                strike = 8700 if future else int(symbol.rsplit('-', 1)[1])
                bid = future_price * 10 if future else 12000 + ((future_price - strike) * 10 if call else 0)
                if selected:
                    bid = (3062 if call else 2998) if not closing or index < 2 else 3000
                    if call:
                        bid += (future_price - target) * 10
                ask = bid + 2
                day_text = str(day)
                timestamp = f'{day_text[:4]}-{day_text[4:6]}-{day_text[6:]} {time}'
                row = [day, symbol, timestamp, str(future_price) if future else str(bid / 10), index + 1, (index + 1) * 10000, 100]
                row += [f'{(bid - 2 * level) / 10:.1f}' for level in range(5)]
                row += [f'{(ask + 2 * level) / 10:.1f}' for level in range(5)]
                row += [2] * 10
                writer.writerow(row)
    return folder


def run(binary, root, through, output):
    return subprocess.run([binary, str(root), '20260511', str(through), str(output), '50', '1000', '200'],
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

    # 保持周末未平头寸，不能为了漂亮的报告在文件结尾强行平仓。
    fixture(root, 20260511, times[:2], closing=False)
    output = Path(temporary) / 'open_end'
    result = run(sys.argv[1], root, 20260511, output)
    assert result.returncode == 0, result.stderr
    summary = json.loads((output / 'engine-summary.json').read_text())
    assert summary['active'] == 1 and summary['realized_gross_cents'] == 0 and not summary['execution_stopped']
    with (output / 'positions.csv').open() as handle:
        assert sorted(int(row['quantity']) for row in csv.DictReader(handle)) == [-2, 1, 2]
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

    # 输入错误必须显式失败，不能无声排序、去重或替换为人工行情。
    path = folder / 'IM2606.csv'
    lines = path.read_text().splitlines()
    path.write_text('\n'.join(lines + [lines[-1]]) + '\n')
    result = run(sys.argv[1], root, 20260511, Path(temporary) / 'bad_input')
    assert result.returncode != 0
    print('PASS duplicate source timestamp rejected')
