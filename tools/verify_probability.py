"""独立从源CSV重建概率、随机数、流动性预算和逐笔模拟成交；不验证模型的实盘校准。"""
import csv
import math
from decimal import Decimal
from pathlib import Path
from backtest_config import latency_nanoseconds
from depth_stress import stressed_row

MASK = (1 << 64) - 1


def mix(value):
    value = (value + 0x9e3779b97f4a7c15) & MASK
    value = ((value ^ (value >> 30)) * 0xbf58476d1ce4e5b9) & MASK
    value = ((value ^ (value >> 27)) * 0x94d049bb133111eb) & MASK
    return value ^ (value >> 31)


def draw(seed, previous, instrument, side, slot, shared):
    uniform = lambda value: (mix(value) >> 11) / 9007199254740992
    base = seed ^ previous ^ mix(slot)
    local = base ^ mix(instrument * 2 + (0 if side == 'buy' else 1))
    return uniform(base) if uniform(local ^ 0xa0761d6478bd642f) < shared else uniform(local ^ 0xe7037ed1a0b428db)


def verify_probability(output, metadata, fills, submitted, canceled):
    latency_ns = latency_nanoseconds(metadata['latency_ms'])
    with (output / 'probabilities.csv').open(encoding='utf8', newline='') as handle:
        attempts = list(csv.DictReader(handle))
    wanted = {}
    for row in attempts:
        for field in ('previous_ns', 'next_ns'):
            timestamp = int(row[field])
            if timestamp:
                wanted.setdefault((row['day'], row['instrument']), set()).add(timestamp)
    source = {}
    days = sorted({item['day'] for item in metadata['inputs']})
    for item in metadata['inputs']:
        key = (item['day'], item['instrument'])
        if key not in wanted:
            continue
        base = (days.index(item['day']) + 1) * 86400 * 1_000_000_000
        with Path(item['path']).open(encoding='utf-8-sig', newline='') as handle:
            for row in csv.DictReader(handle):
                stamp = row['exch_time']
                seconds = int(stamp[11:13]) * 3600 + int(stamp[14:16]) * 60 + int(stamp[17:19])
                timestamp = base + seconds * 1_000_000_000 + int(stamp[20:26]) * 1000
                if timestamp in wanted[key]:
                    source[(*key, timestamp)] = stressed_row(row, metadata.get('depth_retained_percent', 100))
    claimed = {}
    matched = {}
    seen = set()
    sampled = 0
    statuses = {}
    weight = metadata['loss_weight']
    shared = metadata['shared_fraction']
    for attempt in attempts:
        statuses[attempt['status']] = statuses.get(attempt['status'], 0) + 1
        day, instrument, side = attempt['day'], attempt['instrument'], attempt['side']
        previous_ns, next_ns, now = (int(attempt[field]) for field in ('previous_ns', 'next_ns', 'mono_ns'))
        key = (attempt['session'], attempt['reference'])
        order = submitted[key]
        level = int(attempt.get('level', 1))
        depth = metadata.get('quote_depth', 1)
        if not 1 <= level <= depth:
            raise ValueError('概率证据越过配置的可见/可交易深度')
        identity = (*key, previous_ns, level)
        if identity in seen:
            raise ValueError('同一委托在同一前盘口重复抽样')
        seen.add(identity)
        if instrument != order['instrument'] or side != order['side'] or now < int(order['mono_ns']) + latency_ns or now >= canceled.get(key, 2**64):
            raise ValueError('概率尝试身份或有效时段不符')
        previous = source[day, instrument, previous_ns]
        market_side = 'ask' if side == 'buy' else 'bid'
        price = Decimal(previous[f'{market_side}_price_{level}'] or '0')
        top_quantity = int(previous[f'{market_side}_volume_{level}'])
        preceding_quantity = sum(int(previous[f'{market_side}_volume_{index}']) for index in range(1, level))
        def session(timestamp):
            seconds = timestamp // 1_000_000_000 % 86400
            return 1 if 34200 <= seconds < 41400 else 2 if 46800 <= seconds < 53820 else 0
        status = 'sampled'
        limit = Decimal(order['limit_points'])
        following = source.get((day, instrument, next_ns))
        if not session(previous_ns) or not int(previous['bid_volume_1']) or not int(previous['ask_volume_1']) or previous_ns > now:
            status = 'invalid_previous'
        elif (side == 'buy' and price > limit) or (side == 'sell' and price < limit):
            status = 'limit_not_marketable'
        elif (not next_ns or next_ns <= previous_ns or now >= next_ns or session(next_ns) != session(previous_ns)
              or not following or not int(following['bid_volume_1']) or not int(following['ask_volume_1'])):
            status = 'missing_bracket'
        elif next_ns - previous_ns > metadata['max_bridge_gap_ms'] * 1_000_000:
            status = 'gap_too_long'
        if status != attempt['status']:
            raise ValueError(f'概率尝试状态与源盘口不一致: {status}/{attempt["status"]}')
        if status != 'sampled':
            if int(attempt['filled']) or int(attempt['allocated']):
                raise ValueError('无效插值区间产生了成交或消耗')
            continue
        sampled += 1
        following = source[day, instrument, next_ns]
        retained = 0
        # 旧证据没有level列，当时后盘口固定看五档；新版本严格遵循同一深度配置。
        following_depth = depth if 'level' in attempt else 5
        for next_level in range(1, following_depth + 1):
            size = int(following[f'{market_side}_volume_{next_level}'])
            if not size:
                continue
            next_price = Decimal(following[f'{market_side}_price_{next_level}'])
            if (side == 'buy' and next_price <= price) or (side == 'sell' and next_price >= price):
                retained += size
        retention = min(1, max(0, retained - preceding_quantity) / top_quantity)
        spread = max(Decimal('.2'), Decimal(previous['ask_price_1']) - Decimal(previous['bid_price_1']))
        adverse = float(max(Decimal(0), (Decimal(following[f'{market_side}_price_1']) - price) * (1 if side == 'buy' else -1)) / spread)
        elapsed = (now - previous_ns) / (next_ns - previous_ns)
        probability = retention + (1 - retention) * (1 - elapsed) * math.exp(-weight * elapsed * (adverse + 1 - retention))
        budget_key = (day, instrument, side, previous_ns, level)
        start = claimed.get(budget_key, 0)
        slot_start = preceding_quantity + start
        available = top_quantity - start
        previous_fills = matched.get(key, 0)
        remaining = int(order['quantity']) - previous_fills
        allocated = min(available, remaining)
        full_probability = probability ** remaining if allocated == remaining else 0
        for field, expected in [('retention', retention), ('adverse', adverse), ('elapsed_fraction', elapsed),
                                ('unit_probability', probability), ('full_probability', full_probability)]:
            if not math.isclose(float(attempt[field]), expected, rel_tol=1e-12, abs_tol=1e-12):
                raise ValueError(f'独立概率公式核对失败: {field}')
        if (int(attempt['slot_start']), int(attempt['available']), int(attempt['allocated'])) != (slot_start, available, allocated):
            raise ValueError('同一盘口流动性被重复消费或预算不符')
        draws = [draw(metadata['seed'], previous_ns, int(instrument), side, slot, shared) for slot in range(slot_start, slot_start + allocated)]
        reported_draws = [float(item) for item in attempt['draws'].split(';') if item]
        if len(draws) != len(reported_draws) or any(abs(a - b) > 1e-15 for a, b in zip(draws, reported_draws)):
            raise ValueError('独立随机数重建失败')
        filled = sum(value < probability for value in draws)
        if filled != int(attempt['filled']) or Decimal(attempt['price_points']) != price:
            raise ValueError('概率抽样或成交价不符')
        claimed[budget_key] = start + allocated
        matched[key] = previous_fills + filled
        corresponding = [fill for fill in fills if (fill['session'], fill['reference'], int(fill['mono_ns'])) == (*key, now)
                         and Decimal(fill['price_points']) == price]
        if filled:
            if len(corresponding) != 1 or int(corresponding[0]['quantity']) != filled or Decimal(corresponding[0]['price_points']) != price:
                raise ValueError('概率证据没有对应唯一成交')
        elif corresponding:
            raise ValueError('抽样未成交却出现成交回报')
    if sum(int(row['filled']) > 0 for row in attempts) != len(fills):
        raise ValueError('存在无概率证据的成交')
    return dict(attempts=len(attempts), sampled_attempts=sampled, checked_source_quotes=len(source), statuses=statuses,
                probability_formula_random_and_capacity_check='passed')
