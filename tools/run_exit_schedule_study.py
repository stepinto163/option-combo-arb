"""恢复IM2512原分时平仓及次日定时退出；复用已验证一致的原规则控制组。"""
import argparse
import base64
import gzip
import json
import os
from pathlib import Path
import signal
import subprocess
import sys

from evaluate_spread_parameters import digest, read_json, write_json
from strategy_config import save_strategy

EXIT_VALUES = dict(exit_threshold_points=-.5, exit_1030_points=-1,
                   exit_1330_points=-1.5, exit_1430_points=-2)
MATCHED_FILES = ('orders.csv', 'fills.csv', 'cycles.csv', 'positions.csv', 'daily.csv', 'probabilities.csv')


def check_control(baseline, control, binary):
    """旧结果与同二进制控制组逐件一致，才允许复用；不把代码版本差异算成参数收益。"""
    original = read_json(baseline / 'run-metadata.json')
    repeated = read_json(control / 'run-metadata.json')
    if repeated['state'] != 'completed_and_independently_checked' or digest(binary) != repeated['binary_sha256']:
        raise ValueError('当前二进制没有可复用的已核验控制组')
    for key in ('start', 'end', 'strategy_policy', 'capital_policy', 'backtest_policy', 'exit_mode',
                'seed', 'model', 'shared_fraction', 'max_bridge_gap_ms', 'market_universe'):
        if original[key] != repeated[key]:
            raise ValueError(f'控制组参数不同：{key}')
    inputs = lambda value: [(row['day'], row['symbol'], row['sha256']) for row in value['inputs']]
    if inputs(original) != inputs(repeated):
        raise ValueError('控制组行情来源不同')
    matches = {}
    for name in MATCHED_FILES:
        matches[name] = digest(baseline / name)
        if matches[name] != digest(control / name):
            raise ValueError(f'控制组交易结果不同：{name}')
    for name, expected in repeated['source_sha256'].items():
        if name.startswith(('src/', 'include/')) and digest(Path(name)) != expected:
            raise ValueError(f'引擎源码已变化：{name}')
    return original, dict(path=str(control.resolve()), binary_sha256=repeated['binary_sha256'], matched_files=matches)


def make_command(args, metadata):
    """明确传入原撮合、资金和开仓参数，只修改退出参数与退出模式。"""
    root = Path(metadata['inputs'][0]['path']).parent.parent.parent
    return [sys.executable, 'tools/backtest_week.py', '--data-root', str(root),
            '--contract-expiry', '2025-12-19', '--start', metadata['start'], '--end', metadata['end'],
            '--binary', str(args.binary), '--strategy-config', str(args.output / 'restored-strategy.cfg'),
            '--capital-config', str(args.baseline / 'capital-config.cfg'),
            '--backtest-config', str(args.baseline / 'backtest-config.cfg'), '--exit-mode', args.exit_mode,
            '--seed', str(metadata['seed']), '--model', metadata['model'],
            '--shared-fraction', str(metadata['shared_fraction']), '--max-bridge-gap-ms', str(metadata['max_bridge_gap_ms']),
            '--timeout-seconds', '7200', '--output', str(args.output / 'restored')]


def snapshot_sources(output):
    """保存运行时实际文件字节；包含已跟踪核心与报告模块，不收集行情或账户配置。"""
    listed = subprocess.check_output(['git', 'ls-files', 'src', 'include', 'tools'], text=True).splitlines()
    names = [name for name in listed if Path(name).suffix in ('.cpp', '.hpp', '.py')]
    names.append('tools/run_exit_schedule_study.py')
    snapshot = {name: dict(sha256=digest(Path(name)), base64=base64.b64encode(Path(name).read_bytes()).decode())
                for name in sorted(set(names))}
    (output / 'execution-source-snapshot.json.gz').write_bytes(gzip.compress(json.dumps(snapshot).encode(), mtime=0))
    return {name: value['sha256'] for name, value in snapshot.items()}


def run(args):
    """单一回放进程组；外层7500秒保护包含报告核验，不允许覆盖已存在结果。"""
    if os.name != 'posix':
        raise ValueError('请在Ubuntu运行，以使用进程组看门狗')
    if args.output.exists():
        raise ValueError('输出目录必须不存在')
    metadata, control = check_control(args.baseline, args.control, args.binary)
    args.output.mkdir(parents=True)
    strategy = dict(metadata['strategy_policy'], **EXIT_VALUES)
    save_strategy(args.output / 'restored-strategy.cfg', strategy)
    command = make_command(args, metadata)
    plan = dict(state='running', baseline=str(args.baseline.resolve()), control=control,
                strategy=strategy, exit_mode=args.exit_mode, command=command,
                source_sha256=snapshot_sources(args.output))
    (args.output / '.gitattributes').write_text('* -text whitespace=cr-at-eol\n', encoding='utf8')
    write_json(args.output / 'experiment-plan.json', plan)
    try:
        with (args.output / 'restored-run.log').open('w', encoding='utf8') as log:
            process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
            try:
                code = process.wait(timeout=7500)
            except BaseException:
                os.killpg(process.pid, signal.SIGKILL)
                process.wait()
                raise
        if code:
            raise RuntimeError('回测或核验失败，详见restored-run.log')
        if any(digest(Path(name)) != expected for name, expected in plan['source_sha256'].items()):
            raise ValueError('运行期间已冻结源码发生变化')
        plan['state'] = 'replay_completed_and_independently_checked'
        print('REPLAY COMPLETE', flush=True)
    except BaseException:
        plan['state'] = 'failed_or_unverified'
        raise
    finally:
        write_json(args.output / 'experiment-plan.json', plan)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, default=Path('docs/reports/2025-full-calendar-1.5m-open7-exit4/IM2512'))
    parser.add_argument('--control', type=Path, default=Path('docs/reports/2025-IM2512-entry-filter-study/baseline'))
    parser.add_argument('--binary', type=Path, default=Path('build/linux-release/option_arb_backtest'))
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--exit-mode', choices=['scheduled', 'spread-only'], default='scheduled')
    run(parser.parse_args())
