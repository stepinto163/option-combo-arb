"""逐日处理真实五档CSV，生成分钟滚动对边目标；统计截止严格早于生效分钟。"""
import argparse
import csv
import json
import shutil
from pathlib import Path

import numpy as np
import pandas as pd

from market_universe import load_universe
from spread_observations import align_books, file_digest, leg_from_frame, source_path

MINUTES = list(range(570, 690)) + list(range(780, 897))
HEADER = ['day', 'second', 'strike', 'units', 'direction', 'history_day', 'history_second',
          'min_open_points', 'exit_points', 'allowed']


def read_source(item):
    """每份行情只读一次，先核对原回测清单的哈希，不接触账户凭据。"""
    path = source_path(item['path'])
    if file_digest(path) != item['sha256']:
        raise ValueError('原始行情哈希不符')
    return pd.read_csv(path)


def summarize(books, strike, day):
    """一分钟内合格价差取中位；空缺不补值，不把报价频率当成额外权重。"""
    grid = pd.DataFrame({'day': int(day), 'second': np.array(MINUTES) * 60})
    grid.index = pd.to_datetime(str(day)) + pd.to_timedelta(grid['second'], unit='s')
    if any(not len(book['time']) for book in books):
        return grid.assign(line1=np.nan, line2=np.nan, future_high=np.nan).reset_index(drop=True)
    frame = align_books(books, strike)
    frame.index = pd.to_datetime(frame['time'], unit='ms')
    for number in (1, 2):
        valid = frame[f'line{number}'].where(frame[f'flags{number}'] == 0)
        grid[f'line{number}'] = valid.resample('1min').median().reindex(grid.index)
    future = books[0]
    prices = pd.Series(np.where(future['valid'], future['ask'], np.nan),
                       index=pd.to_datetime(future['time'], unit='ms'))
    grid['future_high'] = prices.resample('1min').max().reindex(grid.index)
    return grid.reset_index(drop=True)


def rolling_rules(frame, units, settings, capital):
    """先shift再滚动，当前分钟永不进入规则；费用按历史价格估计，实际费用另记。"""
    window = settings['window_trading_days'] * len(MINUTES)
    minimum = settings['minimum_valid_minutes']
    warm = np.arange(len(frame)) >= window
    history_price = frame['future_high'].shift(1).rolling(window, min_periods=minimum).max()
    rate = capital['future_fee_rate'] + max(capital['future_fee_rate'], capital['future_close_today_rate'])
    fees = history_price * 200 * units * rate + 8 * units * capital['option_fee_cents'] / 100
    interest = capital['borrowed_cents'] / 100 * (capital['annual_rate'] + capital['funding_spread_bps'] / 10000)
    interest *= settings['funding_budget_natural_days'] / capital['day_basis']
    result = []
    for direction in (0, 1):
        history = frame[f'line{2-direction}'].shift(1).rolling(window, min_periods=minimum)
        # 对边目标向下取0.1点，开仓门槛向上取0.1点，避免舍入虚增预计收益。
        target = np.floor((history.quantile(settings['exit_quantile']) + 1e-9) * 10) / 10
        opening = np.ceil(((fees + interest) / (200 * units)
                  + settings['execution_buffer_points'] + settings['net_target_points'] - target - 1e-9) * 10) / 10
        allowed = warm & target.notna() & opening.notna()
        result.append(pd.DataFrame({'day': frame['day'], 'second': frame['second'],
            'direction': direction, 'min_open_points': opening.where(allowed, 0),
            'exit_points': target.where(allowed, 0), 'allowed': allowed.astype(int),
            'valid_minutes': history.count().fillna(0).astype(int), 'fee_budget_yuan': fees,
            'interest_budget_yuan': interest}))
    return result


def write_rules(output, statistics, settings, capital):
    """保留各份数完整分钟审计，执行表仅压缩相邻相同状态，不跨交易日继承缺行。"""
    total = 0
    archive = []
    with (output / 'rolling-filter.csv').open('w', encoding='utf-8', newline='') as stream:
        writer = csv.DictWriter(stream, HEADER, lineterminator='\n')
        writer.writeheader()
        for (strike, units), parts in sorted(statistics.items()):
            frame = pd.concat(parts, ignore_index=True)
            path = output / 'statistics' / f'K{strike}-u{units}.csv.gz'
            frame.to_csv(path, index=False, compression={'method': 'gzip', 'mtime': 0})
            archive.append(dict(path=path.relative_to(output).as_posix(), sha256=file_digest(path), rows=len(frame)))
            for rules in rolling_rules(frame, units, settings, capital):
                previous = None
                for row in rules.itertuples(index=False):
                    state = (row.day, row.min_open_points, row.exit_points, row.allowed)
                    if state == previous:
                        continue
                    previous = state
                    writer.writerow(dict(day=row.day, second=row.second, strike=strike, units=units,
                        direction=row.direction, history_day=row.day, history_second=row.second-1,
                        min_open_points=row.min_open_points, exit_points=row.exit_points, allowed=row.allowed))
                    total += 1
    return total, archive


