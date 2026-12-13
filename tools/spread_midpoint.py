"""价差中轴采用同一时点、同一目标量的双侧均价，不等同于可成交价格。"""
import numpy as np
import pandas as pd

MIDPOINT_COLUMNS = ['line3_median', 'line3_low', 'line3_high', 'line3_reference', 'line3_count']


def midpoint_minutes(frame):
    """先逐点求中轴再汇总，禁止相减两个独立中位数；两方向均合格才计有效值。"""
    index = pd.to_datetime(frame['time'], unit='ms')
    first = pd.to_numeric(frame['line1']).to_numpy(dtype=float)
    second = pd.to_numeric(frame['line2']).to_numpy(dtype=float)
    midpoint = pd.Series((first - second) / 2, index=index)
    eligible = ((frame['flags1'] == 0) & (frame['flags2'] == 0)).to_numpy()
    finite = np.isfinite(midpoint.to_numpy())
    valid = midpoint.where(eligible & finite).resample('1min')
    result = pd.DataFrame({'line3_median': valid.median(), 'line3_low': valid.quantile(.1),
                           'line3_high': valid.quantile(.9),
                           'line3_reference': midpoint.where(finite).resample('1min').median(),
                           'line3_count': valid.count()})
    result['time'] = result.index.to_numpy(dtype='datetime64[ms]').astype('int64')
    return result.reset_index(drop=True)


def add_midpoint_minutes(summary, frame):
    """按时间精确合并；原Line1/2的分位、样本数和交易证据保持不变。"""
    return summary.merge(midpoint_minutes(frame), on='time', how='left', validate='one_to_one')
