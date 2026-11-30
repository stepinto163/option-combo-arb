"""只读审计IM/MO逐日CSV；按日释放数组，输出质量统计，不推定成交或收益。"""
import argparse
import csv
import hashlib
import io
import json
from pathlib import Path

import numpy as np


HEADER = ['trade_date', 'symbol', 'exch_time', 'price', 'volume', 'turnover', 'position']
HEADER += [f'{side}_{field}_{level}' for field in ('price', 'volume')
           for side in ('bid', 'ask') for level in range(1, 6)]
OPEN = 34_200_000_000
BREAK = 41_400_000_000
RESUME = 46_800_000_000
CLOSE = 54_000_000_000
OPTION_AUCTION = 53_820_000_000


def count(mask):
    return int(np.count_nonzero(mask))


def histogram(values):
    keys, counts = np.unique(values, return_counts=True)
    return {str(int(key)): int(value) for key, value in zip(keys, counts)}


def quantiles(values):
    values = values[np.isfinite(values)]
    if not len(values):
        return None
    return dict(zip(('min', 'p50', 'p95', 'p99', 'max'),
                    map(float, np.quantile(values, [0, .5, .95, .99, 1]))))


def weighted_cost(prices, sizes, quantity):
    # 价格统一转为0.1点整数，目标量不足时保留无效标记，不以缺失价补零。
    available = np.where(np.isfinite(sizes) & (sizes > 0), sizes, 0)
    before = np.cumsum(available, axis=1) - available
    take = np.minimum(available, np.maximum(quantity - before, 0))
    scaled = np.rint(np.nan_to_num(prices, nan=0) * 10)
    cost = np.sum(scaled * take, axis=1)
    enough = available.sum(axis=1) >= quantity
    return cost, enough


