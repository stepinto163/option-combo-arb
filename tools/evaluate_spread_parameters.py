"""固定价差参数的时间分段比较；只运行离线回测，不修改生产或默认配置。"""
import argparse
import csv
import datetime as dt
import hashlib
import json
import statistics
import subprocess
import sys
from pathlib import Path

from strategy_config import load_strategy, save_strategy


CANDIDATES = (
    ('baseline', 5, None),
    ('open5_exit1', 5, -1),
    ('open5_exit2', 5, -2),
    ('open6_exit2', 6, -2),
    ('open6_exit3', 6, -3),
    ('open7_exit4', 7, -4),
)
EXIT_KEYS = ('exit_threshold_points', 'exit_1030_points', 'exit_1330_points', 'exit_1430_points')


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + '\n', encoding='utf8')


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def cycle_duration(row):
    """持仓时长包含跨夜和周末，仅统计已核对归零的周期，另列未平数量。"""
    opened = dt.datetime.fromisoformat(row['open_day'] + 'T' + row['open_time'])
    closed = dt.datetime.fromisoformat(row['close_day'] + 'T' + row['close_time'])
    return (closed - opened).total_seconds() / 3600


def collect_result(folder, name, stage):
    """净收益同时保留含/不含浮动损益；筛选不能靠隐藏未平亏损提高排名。"""
    metadata = read_json(folder / 'run-metadata.json')
    if metadata['state'] != 'completed_and_independently_checked':
        raise ValueError(f'回测尚未独立核验：{folder}')
    engine = read_json(folder / 'engine-summary.json')
    capital = read_json(folder / 'capital-summary.json')
    metrics = read_json(folder / 'performance-metrics.json')
    with (folder / 'cycles.csv').open(encoding='utf-8-sig', newline='') as stream:
        cycles = list(csv.DictReader(stream))
    closed = [row for row in cycles if row['flat_verified'] == '1']
    peak = float(capital['initial_cents'])
    drawdown = 0.0
    with (folder / 'capital.csv').open(encoding='utf-8-sig', newline='') as stream:
        for row in csv.DictReader(stream):
            equity = float(row['equity_cents'])
            peak = max(peak, equity)
            drawdown = max(drawdown, peak - equity)
    durations = [cycle_duration(row) for row in closed]
    same_day = sum(row['open_day'] == row['close_day'] for row in closed)
    return dict(name=name, stage=stage, start=metadata['start'], end=metadata['end'],
                seed=engine['seed'], closed=len(closed), same_day_closed=same_day,
                active=engine['active'], gross_yuan=engine['realized_gross_cents'] / 100,
                fees_yuan=capital['fee_cents'] / 100, interest_yuan=capital['interest_cents'] / 100,
                net_realized_yuan=metrics['net_realized_cents'] / 100,
                net_equity_yuan=capital['net_pnl_cents'] / 100,
                unrealized_yuan=(capital['net_pnl_cents'] - metrics['net_realized_cents']) / 100,
                max_recorded_drawdown_yuan=drawdown / 100,
                median_closed_hours=statistics.median(durations) if durations else None,
                max_closed_hours=max(durations) if durations else None,
                margin_max_yuan=capital['maximum_margin_cents'] / 100,
                risk_exits=capital['risk_exit_triggers'], stopped=engine['execution_stopped'],
                strategy=metadata['strategy_policy'], rows=engine['rows'],
                verification=metadata['state'], report=str(folder / 'report.html'),
                evidence_sha256={file: digest(folder / file) for file in (
                    'run-metadata.json', 'engine-summary.json', 'capital-summary.json',
                    'capital-verification.json', 'cycles.csv', 'fills.csv', 'orders.csv')})


