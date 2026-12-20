"""串行验证固定规则兼容性并运行动态对边目标，独立看门狗覆盖完整回放与核验。"""
import argparse
import base64
import gzip
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys

from evaluate_spread_parameters import digest, read_json, write_json
from backtest_volatile_periods import archive_capital_evidence

BASELINE = Path('docs/reports/2025-full-calendar-1.5m-open7-exit4/IM2512')
PREVIOUS = Path('docs/reports/2025-IM2512-relaxed-exit-study/restored')
EVIDENCE = ['orders.csv', 'fills.csv', 'cycles.csv', 'positions.csv', 'daily.csv', 'capital.csv',
            'capital-positions.csv', 'capital-summary.json', 'probabilities.csv', 'decisions.csv',
            'alerts.csv', 'opening-budgets.csv']


def snapshot(output):
    """保存实际源码；运行期间任何变动使执行状态无法标为已核验。"""
    names = subprocess.check_output(['git', 'ls-files', 'src', 'include', 'tools'], text=True).splitlines()
    names += [str(path).replace('\\','/') for path in Path('tools').glob('*rolling*.py')]
    sources = {}
    for name in sorted(set(names)):
        path = Path(name)
        if path.suffix in ('.cpp', '.hpp', '.py'):
            sources[name] = dict(sha256=digest(path), base64=base64.b64encode(path.read_bytes()).decode())
    (output/'execution-source-snapshot.json.gz').write_bytes(gzip.compress(json.dumps(sources).encode(), mtime=0))
    return {name: value['sha256'] for name, value in sources.items()}


def command_for(output, name, binary, metadata, baseline=BASELINE, universe=None):
    """控制组沿用原固定配置；动态组只替换开平规则，资金、撮合和补腿完全相同。"""
    data = Path(metadata['inputs'][0]['path']).parent.parent.parent
    strategy = PREVIOUS if baseline == BASELINE and name == 'dynamic' else baseline
    expiry = str((universe or metadata['market_universe'])['expiry'])
    expiry = expiry[:4]+'-'+expiry[4:6]+'-'+expiry[6:]
    command = [sys.executable, 'tools/backtest_week.py', '--data-root', str(data),
        '--contract-expiry', expiry, '--start', metadata['start'], '--end', metadata['end'],
        '--binary', str(binary), '--strategy-config', str(strategy/'strategy-config.cfg'),
        '--capital-config', str(baseline/'capital-config.cfg'), '--backtest-config', str(baseline/'backtest-config.cfg'),
        '--exit-mode', 'spread-only', '--seed', str(metadata['seed']), '--model', metadata['model'],
        '--shared-fraction', str(metadata['shared_fraction']), '--max-bridge-gap-ms', str(metadata['max_bridge_gap_ms']),
        '--timeout-seconds', '7200', '--output', str(output/name)]
    if name == 'dynamic':
        command += ['--entry-filter', str(output/'rolling-filter.csv')]
    return command


def execute(output, name, command):
    """只启动单一引擎进程组；异常和超时均终止子进程，保留失败日志。"""
    print('START', name, flush=True)
    with (output/(name+'-run.log')).open('w', encoding='utf-8') as log:
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            code = process.wait(timeout=7500)
        except BaseException:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()
            raise
    if code:
        raise RuntimeError(name+'回放或独立核验失败')
    print('COMPLETE', name, flush=True)


def run(args):
    """只接受已经完成且哈希一致的历史规则，不允许覆盖旧报告。"""
    if os.name != 'posix' or args.output.exists():
        raise ValueError('请在Ubuntu执行，输出目录必须不存在')
    prepared = read_json(args.prepared/'preparation.json')
    assert prepared['state'] == 'prepared'
    assert digest(args.prepared/'rolling-filter.csv') == prepared['rule_sha256']
    for name, expected in prepared['source_sha256'].items():
        assert digest(Path('tools')/name) == expected
    args.output.mkdir(parents=True)
    for name in ['preparation.json', 'rolling-filter.csv']:
        shutil.copyfile(args.prepared/name, args.output/name)
    shutil.copytree(args.prepared/'statistics', args.output/'statistics')
    write_json(args.output/'research-config.json', prepared['settings'])
    (args.output/'.gitattributes').write_text('* -text whitespace=cr-at-eol\n')
    assert digest(args.baseline/'run-metadata.json') == prepared['baseline_sha256']
    metadata = read_json(args.baseline/'run-metadata.json')
    commands = {name:command_for(args.output, name, args.binary, metadata, args.baseline, prepared.get('market_universe')) for name in ['baseline', 'dynamic']}
    plan = dict(state='running', commands=commands, binary_sha256=digest(args.binary), source_sha256=snapshot(args.output))
    write_json(args.output/'execution-plan.json', plan)
    try:
        execute(args.output, 'baseline', commands['baseline'])
        matches = {}
        for name in EVIDENCE:
            matches[name] = digest(args.baseline/name)
            assert digest(args.output/'baseline'/name) == matches[name], name
        write_json(args.output/'baseline-compatibility.json', matches)
        execute(args.output, 'dynamic', commands['dynamic'])
        assert all(digest(Path(name)) == expected for name, expected in plan['source_sha256'].items())
        archive_capital_evidence(args.output, threshold_bytes=1000000)
        plan['state'] = 'completed_and_independently_checked'
    except BaseException:
        plan['state'] = 'failed_or_unverified'
        raise
    finally:
        write_json(args.output/'execution-plan.json', plan)
    print('STUDY COMPLETE', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, default=BASELINE)
    parser.add_argument('--prepared', type=Path, default=Path('build/backtests/IM2512-rolling-opposite-signed'))
    parser.add_argument('--output', type=Path, default=Path('docs/reports/2025-IM2512-rolling-opposite-study'))
    parser.add_argument('--binary', type=Path, default=Path('build/linux-release/option_arb_backtest'))
    run(parser.parse_args())
