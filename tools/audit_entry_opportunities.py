"""独立审计历史筛选在每日ATM窗口中的真实价差机会；统计不是成交或收益。"""
import argparse
import csv
import json
from pathlib import Path

from spread_observations import read_leg, align_books, file_digest


def rows(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def audit(baseline, output):
    """仅重建统计规则允许且落在真实每日ATM五档内的三腿，控制读取量。"""
    metadata = json.loads((baseline / 'run-metadata.json').read_text(encoding='utf8'))
    inputs = {(item['day'], item['symbol']): item for item in metadata['inputs']}
    atm = {row['day']: int(row['proxy_atm']) for row in rows(baseline / 'daily.csv')}
    universe = metadata['market_universe']
    eligible = [row for row in rows(output / 'rolling-filter.csv') if row['allowed'] == '1']
    selected = [row for row in eligible if abs(int(row['strike']) - atm[row['day']]) <= 200]
    detail = []
    previous_day, future = None, None
    for row in selected:
        day, strike = row['day'], int(row['strike'])
        if previous_day != day:
            future = read_leg(inputs[day, universe['future_symbol']], 1, metadata['quote_depth'])
            previous_day = day
        books = [future] + [read_leg(inputs[day, f"{universe['option_month']}-{kind}-{strike}"], 2, metadata['quote_depth']) for kind in 'CP']
        frame = align_books(books, strike)
        number = int(row['direction']) + 1
        valid = frame[(frame[f'flags{number}'] == 0) & (frame['time'] % 86400000 < 53400000)]
        threshold = float(row['min_open_points'])
        passed = valid[valid[f'line{number}'] >= threshold - 1e-8]
        detail.append(dict(day=day, strike=strike, direction=row['direction'], threshold=threshold,
                           valid_observations=len(valid), maximum_line=float(valid[f'line{number}'].max()) if len(valid) else None,
                           qualified_observations=len(passed), first_qualified_ms=int(passed.iloc[0]['time']) if len(passed) else None))
    result = dict(statistically_allowed_rules=len(eligible), within_daily_atm_rules=len(selected),
                  qualified_observations=sum(row['qualified_observations'] for row in detail), detail=detail,
                  scope='同毫秒末张合并的真实观察；09:30—14:50连续交易范围，不冒充逐事件模拟成交。与核心共用原每日代理ATM。',
                  source_sha256=file_digest(Path(__file__)), filter_sha256=file_digest(output / 'rolling-filter.csv'))
    (output / 'opportunity-audit.json').write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf8')
    print({key: result[key] for key in ('statistically_allowed_rules', 'within_daily_atm_rules', 'qualified_observations')})


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    audit(args.baseline, args.output)
