"""资金回测参数、独立现金/保证金核验与中文报告；仅使用已观察报价。"""
import bisect
import csv
import datetime as dt
import json
import math
from pathlib import Path
from decimal import Decimal, ROUND_HALF_UP
from backtest_config import latency_nanoseconds


def load_policy(path):
    result = dict(initial_cents=100000000, borrowed_cents=100000000, annual_rate=.03,
                  funding_spread_bps=0, day_basis=365, future_margin_rate=.15, option_margin_rate=.15,
                  option_floor=.5, open_utilization=.70, warning_utilization=.80, liquidation_utilization=.90,
                  stress_utilization=.95, stress_move=.10, stress_time_value_multiplier=1.5,
                  stress_margin_multiplier=1.3, future_fee_rate=.000023, future_close_today_rate=.00023,
                  option_fee_cents=1500, max_batch_units=5, entry_mode='batch')
    seen = set()
    for line in path.read_text(encoding='utf-8-sig').splitlines():
        if not line or line.startswith('#'):
            continue
        key, value = line.split('=', 1)
        if key in seen or key not in result:
            raise ValueError('重复或未知资金参数：' + key)
        seen.add(key)
        result[key] = value if key == 'entry_mode' else float(value)
    return result


def records(path):
    with path.open(encoding='utf-8-sig', newline='') as handle:
        return list(csv.DictReader(handle))


