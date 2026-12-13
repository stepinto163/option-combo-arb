"""按日重建固定执行价的双向价差；保留失败条件，不把参考线冒充下单许可。"""
import hashlib
from pathlib import Path

import numpy as np
import pandas as pd


FLAG_NAMES = {1: '三腿时间差超过100ms', 2: '盘口超过1秒', 4: '可见档位数量不足',
              8: '盘口无效或买卖价差超过100点', 16: '非连续交易', 32: '缺腿'}


def file_digest(path):
    """分块计算来源哈希，避免大文件一次读入内存。"""
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def source_path(value):
    """兼容原WSL报告在Windows本机重新绘图。"""
    if value.startswith('/mnt/') and not Path('/mnt').exists():
        return Path(value[5].upper() + ':/' + value[7:])
    return Path(value)


def read_leg(item, quantity, depth):
    """逐档凑足目标手数；双侧均检查，沿用回放的完整盘口约束。"""
    path = source_path(item['path'])
    if file_digest(path) != item['sha256']:
        raise ValueError(f'源行情哈希不符：{path}')
    return leg_from_frame(pd.read_csv(path), quantity, depth)


def leg_from_frame(frame, quantity, depth):
    """相同原始盘口可重用来计算不同份数；避免为每份重复读磁盘。"""
    stamps = pd.to_datetime(frame['exch_time']).to_numpy(dtype='datetime64[ms]').astype('int64')
    if np.any(np.diff(stamps) < 0):
        raise ValueError(f'行情时间倒序：{path}')
    valid = np.ones(len(frame), dtype=bool)
    result = {'time': stamps}
    for side in ('bid', 'ask'):
        prices = frame[[f'{side}_price_{level}' for level in range(1, 6)]].to_numpy(float)
        volumes = frame[[f'{side}_volume_{level}' for level in range(1, 6)]].to_numpy(float)
        present = volumes > 0
        valid &= present[:, 0]
        valid &= np.all(np.isfinite(volumes) & (volumes >= 0) & (volumes == np.floor(volumes)), axis=1)
        valid &= np.all(~present | (np.isfinite(prices) & (prices >= .2)
                                   & np.isclose(prices * 5, np.round(prices * 5))), axis=1)
        # 有量档位不能越过空档；买价递减、卖价递增。
        for level in range(1, 5):
            ordered = prices[:, level] < prices[:, level - 1] if side == 'bid' else prices[:, level] > prices[:, level - 1]
            valid &= ~present[:, level] | (present[:, level - 1] & ordered)
        remaining = np.full(len(frame), quantity, dtype=float)
        cost = np.zeros(len(frame))
        for level in range(depth):
            take = np.minimum(remaining, np.maximum(volumes[:, level], 0))
            cost += np.where(take > 0, take * prices[:, level], 0)
            remaining -= take
        result[side] = np.where(remaining == 0, cost / quantity, np.nan)
        result[side + '_enough'] = remaining == 0
        result[side + '_top'] = np.where(present[:, 0], prices[:, 0], np.nan)
    width = result['ask_top'] - result['bid_top']
    result['valid'] = valid & (width >= 0) & (width <= 100)
    return result


def align_books(books, strike):
    """只取观察时点之前已出现的盘口；同一时刻合并取末张，日间不继承旧盘口。"""
    times = np.unique(np.concatenate([book['time'] for book in books]))
    common = np.zeros(len(times), dtype=np.uint8)
    aligned = []
    stamps = []
    for book in books:
        indexes = np.searchsorted(book['time'], times, side='right') - 1
        missing = indexes < 0
        indexes = np.maximum(indexes, 0)
        aligned.append({key: value[indexes] for key, value in book.items()})
        stamps.append(book['time'][indexes])
        common[missing] |= 32
        common[~book['valid'][indexes]] |= 8
    stamps = np.array(stamps)
    common[stamps.max(axis=0) - stamps.min(axis=0) > 100] |= 1
    common[times - stamps.min(axis=0) > 1000] |= 2
    clock = times % 86400000
    continuous = ((clock >= 34200000) & (clock < 41400000)) | ((clock >= 46800000) & (clock < 53820000))
    common[~continuous] |= 16
    future, call, put = aligned
    line1 = strike + call['bid'] - put['ask'] - future['ask']
    line2 = future['bid'] - strike - call['ask'] + put['bid']
    flags1, flags2 = common.copy(), common.copy()
    flags1[~(future['ask_enough'] & call['bid_enough'] & put['ask_enough'])] |= 4
    flags2[~(future['bid_enough'] & call['ask_enough'] & put['bid_enough'])] |= 4
    line1[(common & 32) != 0] = np.nan
    line2[(common & 32) != 0] = np.nan
    frame = pd.DataFrame({'time': times, 'line1': line1, 'line2': line2, 'flags1': flags1, 'flags2': flags2})
    # 无量时不借用买卖一替代五档目标量，缺值保留为空。
    return frame


def minute_summary(frame):
    """每分钟保留合格盘口分位；空分钟不填充，统计按分钟等权以降低报价频率偏差。"""
    indexed = frame.copy()
    indexed.index = pd.to_datetime(indexed['time'], unit='ms')
    result = pd.DataFrame(index=indexed.resample('1min').size().index)
    for number in (1, 2):
        key = f'line{number}'
        valid = indexed[key].where(indexed[f'flags{number}'] == 0)
        grouped = valid.resample('1min')
        for quantile, name in ((.1, 'low'), (.5, 'median'), (.9, 'high')):
            result[f'{key}_{name}'] = grouped.quantile(quantile)
        result[f'{key}_count'] = grouped.count()
        result[f'{key}_reference'] = indexed[key].resample('1min').median()
    result['time'] = result.index.to_numpy(dtype='datetime64[ms]').astype('int64')
    return result.reset_index(drop=True)
