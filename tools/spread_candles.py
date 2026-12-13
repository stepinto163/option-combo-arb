"""从原始合格价差观察计算分钟OHLC，不将交易标记或分钟中位数补入K线。"""
import numpy as np
import pandas as pd

CANDLE_COLUMNS = [f'line{number}_ohlc_{field}' for number in (1, 2, 3)
                  for field in ('open', 'high', 'low', 'close')]


def candle_minutes(frame):
    """保留分钟内首末和极值；Line3必须双向同时合格，空分钟不前向填充。"""
    if not frame['time'].is_monotonic_increasing:
        raise ValueError('价差观察时间倒序，无法确定开收值')
    index = pd.to_datetime(frame['time'], unit='ms')
    first = pd.to_numeric(frame['line1']).to_numpy(dtype=float)
    second = pd.to_numeric(frame['line2']).to_numpy(dtype=float)
    values = (first, second, (first - second) / 2)
    valid1 = (frame['flags1'] == 0).to_numpy()
    valid2 = (frame['flags2'] == 0).to_numpy()
    tables = []
    for number, price, eligible in zip((1, 2, 3), values, (valid1, valid2, valid1 & valid2)):
        observations = pd.Series(price, index=index).where(eligible & np.isfinite(price))
        table = observations.resample('1min').ohlc()
        tables.append(table.add_prefix(f'line{number}_ohlc_'))
    result = pd.concat(tables, axis=1)
    result['time'] = result.index.to_numpy(dtype='datetime64[ms]').astype('int64')
    return result.reset_index(drop=True)


def add_candle_minutes(summary, frame):
    """追加OHLC，不改变既有16列、统计或事件；时间键必须唯一。"""
    return summary.merge(candle_minutes(frame), on='time', how='left', validate='one_to_one')
