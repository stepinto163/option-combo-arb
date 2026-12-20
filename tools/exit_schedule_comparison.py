"""比较原固定平仓与恢复分时/定时退出：净收益、持仓周转及资金占用。"""
import argparse
from collections import Counter, defaultdict
import csv
import datetime as dt
import gzip
import hashlib
import html
import json
import math
import os
from pathlib import Path
import statistics


def read(path):
    return json.loads(path.read_text(encoding='utf-8'))


def digest(path):
    result = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024*1024), b''):
            result.update(chunk)
    return result.hexdigest()


def records(path):
    """资金明细逐行读取；支持已无损归档的CSV，不把全部行情读入内存。"""
    opener = path.open if path.exists() else lambda **kwargs: gzip.open(str(path)+'.gz', mode='rt', **kwargs)
    with opener(encoding='utf-8-sig', newline='') as stream:
        yield from csv.DictReader(stream)


def source_path(value):
    if value.startswith('/mnt/') and os.name == 'nt':
        return Path(value[5].upper()+':/'+value[7:])
    return Path(value)


def timestamp(day, time):
    return dt.datetime.fromisoformat(day+'T'+time).replace(tzinfo=dt.timezone.utc).timestamp()


def trading_overlap(start, end):
    """只计相邻同交易日快照覆盖的连续交易时段，不跨夜外推陈旧资金估值。"""
    midnight = math.floor(start/86400)*86400
    return sum(max(0, min(end, midnight+stop)-max(start, midnight+begin))
               for begin, stop in [(34200, 41400), (46800, 54000)])


def capital_statistics(folder):
    """占用率与原引擎一致为(保证金+冻结)/现金权益；均值按时间而非事件数加权。"""
    previous = None
    seconds = weighted_ratio = weighted_used = 0.0
    peak = drawdown = 0.0
    for row in records(folder/'capital.csv'):
        equity = float(row['equity_cents'])
        peak = max(peak, equity)
        drawdown = max(drawdown, peak-equity)
        if previous is not None and previous['day'] == row['day']:
            elapsed = trading_overlap(float(previous['calendar_seconds']), float(row['calendar_seconds']))
            collateral = float(previous['collateral_cents'])
            if collateral <= 0:
                raise ValueError('现金权益非正，不能将资金占用率当作正常比例比较')
            used = float(previous['margin_cents']) + float(previous['frozen_cents'])
            seconds += elapsed
            weighted_ratio += elapsed*used/collateral
            weighted_used += elapsed*used/100
        previous = row
    return dict(time_weighted_utilization=weighted_ratio/seconds if seconds else None,
                time_weighted_used_yuan=weighted_used/seconds if seconds else None,
                observed_trading_hours=seconds/3600, max_drawdown_yuan=drawdown/100)


def occupied_fraction(cycles, capital):
    """合并持仓/在途周期区间，避免多组合重叠时重复计算时间；末仓截至样本末。"""
    start, end = capital['start_calendar_seconds'], capital['end_calendar_seconds']
    intervals = []
    for row in cycles:
        opened = timestamp(row['open_day'], row['open_time'])
        closed = timestamp(row['close_day'], row['close_time']) if row['flat_verified']=='1' else end
        intervals.append((max(start,opened), min(end,closed)))
    total = 0
    last_end = start
    for opened, closed in sorted(intervals):
        total += max(0, closed-max(opened,last_end))
        last_end = max(last_end,closed)
    return total/(end-start)


