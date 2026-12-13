"""开仓经济账单：事前信号判断与事后成交复核分开，不用退出结果生成门槛。"""
import csv
import gzip
import math
from collections import defaultdict
from datetime import datetime
from decimal import Decimal, ROUND_HALF_UP
from pathlib import Path

from spread_observations import file_digest, source_path


def records(path):
    opener = gzip.open if path.suffix == '.gz' else open
    with opener(path, 'rt', encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def moment(day, clock):
    # 无时区的交易所本地时间做差，避免Windows/Ubuntu时区偏移。
    return datetime.fromisoformat(day + 'T' + clock)


def signs(direction, units):
    sign = 1 if direction == 'sell_synthetic' else -1
    return [sign * units, -sign * 2 * units, sign * 2 * units]


def money_round(value):
    return float(Decimal(str(value)).quantize(Decimal('.01'), rounding=ROUND_HALF_UP))


def economics(prices, quantities, strike, start, expiry, entry_fees, config):
    """三腿同结算基准的名义恒等式；融资及费用另计，不把毛收益当净锁定利润。"""
    future, call, put = prices
    units = abs(quantities[0])
    days = (expiry - start).total_seconds() / 86400
    if days <= 0:
        raise ValueError('开仓时间必须早于到期')
    premium_in = sum(-q * p * 100 for q, p in zip(quantities[1:], prices[1:]) if q < 0)
    premium_out = sum(q * p * 100 for q, p in zip(quantities[1:], prices[1:]) if q > 0)
    premium_net = premium_in - premium_out
    terminal = quantities[0] * 200 * (strike - future) + premium_net
    daily_interest = config['borrowed_yuan'] * config['annual_rate'] / config['day_basis']
    interest = daily_interest * days
    delivery_reserve = future * 200 * units * config['future_delivery_rate']
    delivery_reserve += units * config['exercise_contracts_reserved_per_unit'] * config['option_exercise_yuan_per_contract']
    upper = terminal - entry_fees - interest
    net = upper - delivery_reserve
    headroom = terminal - entry_fees - delivery_reserve
    classification = 'upper_negative' if upper < -1e-8 else 'fee_scenario_negative' if net < -1e-8 else 'positive_unverified'
    return dict(prices=prices, quantities=quantities, future_notional_yuan=future * 200 * units,
                premium_in_yuan=premium_in, premium_out_yuan=premium_out, premium_net_yuan=premium_net,
                remaining_days=days, entry_spread=terminal/(200*units), terminal_gross_yuan=terminal,
                opening_fee_yuan=entry_fees, delivery_fee_reserve_yuan=delivery_reserve,
                daily_interest_yuan=daily_interest, interest_to_expiry_yuan=interest,
                net_upper_before_delivery_yuan=upper, net_scenario_yuan=net, classification=classification,
                break_even_days=max(0, headroom / daily_interest) if daily_interest else None,
                max_supported_borrowing_yuan=max(0, headroom * config['day_basis'] / (config['annual_rate'] * days)) if config['annual_rate'] else None,
                required_entry_points=(entry_fees + delivery_reserve + interest)/(200*units))


def decision_prices(decision):
    future = float(decision['future_cost_units']) / (10 * int(decision['future_target']))
    call = float(decision['call_cost_units']) / (10 * int(decision['option_target']))
    put = float(decision['put_cost_units']) / (10 * int(decision['option_target']))
    return [future, call, put]


def opening_fees(prices, quantities, policy):
    return money_round(prices[0] * abs(quantities[0]) * 200 * policy['future_fee_rate']) + sum(abs(q) for q in quantities[1:]) * policy['option_fee_cents']/100


def vwap(quote, side, quantity):
    remaining, cost = quantity, 0.0
    for level in range(1, 6):
        take = min(remaining, max(0, int(quote[f'{side}_volume_{level}'])))
        if take:
            cost += take * float(quote[f'{side}_price_{level}'])
            remaining -= take
    if remaining:
        raise ValueError('真实盘口数量不足')
    return cost / quantity


def quote_at_entries(metadata, requests):
    """每个源CSV流式读一次，仅保存各开仓时点前最后的真实盘口，不读未来作判断。"""
    inputs = {(row['day'], row['instrument']):row for row in metadata['inputs']}
    grouped, result, evidence = defaultdict(list), {}, []
    for identity, day, clock, instrument in requests:
        grouped[day, instrument].append((moment(day, clock), identity))
    for key, values in grouped.items():
        item = inputs[key]
        path = source_path(item['path'])
        if file_digest(path) != item['sha256']:
            raise ValueError('行情来源哈希变化')
        targets = sorted(values)
        index, previous = 0, None
        with path.open(encoding='utf-8-sig', newline='') as stream:
            for quote in csv.DictReader(stream):
                time = datetime.fromisoformat(quote['exch_time'])
                while index < len(targets) and targets[index][0] < time:
                    if previous is None:
                        raise ValueError('开仓前缺少真实盘口')
                    result[targets[index][1], key[1]] = previous
                    index += 1
                if index == len(targets):
                    break
                previous = quote
        for _, identity in targets[index:]:
            if previous is None:
                raise ValueError('空盘口文件')
            result[identity, key[1]] = previous
        evidence.append(dict(path=item['path'], sha256=item['sha256']))
    return result, evidence


def signal_margin(prices, quantities, strike, quotes, policy, collateral_before, fees):
    """按已知盘口估算建齐后当前及上下10%压力资金；不是未来保证金路径保证。"""
    underlying = (float(quotes[0]['bid_price_1']) + float(quotes[0]['ask_price_1'])) / 2
    marks = [float(q['bid_price_1'] if n > 0 else q['ask_price_1']) for q, n in zip(quotes, quantities)]
    premium_net = -sum(n*p*100 for n, p in zip(quantities[1:], prices[1:]))
    cash = collateral_before + premium_net - fees + quantities[0]*200*(marks[0]-prices[0])
    def margin(values, spot, multiplier):
        future = abs(quantities[0])*values[0]*200*policy['future_margin_rate']*multiplier
        option = 0
        rate = policy['option_margin_rate']*multiplier
        for leg in (1, 2):
            if quantities[leg] >= 0:
                continue
            otm = max(0, strike-spot if leg == 1 else spot-strike)
            floor = policy['option_floor']*(spot if leg == 1 else strike)*rate
            option += -quantities[leg]*100*(values[leg]+max(spot*rate-otm, floor))
        return future, option
    future, option = margin(marks, underlying, 1)
    scenarios = []
    for move in (-policy['stress_move'], policy['stress_move']):
        spot = underlying*(1+move)
        values = [marks[0]+spot-underlying]
        for leg in (1, 2):
            intrinsic = max(0, underlying-strike if leg == 1 else strike-underlying)
            changed = max(0, spot-strike if leg == 1 else strike-spot)
            values.append(changed+max(0, marks[leg]-intrinsic)*policy['stress_time_value_multiplier'])
        stressed_margin = sum(margin(values, spot, policy['stress_margin_multiplier']))
        stressed_cash = cash+quantities[0]*200*(spot-underlying)
        scenarios.append(dict(move=move, margin_yuan=stressed_margin, cash_yuan=stressed_cash,
                              available_yuan=stressed_cash-stressed_margin))
    return dict(underlying_proxy=underlying, marks=marks, future_margin_yuan=future, option_margin_yuan=option,
                cash_after_yuan=cash, available_yuan=cash-future-option,
                stress_min_available_yuan=min(s['available_yuan'] for s in scenarios), stress=scenarios)


def actual_opening(cycle, fills, instruments, quantities, expiry, config):
    """事后仅确认真正建齐的仓位；缺腿曾累计成交够数也不能冒充持有完整组合。"""
    opening = [f for f in fills if f['session']==cycle['session'] and f['offset']=='0']
    leg_fills = [[f for f in opening if f['instrument']==instrument] for instrument in instruments]
    expected_sides = ['buy' if quantity>0 else 'sell' for quantity in quantities]
    complete = cycle['reached_holding']=='1' and all(sum(int(f['quantity']) for f in leg)==abs(q) and all(f['side']==side for f in leg) for leg,q,side in zip(leg_fills,quantities,expected_sides))
    if not complete:
        return dict(complete=False, reason='未完整建仓，不套用三腿到期收益', opening_fills=opening)
    prices = [sum(float(f['price_points'])*int(f['quantity']) for f in leg)/abs(q) for leg,q in zip(leg_fills, quantities)]
    end = max(moment(f['day'], f['time']) for f in opening)
    first_close = min(moment(f['day'],f['time']) for f in fills if f['session']==cycle['session'] and f['offset']!='0')
    if end > first_close:
        raise ValueError('开仓和平仓重叠，不能当作完整建齐成本')
    fees = sum(int(f['fee_cents']) for f in opening)/100
    value = economics(prices,quantities,int(cycle['strike']),end,expiry,fees,config)
    value.update(complete=True, completed_at=end.isoformat(sep=' '), opening_fills=opening)
    return value
