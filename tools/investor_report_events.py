"""投资人报告的交易周期与事件附表；仅展示已记录信号和模拟成交。"""
from collections import defaultdict
from decimal import Decimal
import html

from report_events import EXIT_REASONS, decision_calculation


OFFSETS = {'0': '开仓', '1': '平今', '2': '平昨'}


def escape(value):
    return html.escape(str(value))


def money(cents):
    return f'{Decimal(str(cents)) / 100:,.2f}'


def stamp(day, time):
    return f'{day[4:6]}-{day[6:]} {time}' if day and day != '0' else '尚未平仓'


def direction(cycle):
    return '卖合成＋买期货' if cycle['direction'] == 'sell_synthetic' else '买合成＋卖期货'


def state(cycle):
    if cycle['flat_verified'] == '1':
        return '已平仓' if cycle['reached_holding'] == '1' else '未建齐后退出'
    return '退出未完成' if cycle['exit_reason'] else '持仓未平'


def group_by_session(rows):
    result = defaultdict(list)
    for row in rows:
        result[row['session']].append(row)
    return result


def validate_cycle(cycle, orders, fills):
    """成交与委托必须属于同一周期；金额、余量与平仓状态不能靠页面文案补齐。"""
    submitted = {row['reference']: row for row in orders if row['action'] == 'submit'}
    if len(submitted) != sum(row['action'] == 'submit' for row in orders):
        raise ValueError('同周期出现重复委托编号')
    positions = defaultdict(int)
    for fill in fills:
        if fill['reference'] not in submitted:
            raise ValueError('成交缺少对应委托')
        positions[fill['instrument']] += int(fill['quantity']) * (1 if fill['side'] == 'buy' else -1)
    for field, fill_field in (('realized_gross_cents', 'realized_cents'), ('fee_cents', 'fee_cents')):
        if int(cycle[field]) != sum(int(row[fill_field]) for row in fills):
            raise ValueError(f'周期金额与成交不一致：{field}')
    if cycle['flat_verified'] == '1' and any(positions.values()):
        raise ValueError('标记已平仓但分腿仍有余量')
    return submitted


def decision_events(cycle, rows, dynamic=False):
    """价差沿用触发时记录的计算结果，不用最终成交倒推一个新的开仓信号。"""
    result = []
    labels = {'0': '开仓条件', '1': '平仓条件', '2': '补腿观察', '3': '撤后补腿检查',
              '4': '触发退出', '5': '平仓门槛调整', '7': '账户减仓'}
    if dynamic:
        labels['5'] = '锁定本周期平仓目标'
    for ordinal, row in enumerate(rows):
        kind = row['kind']
        if kind == '6':
            continue
        if kind == '4':
            detail = EXIT_REASONS.get(row['reason'], row['reason'])
        elif kind == '5':
            detail = f"反向平仓门槛{'锁定为' if dynamic else '调整为'}{row['threshold_points']}点"
        elif row['issue'] != 'valid':
            detail = '本次估值不可用，不作为价差达标依据'
        else:
            detail = decision_calculation(row, cycle['strike'])
            for source, target in (('Call bid', '看涨买价'), ('Call ask', '看涨卖价'),
                                   ('Put bid', '看跌买价'), ('Put ask', '看跌卖价'),
                                   ('Future bid', '期货买价'), ('Future ask', '期货卖价')):
                detail = detail.replace(source, target)
        result.append((row['day'], row['time'], 0, ordinal, 'decision', labels[kind], detail))
    return result


