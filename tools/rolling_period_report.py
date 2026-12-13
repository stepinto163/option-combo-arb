"""跨合约复用同一动态算法的单段与汇总报告，不汇总为连续账户净值。"""
import argparse
import json
import os
from pathlib import Path

from exit_schedule_comparison import summarize, render_html, read, digest
from rolling_opposite_report import verify_controls, verify_entries, lookup_rules, bill_lines, waiting_notes

FIELDS = [
    ('扣费扣息已实现净损益（元）', 'net_realized_yuan', ',.2f'),
    ('期末浮动损益（元）', 'unrealized_yuan', ',.2f'),
    ('含浮动账户净损益（元）', 'net_equity_yuan', ',.2f'),
    ('毛损益（元）', 'gross_yuan', ',.2f'),
    ('手续费（元）', 'fees_yuan', ',.2f'),
    ('整笔借款利息（元）', 'interest_yuan', ',.2f'),
    ('开仓尝试', 'attempts', 'd'),
    ('完整建齐后归零次数', 'completed', 'd'),
    ('其中当日归零', 'same_day_completed', 'd'),
    ('已平完整周期平均自然小时', 'mean_hours', '.2f'),
    ('已平完整周期中位自然小时', 'median_hours', '.2f'),
    ('已平完整周期最长自然小时', 'max_hours', '.2f'),
    ('期末活动组合', 'active', 'd'),
    ('交易时段时间加权资金占用率', 'time_weighted_utilization', '.2%'),
    ('自然时间持仓或在途占比', 'occupied_fraction', '.2%'),
    ('账户权益最大回撤（元）', 'max_drawdown_yuan', ',.2f'),
    ('最高实际资金占用率', 'maximum_utilization', '.2%'),
    ('最高压力资金占用率', 'maximum_stress_utilization', '.2%'),
    ('最低可用资金（元）', 'minimum_available_yuan', ',.2f'),
    ('资金风险退出次数', 'risk_exits', 'd')]


def save_report(output, lines, links, title):
    """正文和本地链接共用原模板；不引入外部行情、图片或脚本依赖。"""
    lines += ['', ' · '.join(f'[{label}]({path})' for label, path in links), '']
    (output/'report.md').write_bytes(('\n'.join(lines)).encode())
    render_html(output, lines, links)
    path = output/'report.html'
    path.write_bytes(path.read_bytes().replace('IM2512退出规则对照'.encode(), title.encode()))


