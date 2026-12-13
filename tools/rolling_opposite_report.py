"""滚动对边实验的账户比较、逐笔经济目标与实际退出证据；不重跑或改写交易。"""
import argparse
import bisect
from collections import defaultdict
import csv
import json
import os
from pathlib import Path

import numpy as np
import pandas as pd

from exit_schedule_comparison import summarize, render_html, records, read, digest, timestamp
from prepare_rolling_opposite import MINUTES

LABELS = ['原开7/平−4', '同样先观察5日、开7/平−4', '前次开7/分时平仓、不强退', '滚动对边开仓/锁定目标、不强退']


def lookup_rules(output):
    """按实际行权价、份数和方向定位，分钟目标不能跨日回退到旧规则。"""
    groups = defaultdict(list)
    for row in records(output/'rolling-filter.csv'):
        assert (int(row['history_day']), int(row['history_second'])) < (int(row['day']), int(row['second']))
        key = (row['day'], row['strike'], row['units'], row['direction'])
        groups[key].append(row)
    for values in groups.values():
        assert [int(row['second']) for row in values] == sorted({int(row['second']) for row in values})
    return groups


def clock_seconds(value):
    hour, minute, second = value.split(':')
    return int(hour)*3600 + int(minute)*60 + float(second)


def check_economic_rule(row, frame, settings, capital):
    """从该时点以前的分钟切片独立用NumPy复算，不调用生成器滚动实现。"""
    if 'positions' not in frame.attrs:
        frame.attrs['positions'] = {(int(day), int(second)): index for index, (day, second)
                                    in enumerate(zip(frame['day'], frame['second']))}
        frame.attrs['arrays'] = {key: frame[key].to_numpy() for key in ['line1', 'line2', 'future_high', 'day', 'second']}
    position = frame.attrs['positions'][int(row['day']), int(row['second'])]
    width = settings['window_trading_days'] * len(MINUTES)
    begin = max(0, position-width)
    values = frame.attrs['arrays'][f"line{2-int(row['direction'])}"][begin:position]
    prices = frame.attrs['arrays']['future_high'][begin:position]
    values = values[np.isfinite(values)]
    prices = prices[np.isfinite(prices)]
    eligible = position >= width and min(len(values), len(prices)) >= settings['minimum_valid_minutes']
    assert bool(int(row['allowed'])) == eligible
    if not eligible:
        return None
    units = int(row['units'])
    target = np.floor((np.quantile(values, settings['exit_quantile'])+1e-9)*10)/10
    rate = capital['future_fee_rate'] + max(capital['future_fee_rate'], capital['future_close_today_rate'])
    fees = max(prices)*200*units*rate + 8*units*capital['option_fee_cents']/100
    interest = capital['borrowed_cents']/100*(capital['annual_rate']+capital['funding_spread_bps']/10000)
    interest *= settings['funding_budget_natural_days']/capital['day_basis']
    opening = np.ceil(((fees+interest)/(200*units) + settings['execution_buffer_points']
                  + settings['net_target_points'] - target - 1e-9)*10)/10
    assert abs(target-float(row['exit_points'])) < 1e-8
    assert abs(opening-float(row['min_open_points'])) < 1e-8
    return dict(target=float(target), minimum_open=float(opening), fees_yuan=float(fees),
        funding_budget_yuan=interest, valid_minutes=len(values), history_start_day=int(frame.attrs['arrays']['day'][begin]),
        history_start_second=int(frame.attrs['arrays']['second'][begin]), history_end_day=int(frame.attrs['arrays']['day'][position-1]),
        history_end_second=int(frame.attrs['arrays']['second'][position-1]))


def verify_entries(output, cycles, groups):
    """验证实际下单取到的历史规则、每笔锁定目标与所有真实价差退出。"""
    settings = read(output/'preparation.json')['settings']
    metadata = read(output/'dynamic/run-metadata.json')
    capital = metadata['capital_policy']
    decisions = list(records(output/'dynamic/decisions.csv'))
    frames = {}
    bills = []
    for cycle in cycles:
        direction = '0' if cycle['direction']=='sell_synthetic' else '1'
        rules = groups[cycle['open_day'], cycle['strike'], cycle['units'], direction]
        index = bisect.bisect_right([int(row['second']) for row in rules], clock_seconds(cycle['open_time']))-1
        assert index >= 0
        rule = rules[index]
        key = (cycle['strike'], cycle['units'])
        if key not in frames:
            frames[key] = pd.read_csv(output/'statistics'/f'K{key[0]}-u{key[1]}.csv.gz')
        bill = check_economic_rule(rule, frames[key], settings, capital)
        assert bill is not None
        assert float(cycle['entry_line']) >= bill['minimum_open']-1e-8
        evidence = [row for row in decisions if row['session']==cycle['session']]
        opening = [row for row in evidence if row['kind']=='0' and row['direction']==cycle['direction'] and row['issue']=='valid']
        assert opening and float(opening[0]['threshold_points']) == bill['minimum_open']
        locked = [row for row in evidence if row['kind']=='5']
        assert len(locked)==1 and float(locked[0]['threshold_points'])==bill['target']
        assert locked[0]['day']==cycle['open_day'] and locked[0]['time']==cycle['open_time']
        for row in evidence:
            assert row['reason']!='schedule'
            if row['kind']=='1':
                assert float(row['threshold_points'])==bill['target']
                if row['issue']=='valid':
                    assert float(row['line_points']) >= bill['target']-1e-8
        predicted = (float(cycle['entry_line'])+bill['target'])*200*int(cycle['units'])
        bill.update(cycle, estimated_gross_yuan=predicted,
                    estimated_net_before_execution_buffer=predicted-bill['fees_yuan']-bill['funding_budget_yuan'])
        bills.append(bill)
    return bills


