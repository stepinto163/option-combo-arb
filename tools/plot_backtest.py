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


def curves(metadata, strike, start, end, direction):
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
    merged = heapq.merge(*streams, key=lambda item: (item[0], item[1]))
    pending = None

    def append(time):
        if not start <= time <= end:
            return
        values = [math.nan, math.nan]
        if len(known) == 3:
            books = [known[index] for index in range(3)]
            stamps = [book[0] for book in books]
            clock = time.time()
            continuous = dt.time(9, 30) <= clock < dt.time(11, 30) or dt.time(13) <= clock < dt.time(14, 57)
            if continuous and (max(stamps) - min(stamps)).total_seconds() <= .1 and (time - min(stamps)).total_seconds() <= 1:
                bids = [float(book[1]['bid_price_1'] or 'nan') for book in books]
                asks = [float(book[1]['ask_price_1'] or 'nan') for book in books]
                if all(0 <= ask - bid <= 100 for bid, ask in zip(bids, asks)):
                    sell = int(strike) + bids[1] - asks[2] - asks[0]
                    buy = bids[0] - int(strike) - asks[1] + bids[2]
                    sell_ok = all(int(books[i][1][f'{side}_volume_1']) >= size for i, side, size in [(0, 'ask', 1), (1, 'bid', 2), (2, 'ask', 2)])
                    buy_ok = all(int(books[i][1][f'{side}_volume_1']) >= size for i, side, size in [(0, 'bid', 1), (1, 'ask', 2), (2, 'bid', 2)])
                    values = [sell if sell_ok else math.nan, buy if buy_ok else math.nan]
                    if direction != 'sell_synthetic':
                        values.reverse()
        # 不跨越午休、隔夜或长缺口连接曲线。
        if times and (time - times[-1]).total_seconds() > 1:
            times.append(time - dt.timedelta(microseconds=1))
            entry.append(math.nan)
            closing.append(math.nan)
        times.append(time)
        entry.append(values[0])
        closing.append(values[1])

    for time, leg, row in merged:
        if pending is not None and time != pending:
            append(pending)
        known[leg] = (time, row)
        pending = time
    if pending is not None:
        append(pending)
    return times, entry, closing


