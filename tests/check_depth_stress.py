"""验证容量压力从真实CSV格式贯通核心、概率成交及独立源盘口复核。"""
import csv
import json
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / 'tools'))
from backtest_week import verify_results, records
from depth_stress import load_depth_stress, stressed_row
from capital_report import load_policy, verify_capital
from readable_charts import generate as generate_spread
from plot_price_comparison import generate as generate_price
from backtest_fixtures import fixture


def run(binary, root, output, percentage=None, capital=None):
    """直接调用正式二进制，100%必须与未指定压力时输出逐字节一致。"""
    command = [binary, str(root), '20260511', '20260511', str(output), '.5', '0', '0',
               'probability-bridge', '1', '20261201', '.5', '1000', str(capital) if capital else '-', 'spread-only',
               str(REPO / 'configs/strategy.cfg')]
    if percentage is not None:
        command.append(str(percentage))
    return subprocess.run(command, capture_output=True, text=True, timeout=30)


with tempfile.TemporaryDirectory() as temporary:
    base = Path(temporary)
    root = base / 'data'
    folder = fixture(root, 20260511, ['09:30:00.100000', '09:30:00.600000',
                                    '09:30:01.100000', '09:30:01.600000', '09:30:02.100000'], closing=True)
    for path in folder.glob('*.csv'):
        rows = records(path)
        for index, row in enumerate(rows):
            for side in ('bid', 'ask'):
                for level, quantity in enumerate([1, 2, 4, 6, 10], 1):
                    row[f'{side}_volume_{level}'] = str(quantity)
                    # 留出足够开仓价差，使20%场景确实进入跨档成交核验。
                    if path.stem == 'MO2606-C-8700' and index < 2:
                        field = f'{side}_price_{level}'
                        row[field] = str(float(row[field]) + 4)
        with path.open('w', encoding='utf8', newline='') as stream:
            writer = csv.DictWriter(stream, fieldnames=rows[0])
            writer.writeheader()
            writer.writerows(rows)
    example = records(folder / 'IM2606.csv')[0]
    scaled = stressed_row(example, 20)
    assert [int(scaled[f'ask_volume_{i}']) for i in range(1, 6)] == [1, 2, 0, 0, 0]
    assert scaled['ask_price_1'] == example['ask_price_4']
    assert example['ask_volume_1'] == '1'
    symbols = ['IM2606'] + [f'MO2606-{side}-{strike}' for strike in range(7600, 9501, 100) for side in 'CP']
    inputs = [dict(day='20260511', instrument=str(symbols.index(path.stem) + 1), path=str(path))
              for path in sorted(folder.glob('*.csv'))]
    for percentage in (None, 100, 50, 20, 1):
        output = base / str(percentage)
        result = run(sys.argv[1], root, output, percentage)
        assert result.returncode == 0, result.stderr
        metadata = dict(inputs=inputs, model='probability-bridge', latency_ms=.5, loss_weight=1,
                        shared_fraction=.5, seed=20261201, max_bridge_gap_ms=1000,
                        quote_depth=5, depth_retained_percent=percentage or 100)
        checked = verify_results(output, inputs, .5, metadata)
        if percentage in (50, 20):
            assert checked['fill_events'] > 0
        if percentage == 1:
            assert checked['fill_events'] == 0
        if percentage == 100:
            for path in (base / 'None').iterdir():
                assert path.read_bytes() == (output / path.name).read_bytes(), path.name
    # 用未缩量的原始盘口核验压力成交必须失败，防止核验链路漏接变换。
    metadata['depth_retained_percent'] = 100
    try:
        verify_results(base / '50', inputs, .5, metadata)
    except ValueError:
        pass
    else:
        raise AssertionError('压力成交错误地通过了原盘口核验')
    config = base / 'stress.cfg'
    for invalid in ('', 'retained_percent=0', 'retained_percent=101', 'retained_percent=nan',
                    'retained_percent=20.5', 'unknown=50', 'retained_percent=20\nretained_percent=50'):
        config.write_text(invalid, encoding='utf8')
        try:
            load_depth_stress(config)
        except (ValueError, ArithmeticError):
            pass
        else:
            raise AssertionError(invalid)
    assert run(sys.argv[1], root, base / 'invalid', '20x').returncode != 0
    # 已持仓后缩量至空侧：不能出现零估值、虚假平仓或“可执行”的期末标志。
    for path in folder.glob('*.csv'):
        rows = records(path)
        for row in rows[2:]:
            for side in ('bid', 'ask'):
                for level in range(1, 6):
                    row[f'{side}_volume_{level}'] = '1'
        with path.open('w', encoding='utf8', newline='') as stream:
            writer = csv.DictWriter(stream, fieldnames=rows[0])
            writer.writeheader()
            writer.writerows(rows)
    capital_config = REPO / 'configs/capital-borrowed-1.5m.cfg'
    empty_output = base / 'empty-after-open'
    result = run(sys.argv[1], root, empty_output, 20, capital_config)
    assert result.returncode == 0, result.stderr
    metadata.update(depth_retained_percent=20, capital_policy=load_policy(capital_config))
    verify_results(empty_output, inputs, .5, metadata)
    capital, _ = verify_capital(empty_output, metadata)
    assert capital['ending_stale'] and records(empty_output / 'positions.csv')
    assert all(float(row['mark_points']) > 0 for row in records(empty_output / 'capital-positions.csv'))
    (empty_output / 'run-metadata.json').write_text(json.dumps(metadata), encoding='utf8')
    for generate in (generate_spread, generate_price):
        try:
            generate(empty_output)
        except ValueError as error:
            assert '未接入容量压力盘口' in str(error)
        else:
            raise AssertionError('旧绘图错误地使用原始盘口解释压力成交')
    print('PASS depth capacity: floor/compact/empty/identity, CSV-to-fills, independent audit and invalid config')
