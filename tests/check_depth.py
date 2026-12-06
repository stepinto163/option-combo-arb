"""深度配置贯通CSV、策略、订单限价、10ms逐档成交与独立核验。"""
import csv
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from backtest_week import verify_results, records
from strategy_config import load_strategy, save_strategy
from backtest_fixtures import fixture

REPO = Path(__file__).resolve().parents[1]


def run(binary, root, output, config, model='probability-bridge'):
    return subprocess.run([binary, str(root), '20260511', '20260511', str(output), '10', '0', '0',
                           model, '1', '20261201', '.5', '1000', '-', 'spread-only', str(config)],
                          capture_output=True, text=True, timeout=30)


with tempfile.TemporaryDirectory() as temporary:
    base = Path(temporary)
    root = base / 'data'
    folder = fixture(root, 20260511, ['09:30:00.100000', '09:30:00.600000',
                                    '09:30:01.100000', '09:30:01.600000', '09:30:02.100000'], closing=True)
    # 目标期权每档一手，需要第二档才足够；原一档估值/执行混用会漏单。
    for side in ('C', 'P'):
        path = folder / f'MO2606-{side}-8700.csv'
        rows = records(path)
        for row in rows:
            row['bid_volume_1'] = row['ask_volume_1'] = '1'
            row['bid_volume_2'] = row['ask_volume_2'] = '1'
        with path.open('w', encoding='utf8', newline='') as handle:
            writer = csv.DictWriter(handle, fieldnames=rows[0].keys())
            writer.writeheader()
            writer.writerows(rows)
    symbols = ['IM2606'] + [f'MO2606-{side}-{strike}' for strike in range(7600, 9501, 100) for side in 'CP']
    inputs = [dict(day='20260511', instrument=str(symbols.index(path.stem) + 1), symbol=path.stem, path=str(path))
              for path in sorted(folder.glob('*.csv'))]
    for depth in (1, 2, 5):
        config = base / f'depth-{depth}.cfg'
        policy = load_strategy(REPO / 'configs/strategy.cfg', depth)
        save_strategy(config, policy)
        output = base / f'depth-{depth}'
        result = run(sys.argv[1], root, output, config)
        assert result.returncode == 0, result.stderr
        summary = json.loads((output / 'engine-summary.json').read_text())
        assert summary['quote_depth'] == depth
        metadata = dict(inputs=inputs, model='probability-bridge', quote_depth=depth, latency_ms=10,
                        loss_weight=1, shared_fraction=.5, seed=20261201, max_bridge_gap_ms=1000)
        verify_results(output, inputs, 10, metadata)
        if depth == 1:
            assert summary['orders'] == 0 and summary['cycles'] == 0
            continue
        orders = records(output / 'orders.csv')
        fills = records(output / 'fills.csv')
        assert len(orders) == 6 and len(fills) == 10 and summary['active'] == 0
        assert all(row['time'] == '09:30:00.110' for row in fills[:5])
        assert all(row['time'] == '09:30:01.110' for row in fills[5:])
        # 买入期权限价为卖二；成交分别落在卖一/卖二，不能全部按均价或限价记账。
        put_order = next(row for row in orders if row['side'] == 'buy' and row['instrument'] != '1')
        put_fills = [row for row in fills if row['reference'] == put_order['reference']]
        assert put_order['limit_points'] == '300.2'
        assert [row['price_points'] for row in put_fills] == ['300', '300.2']
        # 篡改档位证据必须被独立源CSV复核拒绝。
        evidence = output / 'probabilities.csv'
        original = evidence.read_bytes()
        rows = records(evidence)
        next(row for row in rows if row['level'] == '2')['level'] = '1'
        with evidence.open('w', newline='') as handle:
            writer = csv.DictWriter(handle, fieldnames=rows[0].keys())
            writer.writeheader()
            writer.writerows(rows)
        try:
            verify_results(output, inputs, 10, metadata)
        except ValueError:
            pass
        else:
            raise AssertionError('篡改档位未被拒绝')
        evidence.write_bytes(original)
        legacy = base / f'legacy-{depth}'
        result = run(sys.argv[1], root, legacy, config, 'next-quote')
        assert result.returncode == 0, result.stderr
        verify_results(legacy, inputs, 10, dict(model='next-quote', quote_depth=depth))
    # 改阈值应直接生效，不需要重新编译；拼错键、缺键、越界必须停止启动。
    policy['open_threshold_points'] = 100
    config = base / 'high-threshold.cfg'
    save_strategy(config, policy)
    output = base / 'high-threshold'
    assert run(sys.argv[1], root, output, config).returncode == 0
    assert not records(output / 'orders.csv')
    valid = config.read_text()
    for number, invalid in enumerate((valid.replace('quote_depth=5', 'quote_depth=6'),
                                      valid + 'unknown=1\n', valid + 'quote_depth=1\n',
                                      valid.replace('repair_threshold_points=3.0\n', ''))):
        config.write_text(invalid)
        result = run(sys.argv[1], root, base / f'invalid-{number}', config)
        assert result.returncode != 0
    # 验证用户实际使用的Python入口：命令行深度覆盖归档配置，并自动生成HTML。
    (root / 'pull_summary.json').write_text(json.dumps({'rows_per_day': {'20260511': 205}}))
    manual_output = base / 'manual-entry'
    command = [sys.executable, str(REPO / 'tools/backtest_week.py'), '--data-root', str(root),
               '--start', '2026-05-11', '--end', '2026-05-11', '--binary', sys.argv[1],
               '--strategy-config', str(REPO / 'configs/strategy.cfg'), '--quote-depth', '1',
               '--future-fee', '0', '--option-fee', '0', '--exit-mode', 'spread-only',
               '--output', str(manual_output)]
    result = subprocess.run(command, cwd=REPO, capture_output=True, text=True, timeout=30)
    assert result.returncode == 0, result.stderr
    metadata = json.loads((manual_output / 'run-metadata.json').read_text())
    assert metadata['quote_depth'] == 1 and metadata['state'] == 'completed_and_independently_checked'
    assert 'quote_depth=1' in (manual_output / 'strategy-config.cfg').read_text()
    assert (manual_output / 'report.html').exists() and not records(manual_output / 'orders.csv')
    regenerate = [sys.executable, str(REPO / 'tools/regenerate_report.py'), str(manual_output)]
    assert subprocess.run(regenerate, cwd=REPO, capture_output=True, timeout=30).returncode == 0
    with (manual_output / 'strategy-config.cfg').open('a') as handle:
        handle.write('# changed after run\n')
    assert subprocess.run(regenerate, cwd=REPO, capture_output=True, timeout=30).returncode != 0
    print('PASS depth 1/2/5, same-arrival multi-level fills, limits, independent audit, config validation')