def summarize(folder, name):
    """完整建仓周期与撤回分开；不含浮动和含浮动净损益同时保留。"""
    metadata = read(folder/'run-metadata.json')
    if metadata['state'] != 'completed_and_independently_checked':
        raise ValueError('回测未完成独立核验')
    engine, capital = read(folder/'engine-summary.json'), read(folder/'capital-summary.json')
    cycles = list(records(folder/'cycles.csv'))
    completed = [row for row in cycles if row['flat_verified']=='1' and row['reached_holding']=='1']
    durations = [(timestamp(row['close_day'],row['close_time'])-timestamp(row['open_day'],row['open_time']))/3600 for row in completed]
    net = (engine['realized_gross_cents']-capital['fee_cents']-capital['interest_cents'])/100
    days = len({row['day'] for row in metadata['inputs']})
    reasons = defaultdict(lambda: dict(cycles=0,gross_yuan=0,fees_yuan=0))
    for row in cycles:
        item = reasons[row['exit_reason'] or 'unclosed']
        item['cycles'] += 1
        item['gross_yuan'] += int(row['realized_gross_cents'])/100
        item['fees_yuan'] += int(row['fee_cents'])/100
    result = dict(name=name, report=str(folder.resolve()), trading_days=days, attempts=len(cycles),
        closed=sum(row['flat_verified']=='1' for row in cycles), completed=len(completed),
        same_day_completed=sum(row['open_day']==row['close_day'] for row in completed),
        completed_units=sum(int(row['units']) for row in completed), cycles_per_day=len(completed)/days,
        mean_hours=statistics.mean(durations) if durations else None,
        median_hours=statistics.median(durations) if durations else None, max_hours=max(durations) if durations else None,
        occupied_fraction=occupied_fraction(cycles,capital), gross_yuan=engine['realized_gross_cents']/100,
        fees_yuan=capital['fee_cents']/100, interest_yuan=capital['interest_cents']/100,
        net_realized_yuan=net, net_equity_yuan=capital['net_pnl_cents']/100,
        unrealized_yuan=capital['net_pnl_cents']/100-net, active=engine['active'],
        maximum_utilization=capital['maximum_utilization'], maximum_stress_utilization=capital['maximum_stress_utilization'],
        minimum_available_yuan=capital['minimum_available_cents']/100, risk_exits=capital['risk_exit_triggers'],
        margin_call_frames=capital['margin_call_frames'], stopped=engine['execution_stopped'], reasons=dict(reasons))
    result.update(capital_statistics(folder))
    return result, cycles


def verify_parameters(baseline, restored, exit_mode='scheduled'):
    """逐项比较执行参数及全部3599份行情哈希，只有4个退出阈值与模式允许变化。"""
    original, changed = read(baseline/'run-metadata.json'), read(restored/'run-metadata.json')
    keys = ['start','end','capital_policy','backtest_policy','model','seed','shared_fraction','max_bridge_gap_ms',
            'quote_depth','latency_ms','loss_weight','market_universe','future_fee_cents','option_fee_cents']
    for key in keys:
        if original[key] != changed[key]:
            raise ValueError(f'非退出参数发生变化：{key}')
    expected = dict(original['strategy_policy'],exit_threshold_points=-.5,exit_1030_points=-1,
                    exit_1330_points=-1.5,exit_1430_points=-2)
    assert changed['strategy_policy']==expected and changed['exit_mode']==exit_mode
    assert not changed.get('entry_filter_sha256') and changed.get('depth_retained_percent',100)==100
    identity = lambda value: [(row['day'],row['symbol'],row['sha256']) for row in value['inputs']]
    assert identity(original)==identity(changed)
    return changed


def verify_schedule(folder, metadata, cycles):
    """检查实际决策的阶段阈值与定时退出时刻；第二天按交易日而不是自然日计。"""
    days = sorted({row['day'] for row in metadata['inputs']})
    day_index = {day:index for index,day in enumerate(days)}
    owners = {row['session']:row for row in cycles}
    forced_enabled = metadata['exit_mode'] == 'scheduled'
    thresholds = Counter()
    scheduled = set()
    stage_changes = Counter()
    for row in records(folder/'decisions.csv'):
        owner = owners.get(row['session'])
        if owner is None:
            continue
        age = day_index[row['day']]-day_index[owner['open_day']]
        clock = row['time'][:8]
        if row['reason']=='schedule':
            assert forced_enabled and age>=1 and clock>='14:50:00',row
            scheduled.add(row['session'])
        if row['kind']=='5' or (row['kind']=='1' and row['issue']=='valid'):
            expected = -.5
            stage = 'morning'
            if age >= 1:
                for boundary, value in [('10:30:00', -1), ('13:30:00', -1.5), ('14:30:00', -2)]:
                    if clock >= boundary:
                        expected = value
                        stage = boundary
            assert float(row['threshold_points']) == expected, row
            if row['kind'] == '5':
                stage_changes[stage] += 1
            else:
                thresholds[str(expected)] += 1
    for cycle in cycles:
        if cycle['exit_reason']=='schedule':
            assert cycle['session'] in scheduled
        if forced_enabled and cycle['flat_verified']=='1':
            assert day_index[cycle['close_day']]-day_index[cycle['open_day']]<=1,cycle
    return dict(valid_exit_checks=dict(thresholds),scheduled_cycles=len(scheduled), stage_changes=dict(stage_changes))


