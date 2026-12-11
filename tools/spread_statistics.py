"""价差区间诊断：历史分位与事后结构变化分开，检验不能当成盈利证明。"""
import warnings

import numpy as np
import pandas as pd
import ruptures
from statsmodels.tsa.stattools import adfuller, kpss


def distribution(values):
    """以有限样本计算区间；空样本明确返回空结果。"""
    values = np.asarray(values, dtype=float)
    values = values[np.isfinite(values)]
    if not len(values):
        return {'n': 0, 'p10': None, 'p50': None, 'p90': None, 'min': None, 'max': None}
    quantiles = np.quantile(values, [.1, .5, .9])
    return dict(n=len(values), p10=float(quantiles[0]), p50=float(quantiles[1]),
                p90=float(quantiles[2]), min=float(values.min()), max=float(values.max()))


def daily_distributions(minutes):
    """每日区间来自有效分钟中位数；不是当日所有tick的极值范围。"""
    frame = minutes.copy()
    frame['day'] = pd.to_datetime(frame['time'], unit='ms').dt.strftime('%Y-%m-%d')
    return [{'day': day, **{f'line{i}': distribution(group[f'line{i}_median']) for i in (1, 2)}}
            for day, group in frame.groupby('day')]


def historical_position(minutes, opening_ms, value, lookback_days, line='line1'):
    """严格排除开仓所在分钟及之后数据；冷启动的实际历史天数单独报告。"""
    times = pd.to_datetime(minutes['time'], unit='ms')
    prior = minutes[minutes['time'] < opening_ms // 60000 * 60000].copy()
    prior['day'] = times.loc[prior.index].dt.strftime('%Y-%m-%d')
    days = sorted(prior['day'].unique())[-lookback_days:]
    values = prior.loc[prior['day'].isin(days), f'{line}_median'].dropna().to_numpy()
    result = distribution(values)
    result.update(days=days, requested_days=lookback_days, warmup_complete=len(days) >= lookback_days,
                  entry=value, percentile=float(np.mean(values <= value) * 100) if len(values) else None)
    return result


def regime_distributions(minutes, changes):
    """用事后变点分段展示区间，不能作为历史时点的参数输入。"""
    dates = pd.to_datetime(minutes['time'], unit='ms').dt.strftime('%Y-%m-%d')
    boundaries = [dates.iloc[0], *sorted(set(changes))]
    result = []
    for index, start in enumerate(boundaries):
        stop = boundaries[index + 1] if index + 1 < len(boundaries) else '9999'
        selected = minutes[(dates >= start) & (dates < stop)]
        end = pd.to_datetime(selected['time'].iloc[-1], unit='ms').strftime('%Y-%m-%d')
        result.append({'start': start, 'end': end,
                       **{f'line{i}': distribution(selected[f'line{i}_median']) for i in (1, 2)}})
    return result


def stationarity(daily, key):
    """每日中位数用于ADF/KPSS与事后变点；59日短样本仅作描述性诊断。"""
    available = [row for row in daily if row[key]['p50'] is not None]
    values = np.array([row[key]['p50'] for row in available])
    result = {'n': len(values), 'breaks': [], 'adf_p': None, 'kpss_p': None, 'warnings': []}
    if len(values) < 20 or np.std(values) < 1e-8:
        result['warnings'].append('样本不足或序列近似常数，未做检验')
        return result
    with warnings.catch_warnings(record=True) as caught:
        warnings.simplefilter('always')
        result['adf_p'] = float(adfuller(values, maxlag=min(5, len(values) // 5), autolag='AIC')[1])
        result['kpss_p'] = float(kpss(values, regression='c', nlags='auto')[1])
        result['warnings'] = [str(item.message) for item in caught]
    # 标准化后的均值变点，最短五个交易日；全样本拟合只能用于事后解释。
    standardized = (values - values.mean()) / values.std()
    boundaries = ruptures.Pelt(model='l2', min_size=5, jump=1).fit(standardized).predict(pen=3 * np.log(len(values)))
    result['breaks'] = [available[position]['day'] for position in boundaries[:-1]]
    result['penalty'] = float(3 * np.log(len(values)))
    result['min_segment_days'] = 5
    result['missing_days'] = len(daily) - len(available)
    return result


def waiting_statistics(origins, exit_times, last_time):
    """每日首个达标观察点的首次退出等待；重叠观察不冒充独立交易或成交概率。"""
    exits = np.concatenate(exit_times) if exit_times else np.array([], dtype=np.int64)
    results = []
    for origin in origins:
        position = np.searchsorted(exits, origin['time'], side='right')
        reached = position < len(exits)
        end = int(exits[position]) if reached else last_time
        results.append({**origin, 'exit_time': end if reached else None, 'censored': not reached,
                        'observed_days': (end - origin['time']) / 86400000})
    waits = [row['observed_days'] for row in results if not row['censored']]
    return {'origins': results, 'reached': len(waits), 'censored': len(results) - len(waits),
            'median_days_reached_only': float(np.median(waits)) if waits else None,
            'note': '每日09:35后首个有效Line1>=开仓阈值；找随后有效Line2>=退出阈值。观察可重叠，不是交易回测；未到达按右删失保留。'}
