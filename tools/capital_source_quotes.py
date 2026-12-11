"""按资金核验的单调时间流式读取源盘口，仅保留每合约上一张及下一张。"""
import csv
import datetime as dt
from pathlib import Path

from depth_stress import stressed_row


def iter_quotes(inputs, day_indices, retained_percent):
    previous = None
    for item in sorted(inputs,key=lambda row: (row['day'],row['path'])):
        with Path(item['path']).open(encoding='utf-8-sig',newline='') as stream:
            for row in csv.DictReader(stream):
                row = stressed_row(row,retained_percent)
                time = dt.datetime.fromisoformat(row['exch_time'])
                mono = ((day_indices[item['day']]+1)*86400+time.hour*3600+time.minute*60+time.second)*10**9+time.microsecond*1000
                executable = int(row['bid_volume_1'])>0 and int(row['ask_volume_1'])>0
                bid, ask = float(row['bid_price_1'] or 0), float(row['ask_price_1'] or 0)
                # 与既有独立核验估值口径一致；不补可成交数量。
                if bid <= 0 < ask:
                    bid = ask
                elif ask <= 0 < bid:
                    ask = bid
                elif bid <= 0 and ask <= 0:
                    if previous is None:
                        continue
                    bid, ask = previous[1:3]
                previous = (mono,bid,ask,executable)
                yield previous


class SourceQuotes:
    def __init__(self, metadata):
        days = sorted({item['day'] for item in metadata['inputs']})
        self.day_indices = {day:index for index,day in enumerate(days)}
        self.metadata = metadata
        self.streams = {}
        self.following = {}
        self.previous = {}
        self.requested = {}

    def at(self, instrument, mono):
        if mono < self.requested.get(instrument,-1):
            raise ValueError('资金核验时钟不能倒退')
        self.requested[instrument] = mono
        if instrument not in self.streams:
            inputs = [item for item in self.metadata['inputs'] if item['instrument']==instrument]
            self.streams[instrument] = iter_quotes(inputs,self.day_indices,self.metadata.get('depth_retained_percent',100))
            self.following[instrument] = next(self.streams[instrument],None)
        following = self.following[instrument]
        # 消费全部同时间报价，与原bisect_right选最后一张的语义一致。
        while following is not None and following[0] <= mono:
            self.previous[instrument] = following
            following = next(self.streams[instrument],None)
        self.following[instrument] = following
        if instrument not in self.previous:
            raise ValueError('资金估值使用了尚未出现的报价')
        return self.previous[instrument]

    def close(self):
        for stream in getattr(self,'streams',{}).values():
            stream.close()

    def __del__(self):
        self.close()
