"""历史结果目录及只读视图；不读取行情原文件、账号或柜台配置。"""
from collections import OrderedDict, deque
import csv
import hashlib
import json
import math
from pathlib import Path
import threading


def read_json(path, fallback=None):
    if not path.exists():
        return {} if fallback is None else fallback
    if path.stat().st_size > 16 * 1024 * 1024:
        raise ValueError('结果摘要超过16MiB，暂不加载')
    return json.loads(path.read_text(encoding='utf-8-sig'))


def read_table(path, limit=6000):
    """列表保留最近记录并公开总数；不能把截取的页面误称完整流水。"""
    kept, count = deque(maxlen=limit), 0
    if path.exists():
        with path.open(encoding='utf-8-sig', newline='') as source:
            for row in csv.DictReader(source):
                kept.append(row)
                count += 1
    return {'rows': list(kept), 'total': count, 'truncated': count > limit}


def capital_curve(path):
    """分桶保留首尾和权益极值；仅作展示，不用降采样点重新计算风险指标。"""
    if not path.exists():
        return []
    with path.open(encoding='utf-8-sig') as source:
        count = max(0, sum(1 for _ in source) - 1)
    stride = max(1, math.ceil(count / 600))
    points, bucket = [], []
    fields = ('calendar_seconds', 'equity_cents', 'available_cents', 'margin_cents',
              'collateral_cents', 'frozen_cents', 'stress_available_cents', 'stale', 'interest_cents', 'fee_cents')
    def flush():
        if bucket:
            selected = {0, len(bucket)-1, min(range(len(bucket)), key=lambda i: bucket[i]['equity_cents']),
                        max(range(len(bucket)), key=lambda i: bucket[i]['equity_cents'])}
            points.extend(bucket[i] for i in sorted(selected))
            bucket.clear()
    with path.open(encoding='utf-8-sig', newline='') as source:
        for row in csv.DictReader(source):
            bucket.append({key: float(row.get(key) or 0) for key in fields})
            if len(bucket) == stride:
                flush()
    flush()
    return points


class Reports:
    def __init__(self, roots):
        self.roots = [Path(root).resolve() for root in roots]
        self.lock = threading.Lock()
        self.entries = {}
        self.cache = OrderedDict()
        self.refresh()

    def refresh(self):
        """只扫描小型摘要；锁内只交换目录，磁盘读取不占共享锁。"""
        entries = {}
        for root in self.roots:
            if not root.exists():
                continue
            for source in root.rglob('engine-summary.json'):
                folder = source.parent.resolve()
                if not folder.is_relative_to(root):
                    continue
                try:
                    summary = read_json(source)
                    daily = read_table(folder/'daily.csv', 400)['rows']
                    key = hashlib.sha256(str(folder).encode()).hexdigest()[:20]
                    entries[key] = dict(id=key, title=folder.relative_to(root).as_posix(),
                        start=daily[0]['day'] if daily else '', end=daily[-1]['day'] if daily else '',
                        cycles=summary.get('cycles', 0), active=summary.get('active'),
                        stopped=summary.get('execution_stopped', False), has_report=(folder/'report.html').exists(),
                        modified=source.stat().st_mtime, folder=folder)
                except (OSError, ValueError, KeyError):
                    continue  # 未写完的摘要下一轮再读取，不构造成功状态。
        with self.lock:
            self.entries = entries
            self.cache.clear()
        return self.list()

    def list(self):
        with self.lock:
            return [{k: v for k, v in entry.items() if k != 'folder'} for entry in
                    sorted(self.entries.values(), key=lambda item: item['modified'], reverse=True)]

    def folder(self, key):
        with self.lock:
            if key not in self.entries:
                raise KeyError('报告不存在，请刷新目录')
            return self.entries[key]['folder']

    def detail(self, key):
        folder = self.folder(key)
        with self.lock:
            if key in self.cache:
                self.cache.move_to_end(key)
                return self.cache[key]
        result = self.load(folder)
        with self.lock:
            self.cache[key] = result
            while len(self.cache) > 6:
                self.cache.popitem(last=False)
        return result

    def load(self, folder):
        """金额保留分，单位换算由页面显式展示；不把缺少字段当作零损益。"""
        metadata = read_json(folder/'run-metadata.json')
        config = {key: metadata.get(key) for key in ('start', 'end', 'latency_ms', 'loss_weight', 'seed',
                  'quote_depth', 'exit_mode', 'strategy_policy', 'capital_policy', 'market_universe', 'state')}
        result = dict(config=config, summary=read_json(folder/'engine-summary.json'),
                      capital=read_json(folder/'capital-summary.json'), metrics=read_json(folder/'performance-metrics.json'),
                      account=read_json(folder/'account-breakdown.json'),
                      reconciliation=read_json(folder/'reconciliation-verification.json'),
                      capital_check=read_json(folder/'capital-verification.json'),
                      curve=capital_curve(folder/'capital.csv'))
        for name in ('cycles', 'orders', 'fills', 'decisions', 'positions', 'reconciliations', 'alerts'):
            result[name] = read_table(folder/(name+'.csv'))
        # 合约名字来自本次清单，不根据当前主力合约猜测。
        inputs = read_table(folder/'inputs.csv', 20000)['rows']
        result['symbols'] = {row['instrument']: row['symbol'] for row in inputs}
        result['links'] = [name for name in ('report.html', 'spread-interactive.html', 'price-comparison.html',
                          'spread-candles.html') if (folder/name).is_file()]
        return result

    def report_file(self, key, relative):
        folder = self.folder(key)
        target = (folder / relative).resolve()
        if not target.is_relative_to(folder) or not target.is_file():
            raise KeyError('报告资源不存在')
        if target.suffix.lower() not in {'.html', '.css', '.js', '.svg', '.png', '.jpg', '.csv', '.json', '.cfg', '.ini', '.md'}:
            raise ValueError('不支持此报告资源类型')
        if 'runtime-state' in target.relative_to(folder).parts:
            raise ValueError('运行日志不作为静态资源提供')
        return target
