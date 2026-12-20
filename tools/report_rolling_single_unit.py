"""核对单份情景唯一参数变化并生成IM2506资金与周转对照。"""
from pathlib import Path
import json
import shutil
import sys

from exit_schedule_comparison import summarize, read, digest, timestamp
from rolling_opposite_report import verify_entries, lookup_rules, bill_lines, waiting_notes
from rolling_period_report import FIELDS, save_report
from run_rolling_single_unit import OLD, OUTPUT


def verify_parameters():
    """核对真实上游元数据、源行情和规则；不替换或补造执行字段。"""
    before = read(OLD/'dynamic/run-metadata.json')
    after = read(OUTPUT/'dynamic/run-metadata.json')
    assert after['capital_policy'] == dict(before['capital_policy'], max_batch_units=1)
    keys = ['start', 'end', 'strategy_policy', 'backtest_policy', 'model', 'seed',
            'shared_fraction', 'max_bridge_gap_ms', 'quote_depth', 'market_universe',
            'exit_mode', 'binary_sha256', 'dynamic_entry_exit', 'latency_ms', 'loss_weight']
    for key in keys:
        assert before[key] == after[key], key
    assert after['exit_mode'] == 'spread-only' and after['dynamic_entry_exit']
    identity = lambda value: [(row['day'],row['symbol'],row['sha256']) for row in value['inputs']]
    assert identity(before) == identity(after)
    rules = digest(OLD/'rolling-filter.csv')
    assert digest(OUTPUT/'dynamic/entry-filter.csv') == rules
    assert digest(OUTPUT/'rolling-filter.csv') == rules
    return dict(only_changed='capital_policy.max_batch_units: 5 -> 1',
                input_files=len(after['inputs']), rules_sha256=rules,
                old_metadata_sha256=digest(OLD/'dynamic/run-metadata.json'),
                new_metadata_sha256=digest(OUTPUT/'dynamic/run-metadata.json'))


def verify_single_unit(cycles):
    """每个实际周期必须1份；上一个周期核对归零后才允许下一次开仓。"""
    previous = None
    for cycle in cycles:
        assert int(cycle['units']) == 1
        if previous is not None:
            assert previous['flat_verified'] == '1'
            assert timestamp(cycle['open_day'],cycle['open_time']) >= timestamp(previous['close_day'],previous['close_time'])
        previous = cycle
    # 复制已存在的历史统计作复算输入，逐件比对来源；这些大统计文件不入Git。
    shutil.copyfile(OLD/'preparation.json', OUTPUT/'preparation.json')
    (OUTPUT/'statistics').mkdir(exist_ok=True)
    hashes = {}
    for strike in sorted({row['strike'] for row in cycles}):
        name = f'K{strike}-u1.csv.gz'
        shutil.copyfile(OLD/'statistics'/name, OUTPUT/'statistics'/name)
        hashes[name] = digest(OLD/'statistics'/name)
        assert digest(OUTPUT/'statistics'/name) == hashes[name]
    bills = verify_entries(OUTPUT, cycles, lookup_rules(OUTPUT))
    return bills, hashes


def build_report():
    """旧多份结果不覆盖，提前停机和未平估值与实际已实现净损益分开说明。"""
    assert read(OUTPUT/'execution-plan.json')['state'] == 'completed_and_independently_checked'
    verification = verify_parameters()
    results = []
    for folder, label in [(OLD/'dynamic', '原最多5份'), (OUTPUT/'dynamic', '现最多1份')]:
        result, cycles = summarize(folder, label)
        result['ending_stale'] = read(folder/'capital-summary.json')['ending_stale']
        results.append(result)
    bills, hashes = verify_single_unit(cycles)
    lines = ['# IM2506：限制单份开仓对照', '',
        '2025-03-20—2025-06-18，60个交易日。唯一变更：每次最多5份改为最多1份。1份＝1手期货、2手Call、2手Put。同一标的禁止持仓重叠。', '',
        '150万元全借、3%利息、五档盘口、0.5ms、概率权重1及种子20261201不变。最近5日对边P75推算开仓门槛，开仓锁定退出目标；不定时强平，保留资金风险退出。', '',
        '| 指标 | 原最多5份（实际曾开2份） | 现最多1份 |', '| --- | ---: | ---: |',
        '| 交易状态 | '+' | '.join('提前停止，后续仅估值' if row['stopped'] else '完整区间运行' for row in results)+' |',
        '| 期末估值陈旧/不可执行 | '+' | '.join('是，浮动仅参考' if row['ending_stale'] else '否' for row in results)+' |']
    for label, key, pattern in FIELDS:
        values = ['无已平' if row[key] is None else format(row[key], pattern) for row in results]
        lines.append('| '+label+' | '+' | '.join(values)+' |')
    lines += ['', '原多份组在4月7日14:28:02.400因风险退出未完成而停止交易；此后仅估值计息。该组期末浮动不能视作可实际成交的收益。单份组沿同样风险规则执行，不做人工重启或事后补单。', '',
              '两组均对整笔150万元按完整自然时间计息；减少资金占用不减少固定贷款利息。撮合为未经实盘校准的概率模型，本报告不是实盘收益保证。']
    lines += waiting_notes(OUTPUT, bills) + bill_lines(bills)
    save_report(OUTPUT, lines, [('单份完整交易及资金报告', 'dynamic/report.html'),
        ('原多份完整报告', '../rolling-opposite-cross-period/IM2506/dynamic/report.html')], 'IM2506单份开仓对照')
    verification.update(cycles_checked=len(cycles), statistics_sha256=hashes)
    payload = dict(results=results, entry_bills=bills, verification=verification)
    (OUTPUT/'comparison.json').write_bytes((json.dumps(payload,ensure_ascii=False,indent=2)+'\n').encode())
    print(json.dumps(results, ensure_ascii=True))


if __name__ == '__main__':
    build_report()