def build_period(output):
    """只在完整执行和独立核验通过后生成比较，旧结果不覆盖。"""
    assert read(output/'execution-plan.json')['state'] == 'completed_and_independently_checked'
    verify_controls(output)
    results = []
    for name in ['baseline', 'dynamic']:
        result, cycles = summarize(output/name, name)
        result['ending_stale'] = read(output/name/'capital-summary.json')['ending_stale']
        engine = read(output/name/'engine-summary.json')
        result['execution_stop'] = {key:engine[key] for key in ['execution_stopped','stop_reason','stop_day','stop_time']}
        results.append(result)
    bills = verify_entries(output, cycles, lookup_rules(output))
    metadata = read(output/'dynamic/run-metadata.json')
    universe = metadata['market_universe']
    title = universe['future_symbol']+'：固定规则与滚动对边目标'
    lines = ['# '+title, '',
        f"{metadata['start']}—{metadata['end']}，{results[0]['trading_days']}交易日；150万元全借、3%年息、五档、0.5ms、权重1、种子20261201。", '',
        '动态组沿用5交易日/P75/600有效分钟/1自然日利息预算/0.5点执行缓冲/1点净目标，每分钟更新，新仓锁定退出。前5日观察；固定组从首日运行，观察期本身也影响机会。两组均不定时强平，保留资金与异常处置。', '',
        '| 指标 | 固定开7/平−4 | 动态开仓/逐笔锁定退出 |', '| --- | ---: | ---: |',
        '| 交易执行状态 | '+' | '.join('提前停止，后续仅估值' if row['stopped'] else '完整区间运行' for row in results)+' |',
        '| 期末估值陈旧或不可执行 | '+' | '.join('是，浮动仅供参考' if row['ending_stale'] else '否' for row in results)+' |']
    for label, key, pattern in FIELDS:
        values = ['无已平样本' if row[key] is None else format(0 if abs(row[key])<1e-8 else row[key], pattern) for row in results]
        lines.append('| '+label+' | '+' | '.join(values)+' |')
    lines += execution_notes(results)
    lines += ['', '本段独立账户，段末未平单列，不模拟到期结算或与其他合约连续换月。固定组与原交易和资金记录逐字节核对；参数未按本段结果调整。资金占用降低不减少固定借款利息。历史目标可能长期不可达，概率撮合未实盘校准。']
    lines += waiting_notes(output, bills)
    lines += bill_lines(bills)
    links = [('固定组完整报告', 'baseline/report.html'), ('动态组完整报告', 'dynamic/report.html')]
    save_report(output, lines, links, title)
    evidence = {name:{file:digest(output/name/file) for file in ['run-metadata.json','cycles.csv','capital-summary.json']} for name in ['baseline','dynamic']}
    payload = dict(results=results, entry_bills=bills, evidence=evidence, source_sha256=digest(Path(__file__)))
    (output/'comparison.json').write_bytes((json.dumps(payload,ensure_ascii=False,indent=2)+'\n').encode())
    print(json.dumps({key:results[-1][key] for key in ['net_realized_yuan','net_equity_yuan','completed','active']},ensure_ascii=True))


def execution_notes(results):
    """完成数据扫描不等于完成策略执行；停止后持仓估值不能冒充恢复交易。"""
    lines = []
    for label, result in zip(['固定组','动态组'],results):
        stop = result['execution_stop']
        if stop['execution_stopped']:
            lines += ['', f"**{label}在{stop['stop_day']} {stop['stop_time']}停止交易（{stop['stop_reason']}）。后续日期仅扫描行情、估值与计息，没有恢复报单。该列不是完整区间正常交易结果，未平持仓和浮动估值保留，不能当作已实现收益或保证能成交退出。**"]
    return lines


def latest_overview_result(root, name, original):
    """汇总入口显式登记后续重跑，必须有匹配核验证据，旧分段结果不覆盖。"""
    manifest = root/'overview-latest-runs.json'
    entries = read(manifest) if manifest.exists() else {}
    if name not in entries:
        return original, '', name+'/report.html'
    entry = entries[name]
    comparison = root/entry['comparison']
    folder = comparison.parent
    verification = read(folder/'comparison-verification.json')
    assert verification['comparison_sha256'] == digest(comparison)
    assert verification['report_sha256'] == digest(folder/'report.html')
    assert read(folder/'execution-plan.json')['state'] == 'completed_and_independently_checked'
    metadata = read(folder/'dynamic/run-metadata.json')
    assert metadata['capital_policy']['max_batch_units'] == entry['units']
    result = read(comparison)['results'][-1]
    return result, f"（{entry['units']}份，{entry['label']}）", entry['report']