def baseline_metadata(args):
    """旧2026报告未存合约对象；从真实清单读取，仅补本次内存元数据，不改旧报告。"""
    metadata = json.loads((args.baseline/'run-metadata.json').read_text(encoding='utf-8'))
    if not metadata.get('market_universe'):
        if not args.contract_expiry:
            raise ValueError('旧报告缺少合约身份，请显式给出--contract-expiry')
        root = source_path(metadata['inputs'][0]['path']).parent.parent.parent
        metadata['market_universe'] = load_universe(root, args.contract_expiry)
    return metadata


def prepare(args):
    """按日串行处理；每个行权价同时算1至5份，热路径只读已经核验的内存规则。"""
    baseline = baseline_metadata(args)
    settings = json.loads(args.config.read_text(encoding='utf-8'))
    if not (0 < settings['exit_quantile'] < 1 and 1 <= settings['maximum_units'] <= 5 and
            0 < settings['minimum_valid_minutes'] <= settings['window_trading_days'] * len(MINUTES)):
        raise ValueError('无效滚动窗口、分位或样本要求')
    args.output.mkdir(parents=True, exist_ok=False)
    (args.output / 'statistics').mkdir()
    universe = baseline['market_universe']
    strikes = universe.get('strikes') or list(range(universe['first_strike'], universe['last_strike']+1, 100))
    inputs = {(item['day'], item['symbol']): item for item in baseline['inputs']}
    days = sorted({item['day'] for item in baseline['inputs']})
    statistics = {(strike, units): [] for strike in strikes for units in range(1, settings['maximum_units']+1)}
    for day in days:
        raw_future = read_source(inputs[day, universe['future_symbol']])
        futures = {units: leg_from_frame(raw_future, units, baseline['quote_depth']) for units in range(1, settings['maximum_units']+1)}
        for strike in strikes:
            raw_options = [read_source(inputs[day, f"{universe['option_month']}-{kind}-{strike}"]) for kind in 'CP']
            for units in range(1, settings['maximum_units']+1):
                books = [futures[units]] + [leg_from_frame(raw, 2*units, baseline['quote_depth']) for raw in raw_options]
                statistics[strike, units].append(summarize(books, strike, day))
        print('PREPARED', day, flush=True)
    total, archives = write_rules(args.output, statistics, settings, baseline['capital_policy'])
    plan = dict(state='prepared', settings=settings, market_universe=baseline['market_universe'], baseline=str(args.baseline),
                baseline_sha256=file_digest(args.baseline / 'run-metadata.json'),
                config_sha256=file_digest(args.config), rule_sha256=file_digest(args.output / 'rolling-filter.csv'),
                rules=total, statistics=archives, source_sha256={name:file_digest(Path('tools') / name)
                for name in ['prepare_rolling_opposite.py', 'spread_observations.py']})
    (args.output / 'preparation.json').write_bytes((json.dumps(plan, ensure_ascii=False, indent=2)+'\n').encode())
    print('RULES', total, flush=True)


def rebuild_from_statistics(args):
    """规则公式调整时重用已核验分钟统计；逐件核对哈希，不再读取全部原始行情。"""
    original = json.loads((args.statistics_from/'preparation.json').read_text(encoding='utf-8'))
    baseline = baseline_metadata(args)
    settings = json.loads(args.config.read_text(encoding='utf-8'))
    assert file_digest(args.baseline/'run-metadata.json') == original['baseline_sha256']
    statistics = {}
    for item in original['statistics']:
        path = args.statistics_from/item['path']
        assert file_digest(path) == item['sha256']
        strike, units = path.name.split('.')[0].split('-u')
        if int(units) <= settings['maximum_units']:
            statistics[int(strike[1:]), int(units)] = [pd.read_csv(path)]
    args.output.mkdir(parents=True, exist_ok=False)
    (args.output/'statistics').mkdir()
    total, archives = write_rules(args.output, statistics, settings, baseline['capital_policy'])
    # 保存原分钟文件字节；浮点文本不因读写发生无意义的来源变更。
    for item in archives:
        shutil.copyfile(args.statistics_from/item['path'], args.output/item['path'])
        item['sha256'] = file_digest(args.output/item['path'])
    plan = dict(state='prepared', settings=settings, market_universe=baseline['market_universe'], baseline=str(args.baseline),
        baseline_sha256=original['baseline_sha256'], config_sha256=file_digest(args.config),
        rule_sha256=file_digest(args.output/'rolling-filter.csv'), rules=total, statistics=archives,
        statistics_origin=str(args.statistics_from), origin_manifest_sha256=file_digest(args.statistics_from/'preparation.json'),
        source_sha256={name:file_digest(Path('tools')/name) for name in ['prepare_rolling_opposite.py','spread_observations.py']})
    (args.output/'preparation.json').write_bytes((json.dumps(plan,ensure_ascii=False,indent=2)+'\n').encode())
    print('REBUILT RULES', total, flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, default=Path('docs/reports/2025-full-calendar-1.5m-open7-exit4/IM2512'))
    parser.add_argument('--config', type=Path, default=Path('configs/rolling-opposite-study.json'))
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--statistics-from', type=Path)
    parser.add_argument('--contract-expiry', help='仅用于旧报告缺少合约身份时，从真实contracts.csv确认')
    args = parser.parse_args()
    if args.statistics_from:
        rebuild_from_statistics(args)
    else:
        prepare(args)