def run_case(args, stage, name, start, end, seed=20261201):
    """每次单独进程、串行运行并设超时；沿用正式入口的源盘口/现金/保证金独立核验。"""
    folder = args.output / stage / name
    if not (folder / 'run-metadata.json').exists():
        command = [sys.executable, 'tools/backtest_week.py', '--data-root', str(args.data_root),
                   '--start', start, '--end', end, '--binary', str(args.binary),
                   '--strategy-config', str(args.output / 'configs' / f'{name}.cfg'),
                   '--capital-config', str(args.capital_config),
                   '--backtest-config', str(args.backtest_config), '--exit-mode', 'spread-only',
                   '--seed', str(seed), '--output', str(folder)]
        print(f'START {stage} {name} {start}..{end} seed={seed}', flush=True)
        subprocess.run(command, check=True, timeout=1500)
    metadata = read_json(folder / 'run-metadata.json')
    expected = load_strategy(args.output / 'configs' / f'{name}.cfg')
    if (metadata['start'], metadata['end'], metadata['seed'], metadata['strategy_policy']) != (
            start, end, seed, expected):
        raise ValueError(f'已有结果与当前实验不一致：{folder}')
    result = collect_result(folder, name, stage)
    print(json.dumps({key: result[key] for key in (
        'stage', 'name', 'closed', 'same_day_closed', 'net_realized_yuan', 'net_equity_yuan',
        'active', 'max_recorded_drawdown_yuan')}, ensure_ascii=False), flush=True)
    return result


def initialize_plan(args):
    """在看检验段前固定候选、日期及排名规则；续跑拒绝更换二进制、参数或源代码。"""
    plan = dict(training=['2026-05-11', '2026-05-29'], validation=['2026-06-01', '2026-06-05'],
                candidates=CANDIDATES, independent_initial_capital=True,
                selection='训练段无停止、无风险退出、至少3次平仓，按含浮动损益净收益排序；平仓数仅作同值次序',
                hashes={str(path): digest(path) for path in (
                    args.binary, args.strategy_config, args.capital_config, args.backtest_config,
                    Path(__file__), args.data_root / 'pull_summary.json')})
    plan = json.loads(json.dumps(plan))
    args.output.mkdir(parents=True, exist_ok=True)
    path = args.output / 'experiment-plan.json'
    if path.exists() and read_json(path) != plan:
        raise ValueError('实验计划已变化，请使用新的输出目录，不能复用旧结果')
    write_json(path, plan)
    (args.output / 'configs').mkdir(exist_ok=True)
    base = load_strategy(args.strategy_config)
    for name, opening, closing in CANDIDATES:
        values = dict(base)
        values['open_threshold_points'] = opening
        if closing is not None:
            values.update({key: closing for key in EXIT_KEYS})
        save_strategy(args.output / 'configs' / f'{name}.cfg', values)
    return plan


def select_training(training):
    """冻结训练胜出者和交易次数最多者，检验段结果不反馈到选择过程。"""
    eligible = [row for row in training if not row['stopped'] and row['risk_exits'] == 0 and row['closed'] >= 3]
    if not eligible:
        raise ValueError('训练段没有达到预先约定条件的候选，不能宣称找到优选参数')
    best = max(eligible, key=lambda row: (row['net_equity_yuan'], row['closed']))
    frequent = max(eligible, key=lambda row: (row['closed'], row['net_equity_yuan']))
    return dict(winner=best['name'], frequency_candidate=frequent['name'],
                validation_candidates=list(dict.fromkeys(['baseline', best['name'], frequent['name']])))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data-root', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--binary', type=Path, default=Path('build/linux/option_arb_backtest'))
    parser.add_argument('--strategy-config', type=Path, default=Path('configs/strategy.cfg'))
    parser.add_argument('--capital-config', type=Path, default=Path('configs/capital-borrowed-1.5m.cfg'))
    parser.add_argument('--backtest-config', type=Path, default=Path('configs/backtest-0.5ms.cfg'))
    parser.add_argument('--phase', choices=['train', 'validate', 'full'], default='train')
    args = parser.parse_args()
    plan = initialize_plan(args)
    if args.phase == 'train':
        training = []
        for name, _, _ in CANDIDATES:
            training.append(run_case(args, 'train', name, *plan['training']))
            write_json(args.output / 'training-results.json', training)
        write_json(args.output / 'selection.json', select_training(training))
    else:
        selection = read_json(args.output / 'selection.json')
        if selection != select_training(read_json(args.output / 'training-results.json')):
            raise ValueError('冻结选择与训练结果不符')
        if args.phase == 'validate':
            results = [run_case(args, 'validation', name, *plan['validation'])
                       for name in selection['validation_candidates']]
        else:
            results = [run_case(args, 'full', selection['winner'], '2026-05-11', '2026-06-05')]
        write_json(args.output / f'{args.phase}-results.json', results)


if __name__ == '__main__':
    main()
