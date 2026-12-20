"""Windows顺序编排：每段先历史统计，再Ubuntu回放，完整核验后才进入下一段。"""
import argparse
import base64
import gzip
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys

from evaluate_spread_parameters import read_json, write_json, digest
from rolling_period_report import build_overview

YEAR = Path('docs/reports/2025-full-calendar-1.5m-open7-exit4')
PERIODS = [
    ('IM2606-2026', Path('docs/reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4'), '2026-06-19'),
    ('IM2503', YEAR/'IM2503', '2025-03-21'),
    ('IM2506', YEAR/'IM2506', '2025-06-20'),
    ('IM2509', YEAR/'IM2509', '2025-09-19'),
    ('IM2603-2025', YEAR/'IM2603', '2026-03-20')]


def execute(command, log, timeout):
    """单子进程、单数学线程和独立超时；失败保留日志，不自动增加并发或负载。"""
    environment = dict(os.environ)
    for name in ['OMP_NUM_THREADS','OPENBLAS_NUM_THREADS','MKL_NUM_THREADS','NUMEXPR_NUM_THREADS']:
        environment[name] = '1'
    environment['PYTHONUTF8'] = '1'
    if log.exists():
        number = 1
        while log.with_name(log.stem+f'.attempt-{number}.log').exists():
            number += 1
        log.rename(log.with_name(log.stem+f'.attempt-{number}.log'))
    with log.open('w',encoding='utf-8') as stream:
        process = subprocess.Popen(command,stdout=stream,stderr=subprocess.STDOUT,env=environment)
        try:
            code = process.wait(timeout=timeout)
        except BaseException:
            subprocess.run(['taskkill','/PID',str(process.pid),'/T','/F'],capture_output=True)
            process.wait()
            raise
    if code:
        raise RuntimeError(f'子步骤退出{code}，查看{log}')


def create_plan(args):
    """先核对所有源基线与资金/模型参数；2026无显式合约身份交给实际contracts清单确认。"""
    cases = []
    reference = None
    for name, baseline, expiry in PERIODS:
        metadata = read_json(baseline/'run-metadata.json')
        assert metadata['state']=='completed_and_independently_checked'
        parameters = {key:metadata[key] for key in ['capital_policy','backtest_policy','strategy_policy','model','seed','shared_fraction','max_bridge_gap_ms','quote_depth','exit_mode']}
        if reference is None:
            reference = parameters
        assert reference==parameters, name
        cases.append(dict(name=name,baseline=str(baseline),expiry=expiry,start=metadata['start'],end=metadata['end'],state='pending',baseline_sha256=digest(baseline/'run-metadata.json')))
    return dict(state='running',cases=cases,settings_sha256=digest(args.config),binary_sha256=digest(args.binary),source_commit=subprocess.check_output(['git','rev-parse','HEAD'],text=True).strip(),scope='独立账户、同参数、前5日观察；非连续换月账户')


def case_commands(args, case):
    """路径用参数传递；WSL命令逐参数shell引用，不拼接未转义文件名。"""
    prepared = args.prepared/case['name']
    output = args.output/case['name']
    preparation = [sys.executable,'tools/prepare_rolling_opposite.py','--baseline',case['baseline'],'--contract-expiry',case['expiry'],'--config',str(args.config),'--output',str(prepared)]
    run = ['/usr/bin/python3','tools/run_rolling_opposite_study.py','--baseline',Path(case['baseline']).as_posix(),'--prepared',prepared.as_posix(),'--output',output.as_posix(),'--binary',args.binary.as_posix()]
    workspace = Path.cwd().as_posix()
    linux_workspace = '/mnt/'+workspace[0].lower()+workspace[2:]
    command = 'cd '+shlex.quote(linux_workspace)+' && '+shlex.join(run)
    replay = ['wsl','-d','Ubuntu','--','bash','--noprofile','--norc','-c',command]
    return prepared, output, [
        ('prepare',preparation,2700),
        ('replay',replay,15500),
        ('report',[sys.executable,'tools/rolling_period_report.py',str(output)],300),
        ('audit',[sys.executable,'tests/check_rolling_period.py',str(output)],1200)]


def preserve_report_revision(output):
    """修改展示或审计器前保存旧文档与验证字节，不覆盖实际引擎输出和执行快照。"""
    if not (output/'comparison.json').exists():
        return
    number = 1
    while (output/f'report-revision-{number}.json.gz').exists():
        number += 1
    names = ['report.html','report.md','comparison.json','comparison-verification.json']
    saved = {name:dict(sha256=digest(output/name),base64=base64.b64encode((output/name).read_bytes()).decode()) for name in names if (output/name).exists()}
    (output/f'report-revision-{number}.json.gz').write_bytes(gzip.compress(json.dumps(saved).encode(),mtime=0))


