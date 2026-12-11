"""读取录制合约清单，显式给出到期日；不伪装为旧月份或平移行权价。"""
import csv
import datetime as dt
import re


def load_universe(root, expiry):
    if expiry is None:
        return None
    with (root / 'contracts.csv').open(encoding='utf-8-sig', newline='') as stream:
        rows = list(csv.DictReader(stream))
    futures = [row['symbol'] for row in rows if row['type'] == 'future']
    if len(futures) != 1 or not re.fullmatch(r'IM\d{4}', futures[0]):
        raise ValueError('合约清单必须包含唯一IM期货')
    future = futures[0]
    month = 'MO' + future[2:]
    strikes = sorted({int(row['strike']) for row in rows if row['type'] == 'option'})
    if len(strikes) < 5 or strikes[0] <= 0 or any(strike % 100 for strike in strikes):
        raise ValueError('行权价须包含至少五档有效100点整数价位')
    symbols = [future] + [f'{month}-{side}-{strike}' for strike in strikes for side in 'CP']
    if sorted(row['symbol'] for row in rows) != sorted(symbols):
        raise ValueError('合约缺失、重复或不是同月份IM/MO')
    for row in rows:
        if row['type'] == 'option' and row['symbol'] != f"{month}-{row['cp']}-{int(row['strike'])}":
            raise ValueError('合约身份与行权价/方向不一致')
    date = dt.date.fromisoformat(str(expiry))
    if date.strftime('%y%m') != future[2:]:
        raise ValueError('到期月份与合约月份不同')
    result = dict(future_symbol=future, option_month=month, first_strike=strikes[0],
                  last_strike=strikes[-1], expiry=int(date.strftime('%Y%m%d')))
    if strikes != list(range(strikes[0],strikes[-1]+1,100)):
        result['strikes'] = strikes
    return result


def symbols_for(universe):
    universe = universe or dict(future_symbol='IM2606', option_month='MO2606', first_strike=7600, last_strike=9500)
    return [universe['future_symbol']] + [f"{universe['option_month']}-{side}-{strike}"
        for strike in universe.get('strikes',range(universe['first_strike'], universe['last_strike'] + 1, 100)) for side in 'CP']


def instrument_for_symbol(symbol, universe):
    """保留100点网格ID中的空洞，资金行权价映射不因缺少深虚值合约而错位。"""
    universe = universe or dict(future_symbol='IM2606',first_strike=7600)
    if symbol == universe['future_symbol']:
        return 1
    _, side, strike = symbol.split('-')
    return 2+(int(strike)-universe['first_strike'])//100*2+(side=='P')


def save_universe(path, universe):
    path.write_text(''.join(f"{key}={','.join(map(str,value)) if isinstance(value,list) else value}\n"
                            for key, value in universe.items()), encoding='utf8')