def verify_controls(output):
    """只有动态规则允许变化，其余资金、模型、行情与退出模式全部比对。"""
    baseline = read(output/'baseline/run-metadata.json')
    dynamic = read(output/'dynamic/run-metadata.json')
    for key in ['start', 'end', 'capital_policy', 'backtest_policy', 'model', 'seed', 'shared_fraction',
                'max_bridge_gap_ms', 'quote_depth', 'market_universe', 'exit_mode', 'binary_sha256']:
        assert baseline[key]==dynamic[key], key
    assert dynamic['dynamic_entry_exit'] and dynamic['exit_mode']=='spread-only'
    assert baseline['strategy_policy']['repair_threshold_points']==dynamic['strategy_policy']['repair_threshold_points']
    identity = lambda data: [(row['day'],row['symbol'],row['sha256']) for row in data['inputs']]
    assert identity(baseline)==identity(dynamic)
    assert digest(output/'dynamic/entry-filter.csv')==read(output/'preparation.json')['rule_sha256']


def render(output, results, bills):
    """净结果、浮动、周转及成本假设并列，不把减少交易等同于盈利改善。"""
    settings = read(output/'preparation.json')['settings']
    fields = [('开仓尝试','attempts',',.0f'), ('完整建齐后归零次数','completed',',.0f'),
        ('当日归零次数','same_day_completed',',.0f'), ('毛损益（元）','gross_yuan',',.2f'),
        ('手续费（元）','fees_yuan',',.2f'), ('整笔借款利息（元）','interest_yuan',',.2f'),
        ('扣费扣息已实现净损益（元）','net_realized_yuan',',.2f'), ('期末浮动损益（元）','unrealized_yuan',',.2f'),
        ('含浮动账户净损益（元）','net_equity_yuan',',.2f'), ('期末活动组合','active','d'),
        ('完整持仓平均自然小时','mean_hours','.2f'), ('完整持仓中位自然小时','median_hours','.2f'),
        ('最长完整持仓自然小时','max_hours','.2f'), ('每交易日完整周转次数','cycles_per_day','.3f'),
        ('交易时段时间加权资金占用率','time_weighted_utilization','.2%'),
        ('自然时间持仓或在途占比','occupied_fraction','.2%'), ('最高实际占用率','maximum_utilization','.2%'),
        ('最高压力占用率','maximum_stress_utilization','.2%'), ('最低可用资金（元）','minimum_available_yuan',',.2f'),
        ('账户权益最大回撤（元）','max_drawdown_yuan',',.2f'),
        ('资金风险退出次数','risk_exits','d')]
    lines = ['# IM2512：滚动对边目标与动态开仓门槛', '',
        '2025-09-16—12-15，59交易日；150万元全部借入，年息3%，五档、0.5ms、权重1、种子20261201。各组均不定时强退，保留资金和异常风险处置。', '',
        f"动态组：最近{settings['window_trading_days']}交易日的已结束分钟中位对边价差P{settings['exit_quantile']*100:g}；每分钟滚动，按行权价、方向及实际1至5份分别计算，前5日只观察，至少{settings['minimum_valid_minutes']}个有效分钟。开仓时锁定该笔退出目标，后续新仓继续更新。", '',
        f"开仓门槛=预计往返手续费点数＋整笔贷款{settings['funding_budget_natural_days']}自然日利息点数＋{settings['execution_buffer_points']}点执行缓冲＋{settings['net_target_points']}点目标净收益−历史对边目标，向上取0.1点。历史对边目标向下取0.1点。", '',
        '| 指标 | '+' | '.join(LABELS)+' |', '| --- |'+' ---: |'*len(results)]
    for label, key, pattern in fields:
        values = ['无已平样本' if row[key] is None else format(0 if abs(row[key])<1e-8 else row[key], pattern) for row in results]
        lines.append('| '+label+' | '+' | '.join(values)+' |')
    lines += ['', '固定组用本轮同二进制完整重跑并与原12份交易/资金文件逐字节一致。观察5日固定组与前次分时组复用已核验报告。前5日观察也计息；不开仓不代表省掉固定贷款利息。', '',
        '统计分钟不包含正在形成的分钟，历史表只能向后查已生效规则；月内、跨月均滚动，不在季度开头一次定完。有效分钟要求沿用100ms三腿配对、1秒新鲜度及相应份数五档量约束。', '',
        '一笔的1天利息是准入预算，不是承诺的持仓期限，也不再次扣入账户；账户利息只按整笔贷款实际自然时间计算。价差已经包含吃盘口价格，不再重复扣买卖价差；执行缓冲另计。资金占用均值沿用(保证金＋冻结)/现金权益，仅对连续交易时间加权。', '',
        '历史分位目标并不保证未来可达。本轮参数事前固定，没有按结果扫描优化；已见历史样本、单一随机种子、概率撮合未实盘校准。默认策略未启用本实验。']
    lines += waiting_notes(output, bills)
    lines += bill_lines(bills)
    links = [(label+'完整报告', Path(os.path.relpath(Path(row['report'])/'report.html', output)).as_posix()) for label,row in zip(LABELS, results)]
    lines += ['', ' · '.join(f'[{label}]({path})' for label,path in links), '']
    (output/'report.md').write_bytes(('\n'.join(lines)).encode())
    render_html(output, lines, links)
    # 共用简单表格模板，替换浏览器标题；不复制大行情图形或外部资源。
    path = output/'report.html'
    path.write_bytes(path.read_bytes().replace('IM2512退出规则对照'.encode(), 'IM2512动态对边开仓实验'.encode()))


