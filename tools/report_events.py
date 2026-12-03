"""将已记录的决策、委托和成交按周期关联，生成交易员可读事件；不重算交易信号。"""
from decimal import Decimal


EXIT_REASONS = {
    'manual': '人工退出', 'spread': '反向价差达标', 'schedule': '第二个交易日14:50定时强退',
    'opening_timeout': '开仓/缺腿等待超时', 'repair_spread': '补齐价差不足',
    'repair_limit': '补齐次数耗尽', 'repair_quotes': '补齐行情不可用',
    'repair_execution': '补齐数量/价格不可执行', 'order_budget': '订单预算不足',
    'submission_failure': '提交失败', 'order_rejected': '委托被拒绝',
    'risk_permission': '开仓许可撤回', 'account_risk': '账户风险退出', 'account_stop': '账户停开/退出',
}


def number(value):
    return format(Decimal(value), 'f').rstrip('0').rstrip('.') if '.' in format(Decimal(value), 'f') else str(value)


def decision_calculation(row, strike):
    if row['issue'] != 'valid':
        return f"本条决策未记录有效估值（{row['issue']}），不补算价差"
    # cost_units为整批0.1点价量积，除以实际目标数量后恢复每手均价。
    future = number(Decimal(row['future_cost_units']) / (10 * Decimal(row.get('future_target', '1'))))
    call = number(Decimal(row['call_cost_units']) / (10 * Decimal(row.get('option_target', '2'))))
    put = number(Decimal(row['put_cost_units']) / (10 * Decimal(row.get('option_target', '2'))))
    if row['direction'] == 'sell_synthetic':
        formula = f'K + Call bid − Put ask − Future ask：{strike} + {call} − {put} − {future}'
    else:
        formula = f'Future bid − K − Call ask + Put bid：{future} − {strike} − {call} + {put}'
    comparison = '≥' if Decimal(row['line_points']) >= Decimal(row['threshold_points']) else '<'
    return f"{formula} = {row['line_points']}点；{row['line_points']} {comparison} {row['threshold_points']}"


def event_sections(cycles, decisions, orders, fills, symbols):
    rows = ['', '## 开仓与平仓事件', '',
            '按周期展示真实回放日志中的触发、报单、撤单请求和模拟成交。信号触发、下单及成交时间分别列示；撤单请求不代表撤单已生效。同毫秒内按决策→委托→成交展示，原日志未记录跨文件的完整回调顺序。价格为指数点，手数为各合约手数。', '']
    if len({cycle['session'] for cycle in cycles}) != len(cycles):
        raise ValueError('事件报告要求每个已归档会话仅有一个交易周期')
    for index, cycle in enumerate(cycles, 1):
        session = cycle['session']
        cycle_orders = [row for row in orders if row['session'] == session]
        cycle_fills = [row for row in fills if row['session'] == session]
        submitted = {row['reference']: row for row in cycle_orders if row['action'] == 'submit'}
        rows += [f"### 周期 {index}：K={cycle['strike']}，{'卖合成+买期货' if cycle['direction'] == 'sell_synthetic' else '买合成+卖期货'}", '']
        events = []
        for sequence, row in enumerate(decisions):
            if row['session'] != session or row['kind'] == '6':
                continue
            kind = row['kind']
            label = {'0': '开仓条件', '1': '平仓条件', '2': '补齐观察', '3': '撤后补齐检查',
                     '4': '触发退出', '5': '平仓阈值调整', '7': '账户减仓'}.get(kind, f'决策{kind}')
            if kind == '4':
                detail = EXIT_REASONS.get(row['reason'], row['reason'])
                if row['reason'] == 'schedule':
                    detail += '；按持有天数及时间触发，不表示反向价差达标'
            elif kind == '5':
                detail = f"反向平仓线阈值调整为 {row['threshold_points']} 点；不是成交事件"
            else:
                detail = decision_calculation(row, cycle['strike'])
            events.append((row['day'], row['time'], 0, sequence, label, detail))
        for sequence, row in enumerate(cycle_orders):
            original = submitted[row['reference']]
            action = {'0': '开仓', '1': '平今', '2': '平昨'}[original['offset']]
            side = '买入' if original['side'] == 'buy' else '卖出'
            if row['action'] == 'submit':
                detail = f"{symbols[original['instrument']]} {side}{action} {original['quantity']}手，限价{original['limit_points']}；委托#{row['reference']}"
                label = f'{action}报单'
            else:
                detail = f"{symbols[original['instrument']]}，撤销委托#{row['reference']}；请求发出，仍须等待生效"
                label = '撤单请求'
            events.append((row['day'], row['time'], 1, sequence, label, detail))
        cumulative = {}
        for sequence, row in enumerate(cycle_fills):
            original = submitted[row['reference']]
            cumulative[row['reference']] = cumulative.get(row['reference'], 0) + int(row['quantity'])
            action = {'0': '开仓', '1': '平今', '2': '平昨'}[row['offset']]
            side = '买入' if row['side'] == 'buy' else '卖出'
            detail = (f"{symbols[row['instrument']]} {side}{action} {row['quantity']}手 @ {row['price_points']}；"
                      f"委托#{row['reference']}累计成交{cumulative[row['reference']]}/{original['quantity']}手")
            events.append((row['day'], row['time'], 2, sequence, f'{action}成交（模拟）', detail))
        if cycle['flat_verified'] == '1':
            events.append((cycle['close_day'], cycle['close_time'], 3, 0, '组合归零核对完成',
                           f"三腿持仓及在途已核对归零；已实现毛收益 {Decimal(cycle['realized_gross_cents']) / 100:,.2f}元"))
        rows += ['| 日期 / 时间 | 事件 | 发生了什么 |', '| --- | --- | --- |']
        for day, time, _, _, label, detail in sorted(events):
            rows.append(f'| {day} {time} | {label} | {detail} |')
        rows += ['', '| 合约 | 开仓成交手数 / 均价 | 平仓成交手数 / 均价 | 剩余净手数 | 已实现毛收益（元） |',
                 '| --- | ---: | ---: | ---: | ---: |']
        instruments = sorted({row['instrument'] for row in submitted.values()}, key=int)
        for instrument in instruments:
            leg_fills = [row for row in cycle_fills if row['instrument'] == instrument]
            columns = []
            for opening in (True, False):
                selected = [row for row in leg_fills if (row['offset'] == '0') == opening]
                quantity = sum(int(row['quantity']) for row in selected)
                amount = sum(Decimal(row['price_points']) * int(row['quantity']) for row in selected)
                columns.append(f'{quantity} / {amount / quantity:.4f}' if quantity else '0 / —')
            position = sum(int(row['quantity']) * (1 if row['side'] == 'buy' else -1) for row in leg_fills)
            gross = sum(int(row['realized_cents']) for row in leg_fills)
            rows.append(f"| {symbols[instrument]} | {columns[0]} | {columns[1]} | {position:+d} | {Decimal(gross) / 100:,.2f} |")
        if cycle['flat_verified'] != '1':
            rows += ['', '**期末未归零：' + ('已触发退出但尚未完成。**' if cycle['exit_reason'] else '尚未触发退出；不虚构平仓事件。**')]
        rows += ['']
    return rows