def build_overview(root):
    """逐段完成即更新汇总；未完成不写零收益，也不把独立账户相加成年化。"""
    plan = read(root/'batch-plan.json')
    lines = ['# 滚动对边策略：跨区间验证', '',
        '首次按同一组参数顺序测试；下表展示各段最新已核验结果。2026-12-13更新：IM2506动态组改为最多1份，其余区间及固定组仍为原最多5份配置，尚未单份重跑；因此本表不是所有组参数完全相同的对照。各段独立150万元全借账户、3%年息；不定时强平，不拼接连续换月净值。IM2512作为已见研究样本单列。', '',
        '| 合约 / 日期 | 状态 | 固定账户净额（元） | 动态已实现净额（元） | 动态浮动（元） | 动态账户净额（元） |',
        '| --- | --- | ---: | ---: | ---: | ---: |']
    links = []
    turnover = []
    updates = []
    for case in plan['cases']:
        output = root/case['name']
        label = case['name']+' '+case['start']+'—'+case['end']
        if case['state'] != 'completed_and_checked':
            lines.append('| '+label+' | '+case['state']+' | — | — | — | — |')
            continue
        old, new = read(output/'comparison.json')['results']
        new, suffix, report_link = latest_overview_result(root, case['name'], new)
        label += suffix
        status = '提前停止†' if new['stopped'] else '完整运行'
        fixed_net = f"{old['net_equity_yuan']:,.2f}"+('*' if old.get('ending_stale') else '')
        dynamic_net = f"{new['net_equity_yuan']:,.2f}"+('*' if new.get('ending_stale') else '')
        lines.append(f"| {label} | {status} | {fixed_net} | {new['net_realized_yuan']:,.2f} | {new['unrealized_yuan']:,.2f} | {dynamic_net} |")
        turnover.append((case['name']+suffix,old,new))
        links.append((case['name']+suffix+'对照及全部开平仓', report_link))
        if suffix:
            links.append((case['name']+'原多份历史报告', case['name']+'/report.html'))
            previous = read(output/'comparison.json')['results'][-1]
            updates.append(f"{case['name']}原多份动态组已实现净{previous['net_realized_yuan']:,.2f}元、期末{previous['active']}组未平，历史结果保留在原报告。最新{suffix}完成{new['completed']}次归零、{new['same_day_completed']}次当日完成，期末{new['active']}组未平；最大账户权益回撤{new['max_drawdown_yuan']:,.2f}元。")
    lines += turnover_lines(turnover)
    lines += ['', *updates]
    lines += ['', '† 策略提前停止的区间只保留扫描、估值和计息，不能当完整正常交易结果。* 该账户期末估值陈旧或不可执行，含浮动净额仅供参考，详细状态见分段报告。', '', '已完成的IM2512（2025-09-16—12-15）：固定账户净−791.77元，动态已实现净14,480.21元，浮动−880元，账户净13,600.21元；19→22次完整周转，期末1组未平。该段用于形成方案，不当作新检验结果。', '',
        '表内“策略提前停止”表示只完成数据扫描和记录核验，停止之后没有继续正常交易，不可与完整执行区间直接排名。陈旧/不可执行期末盘口对应浮动仅为参考估值。所有净额均扣完整自然时间的固定贷款利息。平均等待只统计已平完整组合，未平年龄见分段报告。短区间也先观察5日，不能将不同长度区间直接按利润高低排序。除明确标注的IM2506份数上限外，原算法参数未变；所有区间此前已被观察，仍非严格未见样本；概率撮合未校准。']
    links += [('IM2512已有研究报告', '../2025-IM2512-rolling-opposite-study/report.html'), ('策略逻辑说明', '../../design/rolling-opposite-strategy.md')]
    save_report(root, lines, links, '滚动对边策略跨区间验证')


def turnover_lines(items):
    """收益和周转分表，避免横向长表把未平仓与等待时间藏在屏幕之外。"""
    lines = ['', '## 周转与资金占用（固定 → 动态）', '',
        '| 合约 | 完整周转 | 其中当日 | 已平平均小时 | 时间加权资金占用率 | 期末活动组合 |',
        '| --- | ---: | ---: | ---: | ---: | ---: |']
    for name, old, new in items:
        hours = lambda value: '无已平' if value is None else f'{value:.2f}'
        lines.append(f"| {name} | {old['completed']}→{new['completed']} | {old['same_day_completed']}→{new['same_day_completed']} | {hours(old['mean_hours'])}→{hours(new['mean_hours'])} | {old['time_weighted_utilization']:.2%}→{new['time_weighted_utilization']:.2%} | {old['active']}→{new['active']} |")
    return lines


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--overview', action='store_true')
    args = parser.parse_args()
    (build_overview if args.overview else build_period)(args.output)