def reuse_execution(output, prepared, plan, case):
    """仅复用已经跑完且核验的同二进制/同源基线回放，不把失败回放标成成功。"""
    if not (output/'execution-plan.json').exists():
        return False
    execution = read_json(output/'execution-plan.json')
    assert execution['state']=='completed_and_independently_checked'
    assert execution['binary_sha256']==plan['binary_sha256']
    assert read_json(output/'preparation.json')['baseline_sha256']==case['baseline_sha256']
    assert read_json(output/'preparation.json')['rule_sha256']==digest(prepared/'rolling-filter.csv')
    for name in ['baseline','dynamic']:
        metadata = read_json(output/name/'run-metadata.json')
        assert metadata['state']=='completed_and_independently_checked'
        assert metadata['binary_sha256']==plan['binary_sha256']
    preserve_report_revision(output)
    return True


def run_case(args, plan, case):
    """本段完整检查后才发布完成状态；中断重入仅复用哈希完全匹配的已生成历史。"""
    prepared, output, commands = case_commands(args, case)
    if 'tool_sha256' in case:
        case.setdefault('attempt_history',[]).append({key:case.get(key) for key in ['state','commands','tool_sha256','auditor_sha256','verification_sha256']})
    reuse = reuse_execution(output,prepared,plan,case)
    case['commands'] = {name:command for name,command,_ in commands}
    case['tool_sha256'] = {str(path):digest(path) for path in Path('tools').glob('*rolling*.py')}
    case['auditor_sha256'] = digest(Path('tests/check_rolling_period.py'))
    for stage, command, timeout in commands:
        if stage=='prepare' and prepared.exists():
            history = read_json(prepared/'preparation.json')
            assert history['state']=='prepared' and history['config_sha256']==plan['settings_sha256']
            assert history['baseline_sha256']==case['baseline_sha256']
            continue
        if stage=='replay' and reuse:
            continue
        case['state'] = stage
        write_json(args.output/'batch-plan.json',plan)
        build_overview(args.output)
        print(case['name'],stage,flush=True)
        execute(command,args.output/(case['name']+'-'+stage+'.log'),timeout)
    assert all(digest(Path(path))==value for path,value in case['tool_sha256'].items())
    assert digest(Path('tests/check_rolling_period.py'))==case['auditor_sha256']
    case['state'] = 'completed_and_checked'
    case['verification_sha256'] = digest(output/'comparison-verification.json')
    write_json(args.output/'batch-plan.json',plan)
    build_overview(args.output)
    print('COMPLETE',case['name'],flush=True)


def main(args):
    """串行且可续接；不覆盖失败输出，不静默略过失败或未完成段。"""
    if os.name!='nt':
        raise ValueError('请在已安装pandas/NumPy/Playwright的Windows环境运行此编排器')
    if args.resume:
        plan = read_json(args.output/'batch-plan.json')
        assert plan['binary_sha256']==digest(args.binary) and plan['settings_sha256']==digest(args.config)
    else:
        plan = create_plan(args)
        args.output.mkdir(parents=True,exist_ok=False)
        (args.output/'.gitattributes').write_bytes(b'* -text whitespace=cr-at-eol\n')
        write_json(args.output/'batch-plan.json',plan)
    plan['state'] = 'running'
    build_overview(args.output)
    try:
        for case in plan['cases']:
            if case['state']=='completed_and_checked':
                assert digest(args.output/case['name']/'comparison-verification.json')==case['verification_sha256']
                if not args.refresh_reports:
                    continue
            run_case(args,plan,case)
        plan['state'] = 'completed_and_checked'
    except BaseException:
        plan['state'] = 'failed_or_unverified'
        raise
    finally:
        write_json(args.output/'batch-plan.json',plan)
        build_overview(args.output)
    print('ALL PERIODS COMPLETE',flush=True)


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output',type=Path,default=Path('docs/reports/rolling-opposite-cross-period'))
    parser.add_argument('--prepared',type=Path,default=Path('build/backtests/rolling-opposite-cross-period'))
    parser.add_argument('--config',type=Path,default=Path('configs/rolling-opposite-study.json'))
    parser.add_argument('--binary',type=Path,default=Path('build/linux-release/option_arb_backtest'))
    parser.add_argument('--resume',action='store_true')
    parser.add_argument('--refresh-reports',action='store_true',help='复用已核验执行，归档旧展示后重新生成并审计报告')
    main(parser.parse_args())