def main():
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    import matplotlib.dates as dates
    from matplotlib.lines import Line2D

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path)
    args = parser.parse_args()
    output = args.report.resolve()
    metadata = json.loads((output / 'run-metadata.json').read_text(encoding='utf8'))
    cycles = rows(output / 'cycles.csv')
    orders = rows(output / 'orders.csv')
    fills = rows(output / 'fills.csv')
    decisions = rows(output / 'decisions.csv')
    plt.rcParams.update({'font.family': 'sans-serif', 'font.sans-serif': ['Microsoft YaHei', 'DejaVu Sans'],
                         'axes.unicode_minus': False, 'font.size': 10})
    events = []
    submitted = {(row['session'], row['reference']): row for row in orders if row['action'] == 'submit'}
    for kind, source in [('order', orders), ('trade', fills)]:
        for row in source:
            original = submitted[row['session'], row['reference']]
            instrument = original['instrument']
            symbol = next(item['symbol'] for item in metadata['inputs'] if item['instrument'] == instrument)
            leg = 0 if symbol == 'IM2606' else 1 if '-C-' in symbol else 2
            events.append(dict(time=instant(row['day'], row['time']), leg=leg, session=row['session'],
                               kind='cancel' if row.get('action') == 'cancel' else kind))
    manifest = {'source_sha256': {name: digest(output / name) for name in ['cycles.csv', 'orders.csv', 'fills.csv', 'decisions.csv']},
                'generator_sha256': digest(Path(__file__)), 'charts': [],
                'note': '原始买卖一盘口，100ms配对、1秒新鲜度、1:2:2可用量；缺口断线，模拟成交不构造新的市场价格。'}
    style = {'order': ('^', '#d47a10', '报单'), 'trade': ('o', '#137854', '模拟成交'), 'cancel': ('x', '#bc4242', '撤单请求')}
    for index, cycle in enumerate(cycles, 1):
        opening = instant(cycle['open_day'], cycle['open_time'])
        flat = cycle['flat_verified'] == '1'
        finish = instant(cycle['close_day'], cycle['close_time']) if flat else dt.datetime.fromisoformat(metadata['end'] + ' 14:57:00')
        start, end = opening - dt.timedelta(seconds=3), finish + dt.timedelta(seconds=3) if flat else finish
        times, entry, closing = curves(metadata, cycle['strike'], start, end, cycle['direction'])
        selected = [row for row in events if row['session'] == cycle['session']]
        # 决策发生时应与日志原值吻合，防止画成另一方向或另一行权价。
        checks = 0
        for decision in decisions:
            if decision['session'] == cycle['session'] and decision['kind'] in ('0', '1') and decision['issue'] == 'valid':
                time = instant(decision['day'], decision['time'])
                point = times.index(time)
                value = entry[point] if decision['kind'] == '0' else closing[point]
                if not math.isclose(value, float(decision['line_points']), abs_tol=1e-8):
                    raise ValueError(f'图线与决策不一致：周期{index} {time}')
                checks += 1
        fig = plt.figure(figsize=(15, 9), layout='constrained', facecolor='#f4f7fb')
        grid = fig.add_gridspec(3, 2, height_ratios=[3.5, 1, 1.4])
        price = fig.add_subplot(grid[0, :])
        lane = fig.add_subplot(grid[1, :], sharex=price)
        price.plot(times, entry, color='#2263b3', linewidth=.9, label='开仓方向价差')
        price.plot(times, closing, color='#8644b5', linewidth=.9, label='反向平仓价差')
        price.axhline(5, color='#2263b3', linestyle='--', linewidth=1, label='开仓阈值 5')
        threshold = []
        changes = sorted((instant(row['day'], row['time']), float(row['threshold_points'])) for row in decisions
                         if row['session'] == cycle['session'] and row['kind'] == '5')
        for time in times:
            threshold.append(next((value for stamp, value in reversed(changes) if stamp <= time), -.5))
        price.step(times, threshold, where='post', color='#8644b5', linestyle='--', linewidth=1, label='平仓阈值（随持有时间调整）')
        price.axvline(opening, color='#d47a10', alpha=.6, linestyle=':')
        if flat:
            price.axvline(finish, color='#137854', alpha=.6, linestyle=':')
        price.set_ylabel('价差 / 指数点')
        price.legend(loc='upper right', ncols=2, fontsize=9)
        price.grid(alpha=.18)
        padding = (end - start) * .012
        price.set_xlim(start - padding, end + padding)
        price.set_title(f"周期 {index}  |  K={cycle['strike']}  |  {'已平仓' if flat else '期末仍持有'}  |  已实现毛收益 ¥{int(cycle['realized_gross_cents']) / 100:,.0f}", loc='left', fontsize=16, pad=14)

        def markers(axis, origin=None):
            for kind, (marker, color, _) in style.items():
                group = [event for event in selected if event['kind'] == kind]
                x = [((event['time'] - origin).total_seconds() * 1000 if origin else event['time']) for event in group]
                axis.scatter(x, [2 - event['leg'] for event in group], marker=marker, s=65, color=color,
                             facecolors='none' if kind == 'trade' else color, linewidths=1.8, zorder=4)
            axis.set_yticks([0, 1, 2], ['Put', 'Call', 'Future'])
            axis.set_ylim(-.6, 2.6)
            axis.grid(alpha=.2)

        markers(lane)
        lane.xaxis.set_major_formatter(dates.DateFormatter('%m-%d\n%H:%M:%S'))
        lane.set_title('事件时间轴（与上方价差共用时间坐标；符号位置不代表成交价）', loc='left', fontsize=10)
        price.tick_params(labelbottom=False)
        zoom_open = fig.add_subplot(grid[2, 0])
        markers(zoom_open, opening)
        zoom_open.set_xlim(-5, 40)
        zoom_open.set_xlabel('距首次开仓报单 / ms')
        zoom_open.set_title(f'开仓放大：{opening:%m-%d %H:%M:%S.%f}'[:-3], loc='left', fontsize=10)
        zoom_close = fig.add_subplot(grid[2, 1])
        closes = [row for row in orders if row['session'] == cycle['session'] and row['action'] == 'submit' and row['offset'] != '0']
        if closes:
            origin = instant(closes[0]['day'], closes[0]['time'])
            markers(zoom_close, origin)
            zoom_close.set_xlim(-5, 40)
            zoom_close.set_xlabel('距首次平仓报单 / ms（后续撤改见完整时间轴/事件表）')
            zoom_close.set_title(f'平仓放大：{origin:%m-%d %H:%M:%S.%f}'[:-3], loc='left', fontsize=10)
        else:
            zoom_close.axis('off')
            zoom_close.text(.5, .5, '尚未触发平仓\n不虚构平仓事件', ha='center', va='center', fontsize=15)
        fig.legend(handles=[Line2D([], [], marker=marker, color=color, linestyle='None', label=label,
                                  markerfacecolor='none' if kind == 'trade' else color) for kind, (marker, color, label) in style.items()],
                   loc='outside upper center', ncols=3)
        fig.supxlabel(f"连续竞价原始快照；午休/隔夜/不满足配对或数量时断线。{metadata['latency_ms']}ms为假设到达延迟，成交为模拟。", fontsize=10)
        png, svg = f'spread-cycle-{index}.png', f'spread-cycle-{index}.svg'
        fig.savefig(output / png, dpi=140)
        fig.savefig(output / svg)
        svg_path = output / svg
        svg_path.write_text('\n'.join(line.rstrip() for line in svg_path.read_text(encoding='utf8').splitlines()) + '\n', encoding='utf8')
        plt.close(fig)
        manifest['charts'].append(dict(cycle=index, png=png, svg=svg, points=len(times), decision_checks=checks,
                                       orders=sum(e['kind'] == 'order' for e in selected), trades=sum(e['kind'] == 'trade' for e in selected),
                                       cancels=sum(e['kind'] == 'cancel' for e in selected), png_sha256=digest(output / png), svg_sha256=digest(output / svg)))
        print(f'CHART cycle={index} points={len(times)} decision_checks={checks}', flush=True)
    (output / 'chart-metadata.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf8')


if __name__ == '__main__':
    main()
