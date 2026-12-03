"""从原始CSV重建买卖一价差，绘制委托/模拟成交事件；不重新运行策略。"""
import argparse
import csv
import datetime as dt
import hashlib
import heapq
import json
import math
from pathlib import Path


def rows(path):
    with path.open(encoding='utf-8-sig', newline='') as handle:
        return list(csv.DictReader(handle))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def local_path(value):
    if value.startswith('/mnt/') and not Path('/mnt').exists():
        return Path(value[5].upper() + ':/' + value[7:])
    return Path(value)


def instant(day, time):
    return dt.datetime.strptime(day + ' ' + time, '%Y%m%d %H:%M:%S.%f')


def curves(metadata, strike, start, end, direction, detailed=False, units=1):
    names = ['IM2606', f'MO2606-C-{strike}', f'MO2606-P-{strike}']
    streams = []
    for item in metadata['inputs']:
        if item['symbol'] not in names or not start.strftime('%Y%m%d') <= item['day'] <= end.strftime('%Y%m%d'):
            continue
        path = local_path(item['path'])
        if digest(path) != item['sha256']:
            raise ValueError(f'源数据哈希变化：{path}')
        leg = names.index(item['symbol'])
        stream = [(dt.datetime.fromisoformat(row['exch_time']), leg, row) for row in rows(path)]
        streams.append(iter(stream))
    known = {}
    times, entry, closing = [], [], []
    observations = dict(raw_entry=[], raw_exit=[], entry_flags=[], exit_flags=[], skew_ms=[], age_ms=[])
    merged = heapq.merge(*streams, key=lambda item: (item[0], item[1]))
    pending = None

    def append(time):
        if not start <= time <= end:
            return
        values = [math.nan, math.nan]
        raw = [math.nan, math.nan]
        flags = [32, 32]
        skew_ms = age_ms = None
        if len(known) == 3:
            books = [known[index] for index in range(3)]
            stamps = [book[0] for book in books]
            clock = time.time()
            continuous = dt.time(9, 30) <= clock < dt.time(11, 30) or dt.time(13) <= clock < dt.time(14, 57)
            skew_seconds = (max(stamps) - min(stamps)).total_seconds()
            age_seconds = (time - min(stamps)).total_seconds()
            skew_ms = round(skew_seconds * 1000, 3)
            age_ms = round(age_seconds * 1000, 3)
            bids = [float(book[1]['bid_price_1'] or 'nan') for book in books]
            asks = [float(book[1]['ask_price_1'] or 'nan') for book in books]
            raw = [int(strike) + bids[1] - asks[2] - asks[0], bids[0] - int(strike) - asks[1] + bids[2]]
            # 位标记保留全部失败原因；原始参考价差与合格价差分开，不能据此放宽交易门禁。
            common = (1 if skew_seconds > .1 else 0) | (2 if age_seconds > 1 else 0) | (16 if not continuous else 0)
            if not all(0 <= ask - bid <= 100 for bid, ask in zip(bids, asks)):
                common |= 8
            sell_ok = all(int(books[i][1][f'{side}_volume_1']) >= size * units for i, side, size in [(0, 'ask', 1), (1, 'bid', 2), (2, 'ask', 2)])
            buy_ok = all(int(books[i][1][f'{side}_volume_1']) >= size * units for i, side, size in [(0, 'bid', 1), (1, 'ask', 2), (2, 'bid', 2)])
            flags = [common | (0 if sell_ok else 4), common | (0 if buy_ok else 4)]
            if direction != 'sell_synthetic':
                raw.reverse()
                flags.reverse()
            values = [value if flag == 0 else math.nan for value, flag in zip(raw, flags)]
        # 不跨越午休、隔夜或长缺口连接曲线。
        if times and (time - times[-1]).total_seconds() > 1:
            times.append(time - dt.timedelta(microseconds=1))
            entry.append(math.nan)
            closing.append(math.nan)
            for key in observations:
                observations[key].append(32 if key.endswith('flags') else None)
        times.append(time)
        entry.append(values[0])
        closing.append(values[1])
        for key, value in zip(observations, [*raw, *flags, skew_ms, age_ms]):
            observations[key].append(value if value is None or math.isfinite(value) else None)

    for time, leg, row in merged:
        if pending is not None and time != pending:
            append(pending)
        known[leg] = (time, row)
        pending = time
    if pending is not None:
        append(pending)
    return (times, entry, closing, observations) if detailed else (times, entry, closing)


def main():
    from readable_charts import generate
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path)
    generate(parser.parse_args().report.resolve())


if __name__ == '__main__':
    main()
