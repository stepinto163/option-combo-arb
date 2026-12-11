"""完整2025日历五段回测：原参数，段内连续持仓，末仓不丢弃。"""
import argparse
import csv
import os
from pathlib import Path

from backtest_all_2025 import render
from backtest_volatile_periods import run_case, valuation_context, archive_capital_evidence
from evaluate_spread_parameters import read_json, write_json, digest
from prepare_year2025 import trading_calendar
from loss_attribution import build_report as build_loss_report
from market_universe import load_universe


def make_plan(root):
    """使用CRC已核验清单建计划，再核对实际文件覆盖；不重复扫描2亿行做选样。"""
    audit = read_json(root/'archive-audit.json')
    if audit['state'] != 'extracted_crc_verified':
        raise ValueError('解压及CRC尚未完成')
    periods, inventory, all_days = [], [], []
    for item in audit['archives']:
        segment = root/item['segment']
        with (segment/'contracts.csv').open(encoding='utf-8-sig') as stream:
            contracts = list(csv.DictReader(stream))
        # 在启动首段前校验全部合约范围，避免跑完数段才发现后续清单不兼容。
        universe = load_universe(segment,item['expiry'])
        days = item['days']
        actual = sorted(segment.glob('*/*/*.csv'))
        if len(actual) != item['files'] or {path.parent.name for path in actual} != set(days):
            raise ValueError('实际文件覆盖与压缩包清单不一致')
        iso = lambda day: f'{day[:4]}-{day[4:6]}-{day[6:]}'
        periods.append((item['future'],item['segment'],iso(days[0]),iso(days[-1]),item['expiry']))
        inventory.append(dict(segment=item['segment'],future=item['future'],contract_count=len(contracts),
                              days=[dict(day=day) for day in days],universe=universe))
        all_days.extend(days)
    if len(all_days) != len(set(all_days)) or set(all_days) != trading_calendar():
        raise ValueError('全年交易日覆盖不一致')
    return dict(state='running',full_calendar=True,trading_days=len(all_days),periods=periods,
                universe_audit=inventory,archive_audit=audit,
                scope='全年日历覆盖；五段独立账户，段末保留未平，未模拟连续换月')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data-root',type=Path,required=True)
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--binary',type=Path,default=Path('build/linux-release/option_arb_backtest'))
    parser.add_argument('--timeout-seconds',type=int,default=7200)
    args = parser.parse_args()
    if os.name != 'posix':
        parser.error('请在Ubuntu执行以启用进程组看门狗')
    if not 1 <= args.timeout_seconds <= 86400:
        parser.error('超时须在1到86400秒')
    args.data_root = args.data_root.resolve()
    args.output = args.output.resolve()
    args.binary = args.binary.resolve()
    if args.output.exists() and any(args.output.iterdir()):
        parser.error('输出目录必须为空')
    plan = make_plan(args.data_root)
    plan['binary_sha256'] = digest(args.binary)
    args.output.mkdir(parents=True,exist_ok=True)
    (args.output/'.gitattributes').write_text('* -text whitespace=blank-at-eol,blank-at-eof,space-before-tab,cr-at-eol\n',encoding='utf8')
    write_json(args.output/'selection.json',plan)
    results = []
    try:
        for period in plan['periods']:
            result = run_case(args,*period)
            result['stage'] = 'full_2025_calendar_independent_segment'
            folder = args.output/result['name']
            result['max_stress_utilization'] = read_json(folder/'capital-summary.json')['maximum_stress_utilization']
            valuation_context(folder)
            results.append(result)
            write_json(args.output/'comparison.json',results)
        render(args.output,results,plan)
        build_loss_report(args.output)
        archive_capital_evidence(args.output,threshold_bytes=1_000_000)
        plan['state'] = 'completed_and_independently_checked'
    except BaseException:
        plan['state'] = 'failed_or_unverified'
        raise
    finally:
        write_json(args.output/'selection.json',plan)


if __name__ == '__main__':
    main()