def verify_capital(output, metadata):
    from depth_stress import stressed_row
    latency_ns = latency_nanoseconds(metadata['latency_ms'])
    policy = metadata['capital_policy']
    first_strike = metadata.get('market_universe', {}).get('first_strike', 7600)
    summary = json.loads((output / 'capital-summary.json').read_text(encoding='utf8'))
    fills = records(output / 'fills.csv')
    frames = records(output / 'capital.csv')
    marks = records(output / 'capital-positions.csv')
    orders = records(output / 'orders.csv')
    # 仅加载实际持仓或委托合约；所有估值从源CSV按时间向后查找，不使用未来盘口。
    instruments = {'1'} | {row['instrument'] for row in fills} | {row['instrument'] for row in orders if row['action'] == 'submit'}
    days = sorted({item['day'] for item in metadata['inputs']})
    quotes = {instrument: [] for instrument in instruments}
    for item in metadata['inputs']:
        if item['instrument'] not in instruments:
            continue
        with Path(item['path']).open(encoding='utf-8-sig', newline='') as handle:
            for row in csv.DictReader(handle):
                row = stressed_row(row, metadata.get('depth_retained_percent', 100))
                time = dt.datetime.fromisoformat(row['exch_time'])
                mono = ((days.index(item['day']) + 1) * 86400 + time.hour * 3600 + time.minute * 60 + time.second) * 10**9 + time.microsecond * 1000
                executable = int(row['bid_volume_1']) > 0 and int(row['ask_volume_1']) > 0
                bid = float(row['bid_price_1'] or 0)
                ask = float(row['ask_price_1'] or 0)
                # 独立重建资金指示估值；空侧仍不可成交，不能把缺失字段解释为零资产。
                if bid <= 0 < ask:
                    bid = ask
                elif ask <= 0 < bid:
                    ask = bid
                elif bid <= 0 and ask <= 0:
                    if not quotes[item['instrument']]:
                        continue
                    bid, ask = quotes[item['instrument']][-1][1:3]
                quotes[item['instrument']].append((mono, bid, ask, executable))
    times = {instrument: [row[0] for row in rows] for instrument, rows in quotes.items()}
    def quote(instrument, mono):
        index = bisect.bisect_right(times[instrument], mono) - 1
        if index < 0:
            raise ValueError('资金估值使用了尚未出现的报价')
        return quotes[instrument][index]
    def check(actual, expected, label):
        if not math.isclose(float(actual), float(expected), abs_tol=.02, rel_tol=1e-11):
            raise ValueError(f'资金核验失败 {label}: {actual} != {expected}')
    def margin(instrument, quantity, price, underlying, adjustment=1):
        if instrument == '1':
            return abs(quantity) * price * 20000 * policy['future_margin_rate'] * adjustment
        if quantity >= 0:
            return 0
        strike = first_strike + ((int(instrument) - 2) // 2) * 100
        call = int(instrument) % 2 == 0
        otm = max(0, strike - underlying if call else underlying - strike)
        rate = policy['option_margin_rate'] * adjustment
        floor = policy['option_floor'] * (underlying if call else strike) * rate
        return -quantity * 10000 * (price + max(underlying * rate - otm, floor))
    marks_by_frame = {}
    for row in marks:
        marks_by_frame.setdefault(row['frame'], []).append(row)
    position = {}
    option_cash = future_realized = fees = 0
    processed = 0
    warnings = 0
    for frame in frames:
        date_seconds = dt.datetime.strptime(frame['day'], '%Y%m%d').replace(tzinfo=dt.timezone.utc).timestamp()
        check(frame['calendar_seconds'], date_seconds + (int(frame['mono_ns']) % (86400 * 10**9)) / 10**9, '自然日计息时钟')
        while processed < int(frame['fill_count']):
            fill = fills[processed]
            instrument = fill['instrument']
            quantity = int(fill['quantity'])
            amount = float(fill['price_points']) * (20000 if instrument == '1' else 10000) * quantity
            signed = quantity if fill['side'] == 'buy' else -quantity
            old_quantity, old_cost = position.get(instrument, (0, 0))
            if instrument != '1':
                option_cash -= amount if signed > 0 else -amount
            if fill['offset'] == '0':
                position[instrument] = (old_quantity + signed, old_cost + amount)
            else:
                basis = old_cost * quantity / abs(old_quantity)
                if instrument == '1':
                    future_realized += amount - basis if old_quantity > 0 else basis - amount
                position[instrument] = (old_quantity + signed, old_cost - basis)
            if instrument == '1':
                rate = policy['future_close_today_rate'] if fill['offset'] == '1' else policy['future_fee_rate']
                fee = Decimal(fill['price_points']) * 20000 * quantity * Decimal(str(rate))
            else:
                fee = Decimal(str(policy['option_fee_cents'])) * quantity
            expected_fee = int(fee.quantize(Decimal(1), rounding=ROUND_HALF_UP))
            check(fill['fee_cents'], expected_fee, '逐笔手续费')
            fees += expected_fee
            processed += 1
        mono = int(frame['mono_ns'])
        interest = policy['borrowed_cents'] * (policy['annual_rate'] + policy['funding_spread_bps'] / 10000) * (float(frame['calendar_seconds']) - summary['start_calendar_seconds']) / (policy['day_basis'] * 86400)
        cash = policy['initial_cents'] + option_cash + future_realized - fees - interest
        option_value = required = 0
        expected_stale = False
        source = quote('1', mono)
        underlying = (source[1] + source[2]) / 2
        expected_instruments = {key for key, (quantity, _) in position.items() if quantity}
        if expected_instruments != {row['instrument'] for row in marks_by_frame.get(frame['frame'], [])}:
            raise ValueError('资金持仓快照遗漏或多出合约')
        for row in marks_by_frame.get(frame['frame'], []):
            instrument = row['instrument']
            quantity, cost = position[instrument]
            source = quote(instrument, mono)
            expected_stale |= (mono - source[0] > 1_000_000_000 or
                               mono // (86400 * 10**9) != source[0] // (86400 * 10**9) or not source[3])
            price = source[2 if quantity < 0 else 1]
            check(row['quantity'], quantity, '有符号手数')
            check(row['cost_cents'], cost, '持仓成本')
            check(row['mark_points'], price, '源CSV持仓估值')
            check(row['underlying_points'], underlying, '源CSV指数代理')
            if int(row['book_ns']) != source[0]:
                raise ValueError('资金估值引用的源盘口时点不一致')
            amount = quantity * price * (20000 if instrument == '1' else 10000)
            if instrument == '1':
                cash += amount - (cost if quantity > 0 else -cost)
            else:
                option_value += amount
            component = margin(instrument, quantity, price, underlying)
            check(row['margin_cents'], component, '分腿保证金')
            required += component
        if bool(int(frame['stale'])) != expected_stale:
            raise ValueError('资金估值陈旧/空盘口标记与源行情不一致')
        frozen = 0
        pending = {}
        for order in orders[:int(frame['order_event_count'])]:
            key = order['reference']
            if order['action'] == 'submit':
                pending[key] = dict(order, canceled=False)
            elif key in pending and int(order['mono_ns']) + latency_ns <= mono:
                pending[key]['canceled'] = True
        for order in pending.values():
            if order['canceled'] or order['offset'] != '0':
                continue
            remaining = int(order['quantity']) - sum(int(fill['quantity']) for fill in fills[:processed] if fill['session'] == order['session'] and fill['reference'] == order['reference'])
            if remaining <= 0:
                continue
            price = max(float(order['limit_points']), quote(order['instrument'], mono)[2])
            frozen += remaining * price * 10000 if order['instrument'] != '1' and order['side'] == 'buy' else margin(order['instrument'], remaining if order['side'] == 'buy' else -remaining, price, underlying)
        check(frame['interest_cents'], interest, '按自然时间计息')
        check(frame['fee_cents'], fees, '累计手续费')
        check(frame['collateral_cents'], cash, '可充抵现金权益')
        check(frame['equity_cents'], cash + option_value, '含期权市值净权益')
        check(frame['margin_cents'], required, '保证金总额')
        check(frame['frozen_cents'], frozen, '未决开仓冻结')
        check(frame['available_cents'], cash - required - frozen, '可用资金')
        stress_available = cash - required - frozen
        stress_ratio = 0
        for move in (-policy['stress_move'], policy['stress_move']):
            stressed = underlying * (1 + move)
            stress_cash = cash
            stress_margin = frozen * policy['stress_margin_multiplier']
            for instrument, (quantity, cost) in position.items():
                if not quantity:
                    continue
                price = quote(instrument, mono)[2 if quantity < 0 else 1]
                if instrument == '1':
                    changed_price = price + stressed - underlying
                    stress_cash += (changed_price - price) * quantity * 20000
                else:
                    strike = first_strike + ((int(instrument) - 2) // 2) * 100
                    call = int(instrument) % 2 == 0
                    intrinsic = max(0, underlying - strike if call else strike - underlying)
                    changed_intrinsic = max(0, stressed - strike if call else strike - stressed)
                    changed_price = changed_intrinsic + max(0, price - intrinsic) * policy['stress_time_value_multiplier']
                stress_margin += margin(instrument, quantity, changed_price, stressed, policy['stress_margin_multiplier'])
            stress_available = min(stress_available, stress_cash - stress_margin)
            stress_ratio = max(stress_ratio, stress_margin / stress_cash if stress_cash > 0 else 1e6)
        check(frame['stress_available_cents'], stress_available, '双向波动/保证金提高压力缺口')
        check(frame['stress_utilization'], stress_ratio, '压力资金占用率')
        if frame['trigger'] == '1' and not (cash <= 0 or (required + frozen) / cash >= policy['liquidation_utilization'] - 1e-10 or stress_ratio >= policy['stress_utilization'] - 1e-10):
            raise ValueError('风险退出触发缺少资金依据')
        warnings += cash <= 0 or (required + frozen) / cash >= policy['warning_utilization']
    if processed != len(fills):
        raise ValueError('资金轨迹未覆盖最后成交')
    check(summary['interest_cents'], policy['borrowed_cents'] * (policy['annual_rate'] + policy['funding_spread_bps'] / 10000) * (summary['end_calendar_seconds'] - summary['start_calendar_seconds']) / (policy['day_basis'] * 86400), '期末融资利息')
    check(summary['fee_cents'], fees, '期末手续费')
    check(summary['ending_collateral_cents'], frames[-1]['collateral_cents'], '期末现金与最后快照')
    check(summary['ending_equity_cents'], frames[-1]['equity_cents'], '期末权益与最后快照')
    check(summary['net_pnl_cents'], float(frames[-1]['equity_cents']) - policy['initial_cents'], '期末净损益')
    result = dict(frames=len(frames), position_marks=len(marks), source_quote_and_cash_check='passed', fee_interest_margin_check='passed', warning_observations=warnings)
    (output / 'capital-verification.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    return summary, result


def report_rows(output, metadata):
    if not metadata.get('capital_policy'):
        return []
    summary, checked = verify_capital(output, metadata)
    policy = metadata['capital_policy']
    money = lambda value: f'{value / 100:,.2f}'
    frames = records(output / 'capital.csv')
    triggers = [row for row in frames if row['trigger'] == '1']
    budgets = records(output / 'opening-budgets.csv') if (output / 'opening-budgets.csv').exists() else []
    rows = ['', '## 资金、融资成本与强制减仓风险', '',
            '**本节资金状态实际参与报单和退出；不是在旧成交上事后扣利息。**', '',
            '| 参数 / 结果 | 数值 |', '| --- | ---: |',
            f"| 本金 / 借款金额 | ¥{money(policy['initial_cents'])} / ¥{money(policy['borrowed_cents'])} |",
            f"| 增仓方式 / 最大份数 | {policy['entry_mode']}（一次开多份，整批退出） / {int(policy['max_batch_units'])} |",
            f"| 年化基础融资率 / 加点 | {policy['annual_rate']:.4%} / {policy['funding_spread_bps']}bp |",
            f"| 期货保证金率 / 期权卖方调整系数 | {policy['future_margin_rate']:.2%} / {policy['option_margin_rate']:.2%} |",
            f"| 开仓资金预算 / 警戒 / 主动减仓比例 | {policy['open_utilization']:.0%} / {policy['warning_utilization']:.0%} / {policy['liquidation_utilization']:.0%} |",
            f"| 已计手续费 / 借款利息 | ¥{money(summary['fee_cents'])} / ¥{money(summary['interest_cents'])} |",
            f"| 期末含持仓市值权益 / 扣除未偿借款后净资产 | ¥{money(summary['ending_equity_cents'])} / ¥{money(summary['ending_net_assets_after_debt_cents'])} |",
            f"| 含未平浮盈亏、已发生手续费及利息的净损益 | ¥{money(summary['net_pnl_cents'])} |",
            f"| 最大已用保证金 / 最低可用资金 | ¥{money(summary['maximum_margin_cents'])} / ¥{money(summary['minimum_available_cents'])} |",
            f"| 最高实际资金占用率 / 最高压力占用率 | {summary['maximum_utilization']:.2%} / {summary['maximum_stress_utilization']:.2%} |",
            f"| 风险退出触发 / 实际资金缺口观测次数 | {summary['risk_exit_triggers']} / {summary['margin_call_frames']} |",
            f"| 期末估值陈旧或盘口无可执行报价 | {'是，末值仅供参考' if summary['ending_stale'] else '否'} |", '',
            '融资按借款本金×（年利率＋加点）×自然经过秒数÷年计息基准÷86400计算，包含午休、隔夜、周末；起止为本次回放观察范围，借款未自动偿还或追加。全部借入时不计算自有本金收益率。', '',
            '融资利率采用本次归档资金配置的年化基础利率与加点，见上表；属于回测假设，不代表已取得的贷款报价。当前默认情景为用户指定的年化3%，历史报告以各自归档配置为准。', '',
            '[保证金公式参考](https://app.guosenqh.com.cn/main/custservice/helpcenter/marginjsq/index.html)：期货按名义金额×比例；卖方期权按权利金市值加风险保证金；买方支付权利金。默认15%为公司保证金情景，用户账户标准待确认。未假定组合保证金优惠。', '',
            '录制缺少标的指数及正式每日结算字段，使用同期货买卖一中点作指数代理、持仓平仓侧盘口作市值及保证金动态代理；期货浮动盈亏进入现金权益，期权浮盈不自动充抵现金。此处不是完整结算单复刻。', '',
            f"压力情景：指数代理上下{policy['stress_move']:.0%}，期权内在价值重算、剩余时间价值乘{policy['stress_time_value_multiplier']}，保证金率乘{policy['stress_margin_multiplier']}。压力占用达到{policy['stress_utilization']:.0%}或实际占用达到{policy['liquidation_utilization']:.0%}时撤开仓、请求整批退出并停开。无自动补款。", '',
            '强制减仓仍须经过撤单、配置的撮合延迟、概率撮合及持仓归零核对；涨跌停/缺报价/流动性不足可能无法退出。缺口次数不是强平概率，预设压力情景也不是概率预测。', '',
            f"资金独立核验：{checked['frames']}个快照、{checked['position_marks']}条持仓估值，逐笔费用、现金流、利息、源盘口与保证金已复算。", '',
            '[资金参数](capital-config.cfg) · [资金轨迹](capital.csv) · [持仓估值证据](capital-positions.csv) · [资金汇总](capital-summary.json) · [独立核验](capital-verification.json)', '']
    if budgets:
        minimum = min(budgets, key=lambda row: float(row['required_cents']))
        rows += [f"价差机会的开仓预算每候选每分钟保留一个样本，共{len(budgets)}个；样本中最低所需资金为¥{money(float(minimum['required_cents']))}（{minimum['day']} {minimum['time']}，K={minimum['strike']}，{minimum['units']}份），当时现金权益¥{money(float(minimum['collateral_cents']))}。样本最低值不宣称全tick绝对最低值。", '',
                 '开仓预算保守地按两个方向较大值、买方权利金、预留往返费用和压力保证金计算，不预支未成交卖方权利金或尚未实现的期货有利变动。持仓后的风险检查按实际方向、实际成交和现金权益计算。', '', '[开仓资金允许/拦截样本](opening-budgets.csv)', '']
    if triggers:
        rows += ['| 风险日期 | 回放时刻（纳秒） | 可用资金（元） | 压力可用资金（元） |', '| --- | ---: | ---: | ---: |']
        for row in triggers:
            rows.append(f"| {row['day']} | {row['mono_ns']} | {money(float(row['available_cents']))} | {money(float(row['stress_available_cents']))} |")
    return rows
