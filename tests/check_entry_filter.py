"""真实CSV格式贯通入场筛选：阻止开仓、保持退出、默认兼容及未来规则拒绝。"""
import json
import csv
from pathlib import Path
import subprocess
import sys
import tempfile
from backtest_fixtures import fixture

REPO = Path(__file__).resolve().parents[1]
HEADER = 'day,strike,direction,history_through,min_open_points,allowed\n'


def run(binary, data, output, universe, rule=None):
    command = [binary, str(data), '20260511', '20260512', str(output), '10', '0', '0',
               'probability-bridge', '1', '20261201', '.5', '1000',
               str(REPO / 'configs/capital-borrowed-1.5m.cfg'), 'spread-only',
               str(REPO / 'configs/strategy.cfg'), '100', str(universe)]
    if rule:
        command.append(str(rule))
    return subprocess.run(command, capture_output=True, text=True, timeout=30)


with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    data = root / 'data'
    times = ['09:30:00.100000', '09:30:00.600000', '09:30:01.100000', '09:30:01.600000', '09:30:02.100000']
    fixture(data, 20260511, times)
    fixture(data, 20260512, times, closing=True)
    universe = root / 'universe.cfg'
    universe.write_text('future_symbol=IM2606\noption_month=MO2606\nfirst_strike=7600\nlast_strike=9500\nexpiry=20260619\n')
    plain = root / 'plain'
    result = run(sys.argv[1], data, plain, universe)
    assert result.returncode == 0, result.stderr
    rule = root / 'filter.csv'
    # 第二天没有规则，已有仓位仍应正常平仓；不能用入场过滤器卡住风险处理。
    rule.write_text(HEADER + '20260511,8700,0,20260508,5,1\n')
    allowed = root / 'allowed'
    result = run(sys.argv[1], data, allowed, universe, rule)
    assert result.returncode == 0, result.stderr
    for filename in ('orders.csv', 'fills.csv', 'cycles.csv', 'capital.csv', 'positions.csv'):
        assert (plain / filename).read_bytes() == (allowed / filename).read_bytes(), filename
    summary = json.loads((allowed / 'engine-summary.json').read_text())
    assert summary['cycles'] == 1 and summary['active'] == 0, summary
    for name, content in [('warmup', '20260512,8700,0,20260511,5,1\n'),
                          ('threshold', '20260511,8700,0,20260508,100,1\n')]:
        rule.write_text(HEADER + content)
        output = root / name
        result = run(sys.argv[1], data, output, universe, rule)
        assert result.returncode == 0, result.stderr
        cycles = (output / 'cycles.csv').read_text()
        if name == 'warmup':
            assert '20260511' not in cycles and '20260512' in cycles
        else:
            assert json.loads((output / 'engine-summary.json').read_text())['orders'] == 0
    rule.write_text(HEADER + '20260511,8700,0,20260511,5,1\n')
    assert run(sys.argv[1], data, root / 'future', universe, rule).returncode != 0
    # 反向盘口用同一CSV链路验证，避免筛选表方向编码只在正向样本上碰巧正确。
    reverse_data = root / 'reverse-data'
    for day in (20260511, 20260512):
        folder = fixture(reverse_data, day, times, closing=day == 20260512)
        paths = [folder / f'MO2606-{kind}-8700.csv' for kind in 'CP']
        books = []
        for path in paths:
            with path.open(newline='') as stream:
                reader = csv.DictReader(stream)
                fields = reader.fieldnames
                books.append(list(reader))
        for call, put in zip(*books):
            for key in fields:
                if key.startswith(('bid_price_', 'ask_price_')):
                    call[key], put[key] = put[key], call[key]
        for path, rows in zip(paths, books):
            with path.open('w', newline='') as stream:
                writer = csv.DictWriter(stream, fields)
                writer.writeheader()
                writer.writerows(rows)
    rule.write_text(HEADER + '20260511,8700,1,20260508,5,1\n')
    reverse = root / 'reverse'
    result = run(sys.argv[1], reverse_data, reverse, universe, rule)
    assert result.returncode == 0, result.stderr
    with (reverse / 'cycles.csv').open(newline='') as stream:
        cycles = list(csv.DictReader(stream))
    assert len(cycles) == 1 and cycles[0]['direction'] == 'buy_synthetic' and cycles[0]['flat_verified'] == '1'
    print('PASS entry veto / daily warmup / holding exit unaffected / identical permissive path / future evidence rejected / reverse direction')