def render(output, results, cycle_sets, baseline):
    """从核验结果生成简明对照和逐笔退出明细；不把更快周转直接称为盈利改善。"""
    labels = [result_label(row['name']) for row in results]
    fields=[('完整建仓后归零周期','completed',',.0f'),('其中当日归零','same_day_completed',',.0f'),
        ('完整归零组合份数','completed_units',',.0f'),('每交易日完整周转次数','cycles_per_day','.3f'),
        ('已实现毛损益（元）','gross_yuan',',.2f'),('手续费（元）','fees_yuan',',.2f'),
        ('全账户借款利息（元）','interest_yuan',',.2f'),('扣费扣息净损益，不含浮动（元）','net_realized_yuan',',.2f'),
        ('期末浮动损益（元）','unrealized_yuan',',.2f'),('含浮动账户净损益（元）','net_equity_yuan',',.2f'),
        ('期末活动组合','active','d'),('完整归零周期平均时长（小时）','mean_hours','.2f'),
        ('完整归零周期时长中位（小时）','median_hours','.2f'),('最长完整归零周期（小时）','max_hours','.2f'),
        ('持仓或在途的自然时间占比','occupied_fraction','.2%'),
        ('交易时段时间加权资金占用率','time_weighted_utilization','.2%'),
        ('交易时段时间加权保证金及冻结（元）','time_weighted_used_yuan',',.2f'),
        ('最高实际占用率','maximum_utilization','.2%'),('最高压力占用率','maximum_stress_utilization','.2%'),
        ('最低可用资金（元）','minimum_available_yuan',',.2f'),('记录快照最大回撤（元）','max_drawdown_yuan',',.2f'),
        ('资金风险退出次数','risk_exits','d'),('资金缺口快照数','margin_call_frames','d')]
    lines=['# IM2512平仓规则与资金周转对照','','2025-09-16—2025-12-15，59交易日；150万元全借入、年息3%、开7/补3、五档、0.5ms、权重1、种子20261201。',
        '', '两组分时阈值均为第一天−0.5，第二天起每天10:30前−0.5，随后−1、−1.5、14:30后−2。强退组第二个交易日14:50起按盘口退出、14:55未完成则异常停止；仅放宽组取消这两个定时时点，第三天及以后每天重新从−0.5放宽。各组均保留资金和异常风控，没有修改开仓、补腿、撮合参数或默认策略。',
        '', '这里恢复的是原文−0.5至−2分时阈值，并非在原−4基础上继续放宽；与固定−4相比，各时段价格要求都更严格。',
        '', '| 指标 | '+' | '.join(labels)+' |','| --- |' + ' ---: |' * len(labels)]
    for label,key,pattern in fields:
        values=['无样本' if row[key] is None else format(0 if abs(row[key])<.000001 else row[key],pattern) for row in results]
        lines.append('| '+label+' | '+' | '.join(values)+' |')
    difference=results[-1]['net_equity_yuan']-results[0]['net_equity_yuan']
    lines += ['',f'最后一列相对原规则账户净结果变化：{difference:+,.2f}元。各组执行提前停止状态：{[row["stopped"] for row in results]}。',
        '', '整笔借款在相同完整观察期间计息；更早平仓不会自动减少贷款利息。资金占用率=(保证金+冻结)/现金权益，不包括借款本金重复扣减；时间加权均值只覆盖相邻同交易日资金快照的连续交易时段，不跨夜外推。',
        '', '持仓时长从开仓发起至归零，包含跨夜、周末和节假日；表中时长仅统计完整建仓后归零周期，撤回不混入。第二个交易日可能间隔多个自然日。快照回撤包含指示估值，不是已成交损失。',
        '', '本轮是已见历史样本的固定规则对照，未按结果继续调参；概率撮合未实盘校准。原组复用与当前二进制一致、报单/成交/概率/周期逐字节相同的已核验控制结果。',
        '', '## 按退出原因分解（未分摊账户利息）','', '| 组别 | 退出原因 | 周期数 | 毛损益（元） | 手续费（元） |','| --- | --- | ---: | ---: | ---: |']
    for label,result in zip(labels,results):
        for reason,item in result['reasons'].items():
            lines.append(f"| {label} | {exit_label(reason)} | {item['cycles']} | {item['gross_yuan']:,.2f} | {item['fees_yuan']:,.2f} |")
    lines += interpretation_lines(results, cycle_sets)
    lines += event_lines(labels,cycle_sets)
    links = [(label + '完整报告', Path(os.path.relpath(Path(row['report']) / 'report.html', output)).as_posix())
             for label, row in zip(labels, results)]
    lines += ['', ' · '.join(f'[{label}]({path})' for label,path in links),'']
    (output/'report.md').write_bytes(('\n'.join(lines)).encode())
    render_html(output,lines,links)


