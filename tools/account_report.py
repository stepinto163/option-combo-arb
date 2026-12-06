"""资金报告的账户拆解：名义金额、权利金现金流、保证金与费用分别展示。"""
import csv
import hashlib
import json
import math


def records(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def snapshot_breakdown(frame, marks, fills, policy, symbols):
    """只使用该帧已经成交的流水和已核验持仓，不把期货名义金额当现金支出。"""
    received = paid = future_realized = 0
    for fill in fills[:int(frame['fill_count'])]:
        if fill['instrument'] == '1':
            future_realized += float(fill['realized_cents'])
        else:
            amount = float(fill['price_points']) * int(fill['quantity']) * 10000
            if fill['side'] == 'sell':
                received += amount
            else:
                paid += amount
    future_floating = option_value = future_margin = option_margin = 0
    legs = []
    for mark in marks:
        quantity = int(mark['quantity'])
        future = mark['instrument'] == '1'
        multiplier = 200 if future else 100
        cost = float(mark['cost_cents'])
        value = quantity * float(mark['mark_points']) * multiplier * 100
        margin = float(mark['margin_cents'])
        if future:
            future_floating += value - (cost if quantity > 0 else -cost)
            future_margin += margin
        else:
            option_value += value
            option_margin += margin
        legs.append(dict(symbol=symbols[mark['instrument']], quantity=quantity, multiplier=multiplier,
                         cost_price=cost / abs(quantity) / multiplier / 100, cost_cents=cost,
                         mark_points=float(mark['mark_points']), margin_cents=margin,
                         future=future))
    cash = policy['initial_cents'] + received - paid + future_realized + future_floating
    cash -= float(frame['fee_cents']) + float(frame['interest_cents'])
    # 保证金只从可用资金扣减，不从账户权益再次扣减；核对差异即停止报告。
    for actual, expected in [(frame['collateral_cents'], cash), (frame['equity_cents'], cash + option_value),
                             (frame['margin_cents'], future_margin + option_margin),
                             (frame['available_cents'], cash - future_margin - option_margin - float(frame['frozen_cents']))]:
        if not math.isclose(float(actual), expected, abs_tol=.02, rel_tol=1e-11):
            raise ValueError('资金账户拆解与已核验快照不一致')
    return dict(frame=dict(frame), legs=legs, premium_received_cents=received, premium_paid_cents=paid,
                future_realized_cents=future_realized, future_floating_cents=future_floating,
                option_market_value_cents=option_value, future_margin_cents=future_margin,
                option_margin_cents=option_margin)


def full_combo(marks):
    """选择实际1:2:2或其整倍数持仓快照；没有完整组合时不虚构建仓示例。"""
    future = next((int(mark['quantity']) for mark in marks if mark['instrument'] == '1'), 0)
    options = [mark for mark in marks if mark['instrument'] != '1']
    return future != 0 and len(options) == 2 and all(
        int(mark['quantity']) == (-2 * future if int(mark['instrument']) % 2 == 0 else 2 * future)
        for mark in options) and (int(options[0]['instrument']) - 2) // 2 == (int(options[1]['instrument']) - 2) // 2


def timestamp(frame):
    microseconds = int(frame['mono_ns']) // 1000 % 86400000000
    hours, remainder = divmod(microseconds, 3600000000)
    minutes, remainder = divmod(remainder, 60000000)
    seconds, micros = divmod(remainder, 1000000)
    fraction = f'{micros // 1000:03d}' if micros % 1000 == 0 else f'{micros:06d}'
    return f"{frame['day']} {hours:02d}:{minutes:02d}:{seconds:02d}.{fraction}"


def example_rows(example, policy):
    """把第一组真实持仓还原为资金账单，成本均价和动态保证金估值分列。"""
    money = lambda cents: f'{cents / 100:,.2f}'
    frame = example['frame']
    rows = ['', f"### 首个完整组合的资金账单：{timestamp(frame)}", '',
            '| 合约 / 方向 / 手数 | 持仓成本均价（点） | 开仓计价金额（元） | 当前估值（点） | 当前保证金（元） |',
            '| --- | ---: | ---: | ---: | ---: |']
    for leg in example['legs']:
        amount_type = '名义金额' if leg['future'] else '权利金支付' if leg['quantity'] > 0 else '权利金收入'
        rows.append(f"| {leg['symbol']} / {'多' if leg['quantity'] > 0 else '空'} / {abs(leg['quantity'])} | "
                    f"{leg['cost_price']:g} | {money(leg['cost_cents'])}（{amount_type}） | {leg['mark_points']:g} | {money(leg['margin_cents'])} |")
    rows += ['', '期货名义金额不作为全额现金支出。期权买方支付权利金、不另收本模型的持仓保证金；期权卖方收取权利金、同时占用保证金，收到权利金不等于已经盈利。保证金随当前估值变化，上表成本均价与保证金估值不是同一个价格。', '',
             '| 从入金到该时点的账户账单 | 金额（元） |', '| --- | ---: |',
             f"| 初始入金（含借款） | {money(policy['initial_cents'])} |",
             f"| ＋累计卖期权收到的权利金 | {money(example['premium_received_cents'])} |",
             f"| −累计买期权支付的权利金 | {money(example['premium_paid_cents'])} |",
             f"| ＋期货已实现损益 / 浮动损益 | {money(example['future_realized_cents'])} / {money(example['future_floating_cents'])} |",
             f"| −累计手续费 / 融资利息 | {money(float(frame['fee_cents']))} / {money(float(frame['interest_cents']))} |",
             f"| ＝可充抵现金权益 | {money(float(frame['collateral_cents']))} |",
             f"| −持仓保证金 / 未决开仓冻结 | {money(float(frame['margin_cents']))} / {money(float(frame['frozen_cents']))} |",
             f"| ＝可用资金 | {money(float(frame['available_cents']))} |",
             f"| 现金权益＋期权有符号市值 | {money(float(frame['collateral_cents']))} ＋ {money(example['option_market_value_cents'])} |",
             f"| ＝含持仓市值的账户权益 | {money(float(frame['equity_cents']))} |", '']
    return rows


def report_rows(output, metadata):
    """在独立资金核验之后调用，展示原日志证据，不重新运行策略或变更占用规则。"""
    policy = metadata.get('capital_policy')
    if not policy:
        return []
    frames = records(output / 'capital.csv')
    marks_by_frame = {}
    for mark in records(output / 'capital-positions.csv'):
        marks_by_frame.setdefault(mark['frame'], []).append(mark)
    fills = records(output / 'fills.csv')
    symbols = {item['instrument']: item['symbol'] for item in metadata['inputs']}
    first = next((frame for frame in frames if full_combo(marks_by_frame.get(frame['frame'], []))), None)
    chosen = [('保证金最高', max(frames, key=lambda frame: float(frame['margin_cents']))),
              ('可用资金最低', min(frames, key=lambda frame: float(frame['available_cents']))), ('期末', frames[-1])]
    if first:
        chosen.insert(0, ('首个完整组合', first))
    snapshots = {label: snapshot_breakdown(frame, marks_by_frame.get(frame['frame'], []), fills, policy, symbols)
                 for label, frame in chosen}
    rows = ['## 账户资金与保证金（元）', '',
            f"初始入金 **{policy['initial_cents'] / 100:,.2f}**，其中借款 **{policy['borrowed_cents'] / 100:,.2f}**；借款已包含在入金里，不再加一次。借款本金是账户外融资负债，不能每笔报单再从可用资金扣一次。", '',
            f"本回测期货保证金率 **{policy['future_margin_rate']:.0%}**，期权卖方保证金调整系数 **{policy['option_margin_rate']:.0%}**（不是权利金的固定百分比）。这些是可配置情景，不代表实际柜台标准；未假设三腿自动享受组合保证金抵扣。", '',
            '| 时点 | 现金权益 | 期货保证金 | 期权卖方保证金 | 未决开仓冻结 | 可用资金 | 含市值账户权益 |',
            '| --- | ---: | ---: | ---: | ---: | ---: | ---: |']
    for label, item in snapshots.items():
        frame = item['frame']
        values = [float(frame['collateral_cents']), item['future_margin_cents'], item['option_margin_cents'],
                  float(frame['frozen_cents']), float(frame['available_cents']), float(frame['equity_cents'])]
        stale = '；估值陈旧' if frame['stale'] == '1' else ''
        rows.append(f'| {label}：{timestamp(frame)}{stale} | ' + ' | '.join(f'{value / 100:,.2f}' for value in values) + ' |')
    rows += ['', '**可用资金＝现金权益−持仓保证金−未决开仓冻结。保证金占用不等于亏损，不从账户权益再次扣除。** 现金权益和含期权市值的账户权益不同；可用资金也不是正式柜台可取资金。上表各极值属于各自时点，不能拼成同一笔账。', '',
             '手续费是已发生的交易成本：期货按成交名义金额乘费率，期权按成交手数计费。买期权支付权利金是现金换取期权资产，不应把全部权利金直接当手续费；卖期权收到权利金同时形成空头负债。融资利息按全额借款计提，与当时占用多少保证金分开。', '',
             '即使当时还有可用资金，也不代表可以全部用于下一份组合：开仓还受权利金支付、未决单冻结、资金预算比例及压力保证金检查约束。持仓后保证金和浮动损益变化会压缩可用资金；取消定时退出没有取消资金风险退出。', '',
             '[账户拆解证据](account-breakdown.json) · [原资金轨迹](capital.csv) · [分腿持仓与保证金](capital-positions.csv)', '']
    if first:
        rows += example_rows(snapshots['首个完整组合'], policy)
    sources = ['capital.csv', 'capital-positions.csv', 'fills.csv']
    evidence = dict(snapshots=snapshots, policy=policy,
                    input_sha256={name: hashlib.sha256((output / name).read_bytes()).hexdigest() for name in sources})
    (output / 'account-breakdown.json').write_text(json.dumps(evidence, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    return rows
