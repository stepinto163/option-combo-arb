"""CSV回放测试共用的确定性盘口生成器，仅用于离线用例。"""
import csv

HEADER = ['trade_date', 'symbol', 'exch_time', 'price', 'volume', 'turnover', 'position']
HEADER += [f'{side}_{field}_{level}' for field in ('price', 'volume')
           for side in ('bid', 'ask') for level in range(1, 6)]


def fixture(root, day, times, closing=False, future_price=8700, target=8700):
    folder = root / 'week' / str(day)
    folder.mkdir(parents=True, exist_ok=True)
    symbols = ['IM2606'] + [f'MO2606-{side}-{strike}' for strike in range(7600, 9501, 100) for side in 'CP']
    for symbol in symbols:
        with (folder / f'{symbol}.csv').open('w', encoding='utf8', newline='') as handle:
            writer = csv.writer(handle)
            writer.writerow(HEADER)
            for index, time in enumerate(times):
                future = symbol == 'IM2606'
                call = '-C-' in symbol
                selected = symbol in (f'MO2606-C-{target}', f'MO2606-P-{target}')
                strike = 8700 if future else int(symbol.rsplit('-', 1)[1])
                bid = future_price * 10 if future else 12000 + ((future_price - strike) * 10 if call else 0)
                if selected:
                    bid = (3062 if call else 2998) if not closing or index < 2 else 3000
                    if call:
                        bid += (future_price - target) * 10
                ask = bid + 2
                day_text = str(day)
                timestamp = f'{day_text[:4]}-{day_text[4:6]}-{day_text[6:]} {time}'
                row = [day, symbol, timestamp, str(future_price) if future else str(bid / 10), index + 1, (index + 1) * 10000, 100]
                row += [f'{(bid - 2 * level) / 10:.1f}' for level in range(5)]
                row += [f'{(ask + 2 * level) / 10:.1f}' for level in range(5)]
                row += [2] * 10
                writer.writerow(row)
    return folder
