"""同一二进制配置切换、严格校验、相对路径与失败日志；不连接外部服务。"""
import configparser
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    binary = Path(sys.argv[1]).resolve()
    template = Path(__file__).resolve().parents[1] / 'configs/live.example.ini'
    with tempfile.TemporaryDirectory(prefix='option-arb-live-') as temporary:
        root = Path(temporary)
        ini = root / 'config.ini'
        def original():
            cfg = configparser.ConfigParser(interpolation=None)
            cfg.read(template, encoding='utf8')
            cfg['runtime']['state_directory'] = 'state'
            return cfg
        def run(cfg, check=True):
            with ini.open('w', encoding='utf8') as output:
                cfg.write(output)
            args = [str(binary), '--config', str(ini)] + (['--check-config'] if check else [])
            return subprocess.run(args, cwd=root.parent, capture_output=True, text=True, encoding='utf8', timeout=10)
        for market in ['ctp_market', 'yd']:
            for execution in ['ctp_execution', 'yd']:
                cfg = original()
                cfg['runtime'].update(market_channel=market, execution_channel=execution)
                result = run(cfg)
                assert result.returncode == 0, result.stdout + result.stderr
                assert 'network_connected=false' in result.stdout
                assert ('market=yd' if market == 'yd' else 'market=ctp') in result.stdout
                assert ('execution=yd' if execution == 'yd' else 'execution=ctp') in result.stdout
        for section, key, value in [
            ('runtime', 'mode', 'strategy'),
            ('runtime', 'market_channel', 'ctp_execution'),
            ('runtime', 'execution_channel', 'missing'),
            ('runtime', 'observation_seconds', '0'),
            ('runtime', 'startup_timeout_seconds', '1junk'),
            ('runtime', 'unknown', 'secret-do-not-log'),
            ('channel.yd', 'provider', 'mock'),
            ('channel.ctp_market', 'endpoint', 'tcp://missing-port'),
            ('instrument.2', 'symbol', 'IM2703'),
        ]:
            cfg = original()
            cfg[section][key] = value
            result = run(cfg)
            assert result.returncode != 0
            assert 'secret-do-not-log' not in result.stderr
        cfg = original()
        run(cfg)
        with ini.open('a', encoding='utf8') as output:
            output.write('\n[runtime]\nmode=observe\n')
        duplicate = subprocess.run([str(binary), '--config', str(ini), '--check-config'], capture_output=True, timeout=10)
        assert duplicate.returncode != 0
        # 失败也写到相对于配置文件的目录；不依赖调用方当前目录，不输出密码。
        cfg = original()
        cfg['channel.ctp_market']['password'] = 'secret-do-not-log'
        result = run(cfg, check=False)
        assert result.returncode != 0
        logs = list((root / 'state').glob('startup-*.log'))
        assert len(logs) == 1
        content = logs[0].read_text(encoding='utf8')
        assert 'state=failed' in content and 'SDK' in content
        assert 'secret-do-not-log' not in content + result.stdout + result.stderr
        assert 'state=observation_complete' not in content
        wrapper = template.parents[1] / 'tools/run_live_channels.py'
        wrapped = subprocess.run([sys.executable, str(wrapper), '--binary', str(binary), '--config', str(ini)],
                                 cwd=root.parent, capture_output=True, text=True, encoding='utf8', timeout=10)
        assert wrapped.returncode == 2
        assert 'state=failed' in wrapped.stdout
        assert 'secret-do-not-log' not in wrapped.stdout + wrapped.stderr
        # 自动执行白名单与显式开关：所有检查均不连接柜台。
        cfg = original()
        cfg['runtime'].update(mode='yd_test_execution', market_channel='yd', execution_channel='yd', instrument_count='1')
        cfg.remove_section('instrument.2')
        cfg.remove_section('instrument.3')
        cfg['instrument.1'].update(symbol='cu2701', exchange='SHFE', price_scale='10', tick_size='100', multiplier='5')
        cfg['channel.yd'].update(endpoint='118.190.175.212', port='41600', user='001', investor='001')
        assert run(cfg).returncode == 0
        refused = run(cfg, check=False)
        assert refused.returncode != 0 and '--execute-public-test' in refused.stderr
        cfg['channel.yd']['port'] = '40600'
        assert run(cfg).returncode != 0  # 中金端口不能继续使用铜合约。
        cfg['instrument.1'].update(symbol='IM2701', exchange='CFFEX', price_scale='10', tick_size='2', multiplier='200')
        assert run(cfg).returncode == 0
        cfg['instrument.1']['multiplier'] = '5'
        assert run(cfg).returncode != 0
        cfg['instrument.1']['multiplier'] = '200'
        cfg['channel.yd']['port'] = '40602'
        assert run(cfg).returncode != 0
        cfg['channel.yd']['port'] = '40600'
        # 同一策略文件也能用于原生公共三腿入口；公共一档行情拒绝五档配置。
        shared = original()
        shared['runtime'].update(mode='yd_test_strategy', market_channel='yd', execution_channel='yd')
        shared['channel.yd'].update(endpoint='118.190.175.212', port='41600', user='001', investor='001')
        one_level = root/'strategy-one-level.cfg'
        one_level.write_text((template.parent/'strategy.cfg').read_text(encoding='utf8').replace('quote_depth=5', 'quote_depth=1'), encoding='utf8')
        shared['strategy'] = {'config': str(one_level)}
        shared_result = run(shared)
        assert shared_result.returncode == 0, shared_result.stderr
        shared['channel.yd']['port'] = '40600'
        assert run(shared).returncode == 0
        shared['strategy']['config'] = str(template.parent/'strategy-candidate-open7-exit4.cfg')
        assert run(shared).returncode != 0
        cfg['channel.yd']['endpoint'] = '127.0.0.1'
        assert run(cfg).returncode != 0
    print('PASS 四种配置、错误字段/模式/角色/重复项、路径独立、SDK失败与脱敏日志')


if __name__ == '__main__':
    main()