def result_label(name):
    return {'baseline': '原固定−4、无定时退出', 'restored': '分时放宽＋次日强退',
            'relaxed': '仅分时放宽、不定时强退'}[name]


def interpretation_lines(results, cycle_sets):
    """退出原因、资金口径和残留持仓分开解释，不把平仓数当作利润。"""
    old = results[0]
    lines = []
    for new, cycles in zip(results[1:], cycle_sets[1:]):
        forced = new['reasons'].get('schedule', dict(cycles=0, gross_yuan=0))
        spread = new['reasons'].get('spread', dict(cycles=0, gross_yuan=0))
        lines += ['', f"{result_label(new['name'])}：{new['completed']}次完整归零，{forced['cycles']}次定时退出毛损益{forced['gross_yuan']:+,.2f}元，{spread['cycles']}次价差退出毛损益{spread['gross_yuan']:+,.2f}元；期末活动组合{new['active']}组。",
            '', f"相对原规则，完整周转次数变化{new['completed']/old['completed']-1:+.1%}，交易时段平均资金占用率从{old['time_weighted_utilization']:.2%}变为{new['time_weighted_utilization']:.2%}；自然时间持仓或在途占比从{old['occupied_fraction']:.2%}变为{new['occupied_fraction']:.2%}。二者统计时段不同，平仓后再开仓仍会占用资金。"]
    lines += ['', '强退组与原组同时改变分时价格要求和定时时限，不能把两组结果差异全部归因于单独一个参数。仅放宽组与强退组的直接差别是取消定时强退。第二个交易日不等于第二个自然日；9月30日的下一交易日是10月9日。']
    return lines


def exit_label(reason):
    return {'schedule': '次交易日14:50定时退出', 'spread': '反向价差达标'}.get(reason, reason)


def event_lines(labels,cycle_sets):
    lines=['','## 全部开平仓周期','', '| 组别 | 周期 | K / 方向 / 份数 | 开仓 | 平仓 | 原因 | 毛损益 | 手续费 | 归零 |',
           '| --- | ---: | --- | --- | --- | --- | ---: | ---: | --- |']
    for label,cycles in zip(labels,cycle_sets):
        for row in cycles:
            direction='卖合成＋买期货' if row['direction']=='sell_synthetic' else '买合成＋卖期货'
            closed=row['close_day']+' '+row['close_time'] if row['flat_verified']=='1' else '期末未归零'
            lines.append(f"| {label} | {row['session']} | {row['strike']} / {direction} / {row['units']} | {row['open_day']} {row['open_time']} | {closed} | {exit_label(row['exit_reason'])} | {int(row['realized_gross_cents'])/100:,.2f} | {int(row['fee_cents'])/100:,.2f} | {row['flat_verified']} |")
    return lines