def audit_file(path):
    raw = path.read_bytes()
    rows = list(csv.reader(io.StringIO(raw.decode('utf-8-sig'))))
    if not rows or rows.pop(0) != HEADER:
        raise ValueError(f'CSV字段不符合约定: {path}')
    if not rows or any(len(row) != len(HEADER) for row in rows):
        raise ValueError(f'空文件或行字段数错误: {path}')
    day = path.parent.name
    symbol = path.stem
    stamps = np.array([row[2] for row in rows], dtype='datetime64[us]')
    midnight = np.datetime64(f'{day[:4]}-{day[4:6]}-{day[6:]}', 'us')
    times = (stamps - midnight).astype(np.int64)
    numbers = np.asarray([[value if value else 'nan' for value in row[3:]] for row in rows], dtype=float)
    bp, ap, bv, av = (numbers[:, 4:9], numbers[:, 9:14], numbers[:, 14:19], numbers[:, 19:24])
    n = len(rows)
    stats = dict(file=path.name, day=day, symbol=symbol, rows=n, bytes=len(raw),
                 sha256=hashlib.sha256(raw).hexdigest(), first=rows[0][2], last=rows[-1][2],
                 wrong_date=sum(row[0] != day for row in rows),
                 wrong_symbol=sum(row[1] != symbol for row in rows),
                 nat=count(np.isnat(stamps)),
                 outside_sessions=count(~(((times >= OPEN) & (times <= BREAK)) |
                                          ((times >= RESUME) & (times <= CLOSE)))))
    stats['missing_by_column'] = dict(zip(HEADER[3:], map(int, np.isnan(numbers).sum(axis=0))))
    stats['nonfinite_nonmissing'] = count(np.isinf(numbers))
    stats['duplicate_timestamps'] = n - len(np.unique(times))
    stats['duplicate_records'] = n - len(set(tuple(row) for row in rows))
    delta = np.diff(times)
    stats['time_reversals'] = count(delta < 0)
    same_session = ((times[:-1] <= BREAK) & (times[1:] <= BREAK)) | ((times[:-1] >= RESUME) & (times[1:] >= RESUME))
    intra = delta[same_session & (delta > 0)]
    stats['interval_us'] = histogram(intra)
    stats['timestamp_phase_us'] = histogram(times % 1_000_000)
    stats['intrasession_gaps_gt_500ms'] = count(intra > 500_000)
    stats['intrasession_gaps_gt_1s'] = count(intra > 1_000_000)
    stats['intrasession_max_gap_ms'] = float(intra.max() / 1000) if len(intra) else None
    continuous = ((times >= OPEN) & (times <= BREAK)) | ((times >= RESUME) & (times < OPTION_AUCTION))
    # 三腿共同连续竞价窗口；期权14:57后的记录单独保留，不当作即时可成交盘口。
    stats['common_continuous_rows'] = count(continuous)
    stats['at_or_after_option_auction_rows'] = count(times >= OPTION_AUCTION)
    continuous_delta = delta[same_session & continuous[:-1] & continuous[1:] & (delta > 0)]
    stats['common_continuous_interval_us'] = histogram(continuous_delta)
    stats['common_continuous_max_gap_ms'] = float(continuous_delta.max() / 1000) if len(continuous_delta) else None
    gap_indexes = np.flatnonzero(same_session & (delta > 1_000_000))
    stats['gap_examples'] = [[rows[i][2], rows[i + 1][2], int(delta[i] / 1000)] for i in gap_indexes[:3]]
    stats['cumulative_volume_decreases'] = count(np.diff(numbers[:, 1]) < 0)
    stats['cumulative_turnover_decreases'] = count(np.diff(numbers[:, 2]) < -0.01)
    stats['negative_cumulative'] = count(np.any(numbers[:, 1:3] < 0, axis=1))
    stats['first_last_price'] = float(numbers[0, 0]) if np.isfinite(numbers[0, 0]) else None
    stats['first_cumulative_volume'] = float(numbers[0, 1])
    stats['first_cumulative_turnover'] = float(numbers[0, 2])
    stats['last_price_range'] = quantiles(numbers[:, 0])
    valid = np.ones(n, dtype=bool)
    for side, prices, sizes in (('bid', bp, bv), ('ask', ap, av)):
        occupied = np.isfinite(sizes) & (sizes > 0)
        bad_size = ~np.isfinite(sizes) | (sizes < 0) | (sizes != np.floor(sizes))
        bad_price = occupied & (~np.isfinite(prices) | (prices <= 0) | (prices > 1e8))
        orphan_price = ~occupied & np.isfinite(prices) & (prices != 0)
        hole = occupied & (np.cumsum(~occupied, axis=1) > 0)
        ordered_pair = occupied[:, 1:] & occupied[:, :-1]
        inversion = ordered_pair & ((np.diff(prices, axis=1) >= 0) if side == 'bid' else (np.diff(prices, axis=1) <= 0))
        off_tick = occupied & (np.abs(prices * 5 - np.rint(prices * 5)) > 1e-6)
        stats[f'{side}_depth'] = histogram(occupied.sum(axis=1))
        for name, mask in [('bad_size', bad_size), ('bad_price', bad_price), ('orphan_price', orphan_price),
                           ('hole', hole), ('inversion', inversion), ('off_0p2_grid', off_tick)]:
            stats[f'{side}_{name}_rows'] = count(np.any(mask, axis=1))
        valid &= occupied[:, 0] & ~np.any(bad_size | bad_price | hole | off_tick, axis=1) & ~np.any(inversion, axis=1)
    stats['crossed'] = count((bv[:, 0] > 0) & (av[:, 0] > 0) & (bp[:, 0] > ap[:, 0]))
    stats['locked'] = count((bv[:, 0] > 0) & (av[:, 0] > 0) & (bp[:, 0] == ap[:, 0]))
    valid &= bp[:, 0] <= ap[:, 0]
    valid &= np.isfinite(numbers[:, 1]) & np.isfinite(numbers[:, 2])
    stats['valid_book_rows'] = count(valid)
    stats['spread_points'] = quantiles((ap[:, 0] - bp[:, 0])[valid])
    stats['spread_gt_100_points'] = count(valid & ((ap[:, 0] - bp[:, 0]) > 100))
    qty = 1 if symbol.startswith('IM') else 2
    bid_cost, bid_enough = weighted_cost(bp, bv, qty)
    ask_cost, ask_enough = weighted_cost(ap, av, qty)
    stats['both_top_target_sufficient'] = count(valid & (bv[:, 0] >= qty) & (av[:, 0] >= qty))
    stats['both_depth_target_sufficient'] = count(valid & bid_enough & ask_enough)
    sample = dict(t=times, valid=valid, bid=bid_cost, ask=ask_cost,
                  bid_enough=bid_enough, ask_enough=ask_enough,
                  bid_top=bv[:, 0] >= qty, ask_top=av[:, 0] >= qty)
    return stats, sample


def aligned_pair(future, call, put, strike, skew_us=100_000, continuous_only=False):
    # 使用三腿时间戳并集，只向后取最近已知记录；同时间批处理避免伪造跨合约顺序。
    timeline = np.unique(np.concatenate([feed['t'] for feed in (future, call, put)]))
    if continuous_only:
        timeline = timeline[((timeline >= OPEN) & (timeline <= BREAK)) |
                            ((timeline >= RESUME) & (timeline < OPTION_AUCTION))]
    feeds = (future, call, put)
    indexes = [np.searchsorted(feed['t'], timeline, side='right') - 1 for feed in feeds]
    present = np.logical_and.reduce([index >= 0 for index in indexes])
    indexes = [np.maximum(index, 0) for index in indexes]
    source_times = np.array([feed['t'][index] for feed, index in zip(feeds, indexes)])
    aligned = present & (source_times.max(axis=0) - source_times.min(axis=0) <= skew_us)
    valid = aligned & np.logical_and.reduce([feed['valid'][index] for feed, index in zip(feeds, indexes)])
    result = dict(timestamps=len(timeline), all_present=count(present), aligned_100ms=count(aligned),
                  exact_same_time=count(present & (source_times.max(axis=0) == source_times.min(axis=0))),
                  valid_aligned=count(valid))
    f, c, p = indexes
    # F1/C2/P2，成本单位0.1点；Line以分子/2表示，避免加权均价舍入。
    for label, buy_synthetic in [('sell_synthetic', False), ('buy_synthetic', True)]:
        if buy_synthetic:
            numerator = future['bid'][f] * 2 - strike * 20 - call['ask'][c] + put['bid'][p]
            enough = future['bid_enough'][f] & call['ask_enough'][c] & put['bid_enough'][p]
            top = future['bid_top'][f] & call['ask_top'][c] & put['bid_top'][p]
        else:
            numerator = strike * 20 + call['bid'][c] - put['ask'][p] - future['ask'][f] * 2
            enough = future['ask_enough'][f] & call['bid_enough'][c] & put['ask_enough'][p]
            top = future['ask_top'][f] & call['bid_top'][c] & put['ask_top'][p]
        usable = valid & enough
        signal = usable & (numerator >= 100)
        result[label] = dict(usable=count(usable), threshold_5_points=count(signal),
                             threshold_with_top_quantity=count(signal & top),
                             max_spread_points=float(numerator[usable].max() / 20) if np.any(usable) else None)
    return result


