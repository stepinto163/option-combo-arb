"""统一启动器与旧入口共用配置/策略；无SDK网络，错误输入不得降级或覆盖结果。"""
import configparser
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from backtest_fixtures import fixture
ROOT = Path(__file__).resolve().parents[1]

def run(binary, config, check=False):
    return subprocess.run([binary, '--config', str(config)] + (['--check-config'] if check else []),
                          capture_output=True, text=True, encoding='utf8', timeout=25)

with tempfile.TemporaryDirectory() as temporary:
    base = Path(temporary)
    fixture(base/'data', 20260511, ['09:30:00.100000','09:30:00.600000','09:30:01.100000','09:30:01.600000','09:30:02.100000'], closing=True)
    cfg = configparser.ConfigParser(interpolation=None)
    cfg.read(ROOT/'configs/replay-market.example.ini', encoding='utf8')
    cfg['runtime']['state_directory'] = str(base/'state')
    cfg['replay'].update(data_root=str(base/'data'), through='20260511', output=str(base/'runtime'))
    cfg['strategy']['config'] = str(ROOT/'configs/strategy.cfg')
    cfg['account']['config'] = str(ROOT/'configs/capital-borrowed-1.5m.cfg')
    path = base/'run.ini'
    def save():
        with path.open('w', encoding='utf8') as stream: cfg.write(stream)
    save()
    checked = run(sys.argv[1], path, True)
    assert checked.returncode == 0, checked.stderr
    assert 'sdk_loaded=false' in checked.stdout
    result = run(sys.argv[1], path)
    assert result.returncode == 0, str(result.returncode) + result.stdout + result.stderr
    assert 'replay_complete' in result.stdout
    assert 'orders_are_simulated=true' in result.stdout
    legacy = subprocess.run([sys.argv[2], str(base/'data'), '20260511','20260511',str(base/'legacy'),'.5','0','0',
        'probability-bridge','1','20261201','.5','1000',str(ROOT/'configs/capital-borrowed-1.5m.cfg'),'spread-only',str(ROOT/'configs/strategy.cfg')],
        capture_output=True,text=True,encoding='utf8',timeout=25)
    assert legacy.returncode == 0, legacy.stderr
    for file in ('orders.csv','fills.csv','cycles.csv','positions.csv','decisions.csv','capital.csv','reconciliations.csv'):
        assert (base/'runtime'/file).read_bytes() == (base/'legacy'/file).read_bytes(), file
    evidence = list(csv.DictReader((base/'runtime/reconciliations.csv').open()))
    assert all(row['status']=='passed' for row in evidence)
    assert evidence[0]['stage']=='startup' and evidence[-1]['stage']=='end_of_data'
    sys.path.insert(0, str(ROOT/'tools'))
    from historical_reconciliation import report_rows
    report_rows(base/'runtime')
    audit_file = base/'runtime/reconciliations.csv'
    original_audit = audit_file.read_text(encoding='utf8')
    broken = evidence[-1].copy()
    broken['position_lots'] = str(int(broken['position_lots']) + 1)
    with audit_file.open('w', newline='', encoding='utf8') as stream:
        writer = csv.DictWriter(stream, fieldnames=evidence[0].keys())
        writer.writeheader(); writer.writerows(evidence[:-1] + [broken])
    try:
        report_rows(base/'runtime')
        raise AssertionError('错误的持仓检查点未被拒绝')
    except ValueError:
        pass
    audit_file.write_text(original_audit, encoding='utf8')
    summary = json.loads((base/'runtime/engine-summary.json').read_text())
    assert summary['orders'] >= 6 and summary['fill_events'] >= 6 and summary['active']==0
    assert run(sys.argv[1], path).returncode != 0
    cfg['runtime']['execution_channel'] = 'yd';save()
    assert run(sys.argv[1], path, True).returncode != 0
    cfg['runtime']['execution_channel'] = 'simulated'
    cfg['simulation']['loss_weight'] = 'nan';save()
    assert run(sys.argv[1], path, True).returncode != 0
    # 启动即停不能把零日期送入融资计息；停止结果不是完整区间回测。
    cfg['simulation']['loss_weight'] = '1'
    cfg['replay'].update(output=str(base/'stopped'), terminal_enabled='true', speed='0')
    (base/'stopped/terminal').mkdir(parents=True)
    (base/'stopped/terminal/stop.request').write_text('{}')
    save()
    result = run(sys.argv[1], path)
    assert result.returncode == 0, result.stderr
    assert 'state=replay_stopped' in result.stdout
    partial = json.loads((base/'stopped/engine-summary.json').read_text())
    assert partial['stop_reason'] == 'user_stop' and partial['execution_stopped']
    assert partial['orders'] == 0 and partial['fill_events'] == 0
    capital = json.loads((base/'stopped/capital-summary.json').read_text())
    assert capital['net_pnl_cents'] == 0 and capital['interest_cents'] == 0
    assert not (base/'stopped/run-in-progress').exists()
    events = [json.loads(line) for line in (base/'stopped/terminal/events.jsonl').read_text().splitlines()]
    assert events[-1]['type'] == 'replay_stopped'
    print('PASS unified historical market / identical strategy results / independent reconciliation / no SDK / fail closed')
