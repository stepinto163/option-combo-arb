"""复跑IM2506单份情景：仅改变资金配置中的每批份数，复用已经核验的动态规则。"""
import os
from pathlib import Path
import shutil

from evaluate_spread_parameters import read_json, write_json, digest
from run_rolling_opposite_study import command_for, execute, snapshot

OLD = Path('docs/reports/rolling-opposite-cross-period/IM2506')
OUTPUT = Path('docs/reports/2025-IM2506-rolling-single-unit')
CAPITAL = Path('configs/capital-borrowed-1.5m.cfg')


def run():
    """输入固定、串行回放；超时终止整个进程组，失败保留现场和状态。"""
    if os.name != 'posix' or OUTPUT.exists():
        raise ValueError('请在Ubuntu运行，输出目录必须不存在')
    previous = (OLD/'dynamic/capital-config.cfg').read_text(encoding='utf-8')
    current = CAPITAL.read_text(encoding='utf-8')
    values = lambda text: dict(line.strip().split('=', 1) for line in text.splitlines()
                               if line.strip() and not line.lstrip().startswith('#'))
    expected = dict(values(previous), max_batch_units='1')
    assert values(current) == expected
    OUTPUT.mkdir(parents=True)
    (OUTPUT/'.gitattributes').write_text('* -text whitespace=cr-at-eol\n')
    shutil.copyfile(OLD/'rolling-filter.csv', OUTPUT/'rolling-filter.csv')
    metadata = read_json(OLD/'dynamic/run-metadata.json')
    command = command_for(OUTPUT, 'dynamic', Path('build/linux-release/option_arb_backtest'),
                          metadata, OLD/'dynamic')
    command[command.index('--capital-config')+1] = str(CAPITAL)
    plan = dict(state='running', command=command, comparison_source=str(OLD/'dynamic'),
                only_change={'max_batch_units': [5, 1]}, source_sha256=snapshot(OUTPUT),
                binary_sha256=digest(Path('build/linux-release/option_arb_backtest')),
                capital_sha256=digest(CAPITAL), rules_sha256=digest(OUTPUT/'rolling-filter.csv'))
    write_json(OUTPUT/'execution-plan.json', plan)
    try:
        execute(OUTPUT, 'dynamic', command)
        assert all(digest(Path(name)) == value for name, value in plan['source_sha256'].items())
        assert digest(CAPITAL) == plan['capital_sha256']
        plan['state'] = 'completed_and_independently_checked'
    except BaseException:
        plan['state'] = 'failed_or_unverified'
        raise
    finally:
        write_json(OUTPUT/'execution-plan.json', plan)


if __name__ == '__main__':
    run()