def run(root, output, selected_day=None):
    manifest = json.loads((root / 'pull_summary.json').read_text(encoding='utf-8-sig'))
    with (root / 'contracts.csv').open(encoding='utf-8-sig', newline='') as handle:
        contracts = list(csv.DictReader(handle))
    expected = {item['symbol'] for item in contracts}
    paths = sorted(path for path in root.glob('*/*/*.csv') if selected_day is None or path.parent.name == selected_day)
    if not paths:
        raise ValueError('没有匹配的数据文件')
    report = dict(source=str(root.resolve()), manifest=manifest, files=[], days=[], errors=[])
    days = sorted({path.parent.name for path in paths})
    for day in days:
        daily_paths = [path for path in paths if path.parent.name == day]
        actual = {path.stem for path in daily_paths}
        day_result = dict(day=day, missing_symbols=sorted(expected - actual), unexpected_symbols=sorted(actual - expected), pairs=[])
        cached = {}
        for path in daily_paths:
            try:
                stats, values = audit_file(path)
                report['files'].append(stats)
                if stats['time_reversals'] or stats['duplicate_timestamps'] or stats['nat']:
                    report['errors'].append(dict(file=str(path.relative_to(root)), error='时间乱序/重复/缺失，禁止无声排序或选择'))
                else:
                    cached[path.stem] = values
            except (ValueError, UnicodeError, OSError) as error:
                report['errors'].append(dict(file=str(path.relative_to(root)), error=str(error)))
        future_stats = next((item for item in report['files'] if item['day'] == day and item['symbol'] == 'IM2606'), None)
        if future_stats and future_stats['first_last_price'] is not None:
            first_price = future_stats['first_last_price']
            # 仅作为覆盖检查代理，第一帧最新价不等于09:30第一笔成交价。
            atm = int(np.floor(first_price / 100 + .5) * 100)
            day_result['first_snapshot_price'] = first_price
            day_result['proxy_atm'] = atm
            day_result['proxy_atm_tie'] = abs(first_price % 100 - 50) < 1e-8
            wanted = range(atm - 200, atm + 201, 100)
            day_result['proxy_atm_window_covered'] = all(f'MO2606-{cp}-{strike}' in actual for cp in 'CP' for strike in wanted)
            for contract in contracts:
                if contract['cp'] != 'C':
                    continue
                strike = int(contract['strike'])
                symbols = ('IM2606', f'MO2606-C-{strike}', f'MO2606-P-{strike}')
                if not all(symbol in cached for symbol in symbols):
                    continue
                pair = aligned_pair(*(cached[symbol] for symbol in symbols), strike)
                pair['continuous'] = aligned_pair(*(cached[symbol] for symbol in symbols), strike, continuous_only=True)
                pair['strike'] = strike
                pair['in_proxy_atm_window'] = strike in wanted
                day_result['pairs'].append(pair)
        day_result['rows'] = sum(item['rows'] for item in report['files'] if item['day'] == day)
        report['days'].append(day_result)
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False), encoding='utf-8')
        print(f"DAY {day} files={len(daily_paths)} rows={day_result['rows']} pairs={len(day_result['pairs'])} errors={len(report['errors'])}", flush=True)
    report['totals'] = dict(files=len(report['files']), rows=sum(item['rows'] for item in report['files']),
                            bytes=sum(item['bytes'] for item in report['files']), days=len(days))
    report['manifest_matches'] = {key: report['totals'][key] == manifest[key] for key in ('files', 'rows', 'bytes')}
    output.write_text(json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False), encoding='utf-8')
    print(json.dumps(report['totals']), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--day', help='仅审计指定YYYYMMDD，清单总量比较会不匹配')
    arguments = parser.parse_args()
    run(arguments.root, arguments.output, arguments.day)