def order_events(rows, submitted, symbols):
    """只展示周期内顺序编号；撤单请求与成交分列，不把请求当作撤单确认。"""
    result = []
    numbers = {reference: index for index, reference in enumerate(submitted, 1)}
    for ordinal, row in enumerate(rows):
        original = submitted[row['reference']]
        number = numbers[row['reference']]
        if row['action'] == 'submit':
            action = OFFSETS[original['offset']]
            side = '买入' if original['side'] == 'buy' else '卖出'
            detail = (f"委托{number}：{symbols[original['instrument']]}，{side}{action}"
                      f"{original['quantity']}手，限价{original['limit_points']}点")
            kind, label = 'order', f'{action}委托'
        elif row['action'] == 'cancel':
            detail = f"申请撤销委托{number}：{symbols[original['instrument']]}；请求不代表已撤销"
            kind, label = 'cancel', '撤单请求'
        else:
            raise ValueError(f"未支持的委托事件：{row['action']}")
        result.append((row['day'], row['time'], 1, ordinal, kind, label, detail))
    return result


def fill_events(rows, submitted, symbols):
    """逐条保留部分成交与迟到成交，并检查累计手数没有超过原委托。"""
    result = []
    cumulative = defaultdict(int)
    numbers = {reference: index for index, reference in enumerate(submitted, 1)}
    for ordinal, row in enumerate(rows):
        reference = row['reference']
        cumulative[reference] += int(row['quantity'])
        original = submitted[reference]
        if cumulative[reference] > int(original['quantity']):
            raise ValueError('累计成交超过委托手数')
        side = '买入' if row['side'] == 'buy' else '卖出'
        action = OFFSETS[row['offset']]
        detail = (f"{symbols[row['instrument']]}，{side}{action}{row['quantity']}手，"
                  f"成交价{row['price_points']}点；委托{numbers[reference]}累计"
                  f"{cumulative[reference]}/{original['quantity']}手")
        result.append((row['day'], row['time'], 2, ordinal, 'fill', f'{action}成交（模拟）', detail))
    return result


def event_sort_key(event):
    """按数值时间排序，兼容日志中的毫秒和微秒精度；相同时刻保持分类内原顺序。"""
    hours, minutes, seconds = event[1].split(':')
    elapsed = Decimal(hours) * 3600 + Decimal(minutes) * 60 + Decimal(seconds)
    return event[0], elapsed, event[2], event[3]


def event_table(events):
    rows = ['<div class="event-scroll"><table class="event-table"><thead><tr>'
            '<th>时间</th><th>事件</th><th>内容</th></tr></thead><tbody>']
    for day, time, _, _, kind, label, detail in sorted(events, key=event_sort_key):
        rows.append(f'<tr data-event-type="{kind}"><td class="time">{escape(stamp(day, time))}</td>'
                    f'<td>{escape(label)}</td><td>{escape(detail)}</td></tr>')
    rows.append('</tbody></table></div>')
    return ''.join(rows)


def leg_table(fills, submitted, symbols):
    """用实际成交量加权计算开平均价；没有成交的腿明确为空，保留未平净手数。"""
    rows = ['<div class="event-scroll"><table class="leg-table"><thead><tr><th>合约</th>'
            '<th>开仓手数 / 均价</th><th>平仓手数 / 均价</th><th>剩余净手数</th>'
            '<th>已实现毛损益（元）</th></tr></thead><tbody>']
    instruments = sorted({row['instrument'] for row in submitted.values()}, key=int)
    for instrument in instruments:
        selected = [row for row in fills if row['instrument'] == instrument]
        prices = []
        for opening in (True, False):
            trades = [row for row in selected if (row['offset'] == '0') == opening]
            quantity = sum(int(row['quantity']) for row in trades)
            amount = sum(Decimal(row['price_points']) * int(row['quantity']) for row in trades)
            prices.append(f'{quantity} / {amount / quantity:.4f}' if quantity else '0 / 未成交')
        remaining = sum(int(row['quantity']) * (1 if row['side'] == 'buy' else -1) for row in selected)
        gross = sum(int(row['realized_cents']) for row in selected)
        cells = [symbols[instrument], *prices, f'{remaining:+d}' if remaining else '0', money(gross)]
        rows.append('<tr>' + ''.join('<td>' + escape(value) + '</td>' for value in cells) + '</tr>')
    rows.append('</tbody></table></div>')
    return ''.join(rows)


