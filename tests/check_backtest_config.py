"""实际配置文件→Python入口→既有二进制→成交概率及报告的贯通检查。"""
import csv
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile

from backtest_fixtures import fixture
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from backtest_config import load_backtest
from backtest_week import records

REPO = Path(__file__).resolve().parents[1]


def run(binary, root, output, config, overrides=()):
    """不编译，直接复用传入二进制；不预先向产物补参数或字段。"""
    command = [sys.executable, str(REPO / 'tools/backtest_week.py'), '--data-root', str(root),
               '--start', '2026-05-11', '--end', '2026-05-11', '--binary', binary,
               '--backtest-config', str(config), '--future-fee', '0', '--option-fee', '0',
               '--output', str(output), *overrides]
    return subprocess.run(command, cwd=REPO, capture_output=True, text=True, timeout=40)


with tempfile.TemporaryDirectory() as directory:
    base = Path(directory)
    config = base / 'backtest.cfg'
    valid = 'latency_ms=20\nloss_weight=2\n'
    config.write_text(valid)
    root = base / 'data'
    folder = fixture(root, 20260511, ['09:30:00.100000', '09:30:00.600000',
                                    '09:30:01.100000', '09:30:01.600000', '09:30:02.100000'], closing=True)
    # 构造下一张卖价上移，确保测试能区分不同权重，不能只用概率恒为1的盘口。
    put_path = folder / 'MO2606-P-8700.csv'
    quotes = records(put_path)
    for level in range(1, 6):
        key = f'ask_price_{level}'
        quotes[1][key] = f'{float(quotes[1][key]) + .2:.1f}'
    with put_path.open('w', newline='') as stream:
        writer = csv.DictWriter(stream, fieldnames=quotes[0].keys())
        writer.writeheader()
        writer.writerows(quotes)
    (root / 'pull_summary.json').write_text(json.dumps({'rows_per_day': {'20260511': 205}}))
    for name, overrides, latency, weight in [('file', (), 20, 2),
            ('override', ('--latency-ms', '30', '--loss-weight', '0'), 30, 0),
            ('partial_override', ('--latency-ms', '40'), 40, 2)]:
        output = base / name
        result = run(sys.argv[1], root, output, config, overrides)
        assert result.returncode == 0, result.stderr
        metadata = json.loads((output / 'run-metadata.json').read_text())
        engine = json.loads((output / 'engine-summary.json').read_text())
        assert metadata['state'] == 'completed_and_independently_checked'
        assert metadata['backtest_policy'] == dict(latency_ms=latency, loss_weight=weight)
        assert engine['latency_ms'] == latency and engine['loss_weight'] == weight
        assert load_backtest(output / 'backtest-config.cfg') == metadata['backtest_policy']
        fills = records(output / 'fills.csv')
        assert fills and fills[0]['time'] == f'09:30:00.{100 + latency:03d}'
        # 独立代入非平稳盘口的实际证据，确认权重已进入概率公式，不只显示在报告。
        evidence = [row for row in records(output / 'probabilities.csv') if row['status'] == 'sampled']
        assert any(float(row['retention']) < 1 for row in evidence)
        for row in evidence:
            elapsed, retention, adverse = (float(row[key]) for key in ('elapsed_fraction', 'retention', 'adverse'))
            probability = retention + (1-retention)*(1-elapsed)*math.exp(-weight*elapsed*(adverse+1-retention))
            assert math.isclose(float(row['unit_probability']), probability, abs_tol=1e-12)
        text = (output / 'report.html').read_text(encoding='utf8')
        assert f'{latency}ms / {float(weight)} /' in text and 'backtest-config.cfg' in text
        regenerate = [sys.executable, str(REPO / 'tools/regenerate_report.py'), str(output)]
        assert subprocess.run(regenerate, cwd=REPO, capture_output=True, timeout=40).returncode == 0
        (output / 'backtest-config.cfg').write_text(valid + '# tampered\n')
        assert subprocess.run(regenerate, cwd=REPO, capture_output=True, timeout=40).returncode != 0
    invalids = ['latency_ms=0\nloss_weight=1', 'latency_ms=5001\nloss_weight=1',
                'latency_ms=1.5\nloss_weight=1', 'latency_ms=10\nloss_weight=nan',
                'latency_ms=10\nloss_weight=inf', 'latency_ms=10\nloss_weight=-1',
                'latency_ms=10\nloss_weight=101', 'latency_ms=10', valid+'latency_ms=1',
                valid+'unknown=1', valid+'broken']
    for index, invalid in enumerate(invalids):
        config.write_text(invalid)
        output = base / f'invalid-{index}'
        result = run(sys.argv[1], root, output, config, ('--latency-ms', '10', '--loss-weight', '1'))
        assert result.returncode != 0 and not output.exists()
    config.unlink()
    assert run(sys.argv[1], root, base/'missing', config).returncode != 0
    print('PASS config -> engine latency/probability -> archived effective values -> report; overrides and invalid inputs')