def render_html(output,lines,links):
    blocks=[]
    table=False
    for line in lines:
        if line.startswith('| ---'):
            continue
        if line.startswith('|'):
            if not table:
                blocks.append('<div class="scroll"><table>')
                table=True
            blocks.append('<tr>'+''.join('<td>'+html.escape(cell.strip())+'</td>' for cell in line.strip('|').split('|'))+'</tr>')
            continue
        if table:
            blocks.append('</table></div>')
            table=False
        if line.startswith('# '):
            blocks.append('<h1>'+html.escape(line[2:])+'</h1>')
        elif line.startswith('## '):
            blocks.append('<h2>'+html.escape(line[3:])+'</h2>')
        elif line and not line.startswith('['):
            blocks.append('<p>'+html.escape(line)+'</p>')
    if table:
        blocks.append('</table></div>')
    blocks.append('<p>'+' · '.join(f'<a href="{html.escape(path)}">{html.escape(label)}</a>' for label,path in links)+'</p>')
    style='body{max-width:1250px;margin:32px auto;padding:0 18px;font:16px/1.7 system-ui;color:#182638}h1{font-size:26px}.scroll{overflow:auto}table{border-collapse:collapse;width:100%}td{padding:9px 12px;border:1px solid #d9dfe5;white-space:nowrap}tr:first-child{background:#182638;color:white}a{color:#00549e}p{overflow-wrap:anywhere}'
    (output/'report.html').write_bytes(('<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>IM2512退出规则对照</title><style>'+style+'</style>'+''.join(blocks)+'</html>').encode())


def build(output, relaxed=None):
    plan=read(output/'experiment-plan.json')
    assert plan['state']=='replay_completed_and_independently_checked'
    baseline=source_path(plan['baseline'])
    restored=output/'restored'
    metadata=verify_parameters(baseline,restored)
    original,original_cycles=summarize(baseline,'baseline')
    changed,changed_cycles=summarize(restored,'restored')
    audit = verify_schedule(restored, metadata, changed_cycles)
    results = [original, changed]
    cycle_sets = [original_cycles, changed_cycles]
    evidence_folders = [('baseline', baseline), ('restored', restored)]
    if relaxed is not None:
        relaxed_plan = read(relaxed / 'experiment-plan.json')
        assert relaxed_plan['state'] == 'replay_completed_and_independently_checked'
        folder = relaxed / 'restored'
        relaxed_metadata = verify_parameters(baseline, folder, 'spread-only')
        relaxed_result, relaxed_cycles = summarize(folder, 'relaxed')
        audit['relaxed'] = verify_schedule(folder, relaxed_metadata, relaxed_cycles)
        results.append(relaxed_result)
        cycle_sets.append(relaxed_cycles)
        evidence_folders.append(('relaxed', folder))
    result=dict(results=results,schedule_audit=audit,
                comparator_sha256=digest(Path(__file__)),
                evidence={name:{file:digest(folder/file) for file in ['run-metadata.json','engine-summary.json','capital-summary.json','performance-metrics.json','cycles.csv','decisions.csv','capital-verification.json']} for name,folder in evidence_folders})
    (output/'comparison.json').write_bytes((json.dumps(result,ensure_ascii=False,indent=2)+'\n').encode())
    render(output, results, cycle_sets, baseline)
    print(json.dumps({'results':result['results'],'schedule_audit':audit},ensure_ascii=True),flush=True)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output',type=Path)
    parser.add_argument('--relaxed', type=Path)
    args = parser.parse_args()
    build(args.output, args.relaxed)