def waiting_notes(output, bills):
    """已平持仓均值不能掩盖期末仍未平的长等待，单独披露其截至样本末的年龄。"""
    capital = read(output/'dynamic/capital-summary.json')
    notes = ['', '平均、中位及最长完整持仓时间只统计已经建齐并归零的周期，不包含期末未平仓，也不包含未成交撤回。']
    for row in bills:
        if row['flat_verified']=='1':
            continue
        days = (capital['end_calendar_seconds']-timestamp(row['open_day'], row['open_time']))/86400
        notes.append(f"期末未平：K{row['strike']}，{row['open_day']} {row['open_time']}开仓，已等待{days:.2f}自然日；该笔锁定对边目标{row['target']:g}点。历史目标并未保证按1天预算退出。")
    notes += ['', '账户权益最大回撤包含持仓按回测盘口估值的变化，沿用原资金模型；它不是已实现亏损，也不能因期末浮亏较小而省略。']
    return notes


def bill_lines(bills):
    lines = ['', '## 动态组全部开平仓及开仓经济目标', '',
        '| 周期 | K / 方向 / 份数 | 开仓 | 开仓实际 / 门槛 | 锁定平仓目标 | 费 / 1天息预算（元） | 平仓 | 退出原因 | 毛损益（元） | 实际手续费（元） | 归零 |',
        '| ---: | --- | --- | ---: | ---: | ---: | --- | --- | ---: | ---: | --- |']
    for row in bills:
        direction = '卖合成＋买期货' if row['direction']=='sell_synthetic' else '买合成＋卖期货'
        closed = row['close_day']+' '+row['close_time'] if row['flat_verified']=='1' else '期末未平'
        reason = {'spread':'价差达标', 'repair_spread':'补齐价差不足', 'opening_timeout':'开仓超时'}.get(row['exit_reason'], row['exit_reason'])
        lines.append(f"| {row['session']} | {row['strike']} / {direction} / {row['units']} | {row['open_day']} {row['open_time']} | {row['entry_line']} / {row['minimum_open']} | {row['target']} | {row['fees_yuan']:.2f} / {row['funding_budget_yuan']:.2f} | {closed} | {reason} | {int(row['realized_gross_cents'])/100:,.2f} | {int(row['fee_cents'])/100:,.2f} | {'是' if row['flat_verified']=='1' else '否'} |")
    return lines


def build(output):
    assert read(output/'execution-plan.json')['state']=='completed_and_independently_checked'
    verify_controls(output)
    folders = [output/'baseline', Path('docs/reports/2025-IM2512-entry-filter-study/warmup'),
               Path('docs/reports/2025-IM2512-relaxed-exit-study/restored'), output/'dynamic']
    results, cycles = [], []
    for name, folder in zip(['baseline','warmup','previous','dynamic'], folders):
        result, case_cycles = summarize(folder, name)
        results.append(result)
        cycles.append(case_cycles)
    bills = verify_entries(output, cycles[-1], lookup_rules(output))
    result = dict(results=results, entry_bills=bills, source_sha256=digest(Path(__file__)),
        evidence={str(folder):{name:digest(folder/name) for name in ['run-metadata.json','cycles.csv','decisions.csv','capital-summary.json']} for folder in folders})
    (output/'comparison.json').write_bytes((json.dumps(result, ensure_ascii=False, indent=2)+'\n').encode())
    render(output, results, bills)
    print(json.dumps(results, ensure_ascii=True))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    build(parser.parse_args().output)