def overview(cycles):
    rows = ['<div class="cycle-scroll"><table class="cycle-table"><thead><tr><th>周期 / 状态</th>'
            '<th>组合 / 退出原因</th><th>开仓触发 → 平仓完成</th><th>已实现毛损益</th>'
            '<th>已发生手续费</th><th>扣手续费损益</th></tr></thead><tbody>']
    for index, cycle in enumerate(cycles, 1):
        reason = EXIT_REASONS.get(cycle['exit_reason'], cycle['exit_reason']) or '未触发退出'
        gross, fee = int(cycle['realized_gross_cents']), int(cycle['fee_cents'])
        times = escape(stamp(cycle['open_day'], cycle['open_time'])) + '<br>' + escape(stamp(cycle['close_day'], cycle['close_time']))
        cells = [f"{index}<br>{escape(state(cycle))}",
                 f"K={escape(cycle['strike'])}｜{escape(cycle['units'])}份<br>{escape(direction(cycle))}<br>{escape(reason)}",
                 times, money(gross), money(fee), money(gross - fee)]
        rows.append('<tr data-cycle-row="' + str(index) + '">' + ''.join('<td>' + value + '</td>' for value in cells) + '</tr>')
    rows.append('</tbody></table></div>')
    return ''.join(rows)


def render_events(data):
    """逐周期列出完整交易事件；不挑选盈利周期，不以尚未成交的信号替代成交。"""
    cycles = data['cycles']
    sessions = {cycle['session'] for cycle in cycles}
    if len(sessions) != len(cycles):
        raise ValueError('周期会话重复，不能正确归集事件')
    grouped = {key: group_by_session(data[key]) for key in ('orders', 'fills', 'decisions')}
    if any(set(grouped[key]) - sessions for key in ('orders', 'fills')):
        raise ValueError('存在无法关联到交易周期的委托或成交')
    symbols = {row['instrument']: row['symbol'] for row in data['metadata']['inputs']}
    pieces = ['<section class="trading-events"><h2>开平仓记录</h2>',
              '<p class="small">金额单位：元。扣手续费损益尚未扣融资利息、未计浮动损益；'
              '未平周期仅列已发生损益和费用。融资按全账户借款单独计提。</p>', overview(cycles),
              '<h3>逐周期事件与成交</h3><p class="small">点击周期展开。价格单位为指数点；'
              '同一时刻按信号、委托、成交顺序展示，成交均为回测模拟。委托编号仅在本周期内使用。</p>']
    for index, cycle in enumerate(cycles, 1):
        session = cycle['session']
        orders, fills, decisions = (grouped[key].get(session, []) for key in ('orders', 'fills', 'decisions'))
        submitted = validate_cycle(cycle, orders, fills)
        events = decision_events(cycle, decisions, data['metadata'].get('dynamic_entry_exit', False)) + order_events(orders, submitted, symbols) + fill_events(fills, submitted, symbols)
        if cycle['flat_verified'] == '1':
            events.append((cycle['close_day'], cycle['close_time'], 3, 0, 'closed', '周期结束', '持仓及在途数量均已归零'))
        net = int(cycle['realized_gross_cents']) - int(cycle['fee_cents'])
        title = f"周期{index}｜K={cycle['strike']}｜{direction(cycle)}｜{state(cycle)}｜扣费后损益{money(net)}元"
        pieces.append(f'<details class="cycle-detail" data-cycle-index="{index}"><summary>{escape(title)}</summary><div class="event-body">')
        pieces.append(f'<p class="small">开仓触发价差：{escape(cycle["entry_line"])}点；实际成交均价见下表。</p>')
        pieces.append(event_table(events))
        pieces.append(leg_table(fills, submitted, symbols))
        if cycle['flat_verified'] != '1':
            pieces.append('<p class="position-note">期末未平仓；本表仅列已发生损益，最终交易损益待平仓确定。</p>')
        pieces.append('</div></details>')
    pieces.append('</section>')
    return ''.join(pieces)
