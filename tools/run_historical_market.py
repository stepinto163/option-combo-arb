"""从统一INI启动历史市场，并复用现有源盘口、资金、收益独立核验和报告生成。"""
import argparse
import configparser
from decimal import Decimal
from pathlib import Path
import subprocess
import sys
import tempfile
import backtest_week


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', type=Path, required=True)
    parser.add_argument('--binary', type=Path, required=True)
    args = parser.parse_args()
    path = args.config.resolve()
    binary = args.binary.resolve()
    # C++先验证完整配置；本工具不得把拼错字段默认为其他市场或账户。
    checked = subprocess.run([str(binary), '--config', str(path), '--check-config'], capture_output=True, text=True, encoding='utf8', timeout=15)
    if checked.returncode:
        raise SystemExit(checked.stdout + checked.stderr)
    config = configparser.ConfigParser(interpolation=None)
    config.read(path, encoding='utf-8-sig')
    if config['runtime']['mode'] != 'historical':
        parser.error('只支持historical，禁止运行真实交易模式')
    def resolve(value):
        candidate = Path(value)
        return str(candidate.resolve() if candidate.is_absolute() else (path.parent / candidate).resolve())
    def date(value):
        return value[:4] + '-' + value[4:6] + '-' + value[6:]
    replay, strategy, simulation = config['replay'], config['strategy'], config['simulation']
    command = ['historical-report', '--runtime-config', str(path), '--binary', str(binary),
        '--data-root', resolve(replay['data_root']), '--start', date(replay['from']), '--end', date(replay['through']),
        '--output', resolve(replay['output']), '--strategy-config', resolve(strategy['config']),
        '--capital-config', resolve(config['account']['config']), '--exit-mode', strategy.get('exit_mode', 'spread-only'),
        '--latency-ms', str(Decimal(simulation.get('latency_us', '500')) / 1000),
        '--loss-weight', simulation.get('loss_weight', '1'), '--seed', simulation.get('seed', '20261201'),
        '--shared-fraction', simulation.get('shared_fraction', '0.5'), '--max-bridge-gap-ms', simulation.get('max_gap_ms', '1000'),
        '--timeout-seconds', replay.get('wall_timeout_seconds', '900')]
    if strategy.get('entry_filter'):
        command += ['--entry-filter', resolve(strategy['entry_filter'])]
    if replay.get('universe'):
        values = dict(tuple(part.strip() for part in line.split('#',1)[0].split('=',1))
                      for line in Path(resolve(replay['universe'])).read_text(encoding='utf8').splitlines()
                      if '=' in line.split('#',1)[0])
        from market_universe import load_universe
        actual = load_universe(Path(resolve(replay['data_root'])), date(values['expiry']))
        expected = {key: ','.join(map(str,value)) if isinstance(value,list) else str(value) for key,value in actual.items()}
        if values != expected:
            parser.error('配置的合约范围与数据清单不一致，拒绝静默替换')
        command += ['--contract-expiry', date(values['expiry'].strip())]
    # 缩量配置只作用于模拟市场；策略与成交模型仍读取同一深度。
    with tempfile.TemporaryDirectory(prefix='historical-market-') as temporary:
        if simulation.getint('depth_retained_percent', 100) != 100:
            stress = Path(temporary) / 'depth.cfg'
            stress.write_text('retained_percent=' + simulation['depth_retained_percent'] + '\n', encoding='utf8')
            command += ['--depth-stress-config', str(stress)]
        previous_argv = sys.argv
        try:
            sys.argv = command
            backtest_week.main()
        finally:
            sys.argv = previous_argv


if __name__ == '__main__':
    main()
