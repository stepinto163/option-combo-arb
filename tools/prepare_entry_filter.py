"""冻结研究参数后，逐日从既有真实源行情生成下一日入场规则；不使用当日/未来价格。"""
import argparse
import csv
import json
from pathlib import Path

import numpy as np

from spread_observations import align_books, file_digest, minute_summary, read_leg

DAY_MS = 86400000
FIELDS = ('day', 'strike', 'direction', 'history_through', 'min_open_points', 'allowed')


def summarize_day(books, strike, settings):
    """保留分钟分布和逐tick首次退出证据；日内重复信号不冒充独立试验。"""
    if any(len(book['time']) == 0 for book in books):
        return None
    frame = align_books(books, strike)
    minutes = minute_summary(frame)
    lines = [minutes[f'line{number}_median'].dropna().tolist() for number in (1, 2)]
    common = minutes[['line1_median', 'line2_median']].dropna()
    center = ((common['line1_median'] - common['line2_median']) / 2).tolist()
    records = []
    for number in (1, 2):
        reverse = 3 - number
        opening = frame[(frame[f'flags{number}'] == 0) &
                        (frame[f'line{number}'] >= settings['open_points'] - 1e-8) &
                        (frame['time'] % DAY_MS >= 34500000)]
        exits = frame.loc[(frame[f'flags{reverse}'] == 0) &
                         (frame[f'line{reverse}'] >= settings['exit_points'] - 1e-8), 'time'].to_numpy()
        origin = int(opening.iloc[0]['time']) if len(opening) else None
        after = exits[exits > origin] if origin is not None else np.array([])
        records.append(dict(origin=origin, first_exit=int(exits[0]) if len(exits) else None,
                            same_day_hit=int(after[0]) if len(after) else None))
    valid_future = books[0]['ask'][books[0]['valid'] & np.isfinite(books[0]['ask'])]
    return dict(lines=lines, center=center, observations=records,
                future_high=float(valid_future.max()) if len(valid_future) else None,
                end_ms=int(frame['time'].max()))


def matured_waits(history, direction, settings):
    """只纳入整个3自然日窗口已走完的起点；未完成观察单列，成功也不能提前纳入。"""
    cutoff = history[-1]['end_ms']
    horizon = settings['wait_natural_days'] * DAY_MS
    trials, hits, censored = 0, 0, 0
    for index, item in enumerate(history):
        observation = item['observations'][direction]
        origin = observation['origin']
        if origin is None:
            continue
        if origin + horizon > cutoff:
            censored += 1
            continue
        trials += 1
        exits = [observation['same_day_hit']]
        exits += [later['observations'][direction]['first_exit'] for later in history[index + 1:]]
        hits += any(value is not None and origin < value <= origin + horizon for value in exits)
    return trials, hits, censored


def make_rule(history, direction, settings, capital):
    """相对位置、近期中心变化、历史退出等待和费息空间同时满足才放行。"""
    required = settings['minimum_valid_minutes_per_day']
    if any(item is None or min(map(len, item['lines'])) < required or not item['center'] for item in history):
        return dict(allowed=0, min_open_points=settings['open_points'], reason='insufficient_quotes')
    own = np.concatenate([item['lines'][direction] for item in history])
    reverse = np.concatenate([item['lines'][1 - direction] for item in history])
    recent = settings['recent_days']
    old_center = np.concatenate([item['center'] for item in history[:-recent]])
    new_center = np.concatenate([item['center'] for item in history[-recent:]])
    shift = abs(float(np.median(new_center) - np.median(old_center)))
    band = max(settings['minimum_center_band_points'], float(np.quantile(old_center, .9) - np.quantile(old_center, .1)))
    trials, hits, censored = matured_waits(history, direction, settings)
    exit_reference = min(settings['exit_points'], float(np.quantile(reverse, settings['exit_quantile'])))
    future = max(item['future_high'] for item in history)
    # 同价估计未来手续费，并按整笔贷款3自然日计息；不是实际平仓费用的保证上界。
    fee = future * 200 * (capital['future_fee_rate'] + max(capital['future_fee_rate'], capital['future_close_today_rate']))
    fee += 8 * capital['option_fee_cents'] / 100
    interest = capital['borrowed_cents'] / 100 * (capital['annual_rate'] + capital['funding_spread_bps'] / 10000)
    interest *= settings['wait_natural_days'] / capital['day_basis']
    threshold = max(settings['open_points'], float(np.quantile(own, settings['entry_quantile'])),
                    (fee + interest + settings['safety_yuan']) / 200 - exit_reference)
    # 向上取到0.1点，避免舍入降低门槛；统计按一份组合，实际批量仍重新估值。
    threshold = float(np.ceil((threshold - 1e-9) * 10) / 10)
    reasons = []
    if shift > band:
        reasons.append('center_shift')
    if trials < settings['minimum_matured_origins']:
        reasons.append('insufficient_waits')
    elif hits / trials < settings['minimum_hit_fraction']:
        reasons.append('slow_exit')
    return dict(allowed=int(not reasons), min_open_points=threshold, reason=';'.join(reasons) or 'eligible',
                entry_quantile=float(np.quantile(own, settings['entry_quantile'])), exit_reference=exit_reference,
                center_shift=shift, center_band=band, matured_origins=trials, hit_origins=hits,
                censored_origins=censored, fee_estimate_yuan=fee, interest_budget_yuan=interest)


def prepare(args):
    """每天先落当天规则，随后才读当天价格；来源哈希和完整规则理由一并归档。"""
    metadata = json.loads((args.baseline / 'run-metadata.json').read_text(encoding='utf8'))
    settings = json.loads(args.config.read_text(encoding='utf8'))
    if not 1 <= settings['recent_days'] < settings['window_days'] <= settings['warmup_days']:
        raise ValueError('窗口长度必须覆盖近期/较早两段，观察期不能短于统计窗口')
    args.output.mkdir(parents=True, exist_ok=False)
    plan = dict(settings=settings, baseline=str(args.baseline), baseline_sha256=file_digest(args.baseline / 'run-metadata.json'),
                config_sha256=file_digest(args.config), source_sha256={name: file_digest(Path(__file__).parent / name)
                for name in ('prepare_entry_filter.py', 'spread_observations.py')},
                scope='IM2512三组固定对照；既已看过该季度，属于回顾性研究，不宣称未见样本验证', state='running')
    (args.output / 'experiment-plan.json').write_text(json.dumps(plan, ensure_ascii=False, indent=2), encoding='utf8')
    universe = metadata['market_universe']
    strikes = universe.get('strikes') or list(range(universe['first_strike'], universe['last_strike'] + 1, 100))
    inputs = {(item['day'], item['symbol']): item for item in metadata['inputs']}
    days = sorted({item['day'] for item in metadata['inputs']})
    history = {strike: [] for strike in strikes}
    rules, warmup, diagnostics, archive = [], [], [], []
    for index, day in enumerate(days):
        through = int(days[index - 1]) if index else 0
        for strike in strikes:
            for direction in (0, 1):
                base = dict(day=int(day), strike=strike, direction=direction, history_through=through)
                ready = index >= settings['warmup_days']
                warmup.append(dict(base, min_open_points=settings['open_points'], allowed=int(ready)))
                values = make_rule(history[strike][-settings['window_days']:], direction, settings, metadata['capital_policy']) if ready else dict(
                    allowed=0, min_open_points=settings['open_points'], reason='warmup')
                rules.append(dict(base, **{key: values[key] for key in ('min_open_points', 'allowed')}))
                diagnostics.append(dict(base, **values))
        future = read_leg(inputs[day, universe['future_symbol']], 1, metadata['quote_depth'])
        for strike in strikes:
            symbols = [f"{universe['option_month']}-{kind}-{strike}" for kind in ('C', 'P')]
            books = [future] + [read_leg(inputs[day, symbol], 2, metadata['quote_depth']) for symbol in symbols]
            summary = summarize_day(books, strike, settings)
            history[strike].append(summary)
            archive.append(dict(day=day, strike=strike, summary=summary))
        print(f'PREPARED {day} history_only_rules={len(strikes) * 2}', flush=True)
    for name, rows in (('rolling-filter.csv', rules), ('warmup-filter.csv', warmup)):
        with (args.output / name).open('w', newline='', encoding='utf8') as stream:
            writer = csv.DictWriter(stream, fieldnames=FIELDS, lineterminator='\n')
            writer.writeheader()
            writer.writerows(rows)
    (args.output / 'filter-diagnostics.json').write_text(json.dumps(diagnostics, ensure_ascii=False, indent=2), encoding='utf8')
    import gzip
    with gzip.open(args.output / 'historical-statistics.json.gz', 'wt', encoding='utf8') as stream:
        json.dump(archive, stream, ensure_ascii=False, separators=(',', ':'))
    plan.update(state='prepared', rules_sha256={name: file_digest(args.output / name) for name in
                ('rolling-filter.csv', 'warmup-filter.csv', 'filter-diagnostics.json', 'historical-statistics.json.gz')})
    (args.output / 'experiment-plan.json').write_text(json.dumps(plan, ensure_ascii=False, indent=2), encoding='utf8')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--config', type=Path, default=Path('configs/entry-filter-study.json'))
    prepare(parser.parse_args())
