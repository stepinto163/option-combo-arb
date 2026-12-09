"""事件窗口优先的色弱友好图：线型、符号和文字同时编码。"""
import bisect
import datetime as dt
import json
import math
from pathlib import Path
from plot_backtest import curves, rows, digest, instant

BLUE = '#003f70'
ORANGE = '#b45309'


def generate(output):
    metadata = json.loads((output / 'run-metadata.json').read_text(encoding='utf8'))
    if metadata.get('market_universe', {}).get('future_symbol', 'IM2606') != 'IM2606':
        raise ValueError('旧价差绘图尚未支持其他合约月份，请使用报告开平明细')
    if metadata.get('depth_retained_percent', 100) != 100:
        raise ValueError('旧价差绘图未接入容量压力盘口，请查看压力报告的决策与成交明细')
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    import matplotlib.dates as mdates
    from plotly.offline import get_plotlyjs

    cycles, orders, fills, decisions = [rows(output / name) for name in ['cycles.csv', 'orders.csv', 'fills.csv', 'decisions.csv']]
    submitted = {(row['session'], row['reference']): row for row in orders if row['action'] == 'submit'}
    symbols = {item['instrument']: item['symbol'] for item in metadata['inputs']}
    plt.rcParams.update({'font.family': 'sans-serif', 'font.sans-serif': ['Microsoft YaHei', 'DejaVu Sans'],
                         'axes.unicode_minus': False, 'font.size': 13})
    manifest = dict(source_sha256={name: digest(output / name) for name in ['cycles.csv', 'orders.csv', 'fills.csv', 'decisions.csv']},
                    generator_sha256=digest(Path(__file__)), charts=[], note='逐点参考价差与条件符号；交互默认10分钟、完整原始点及滑块/缩放；静态图为事件±15秒。')
    manifest['generator_sources'] = {name: digest(Path(__file__).with_name(name)) for name in ['readable_charts.py', 'plot_backtest.py', 'spread_viewer.html']}
    payload = []
    for index, cycle in enumerate(cycles, 1):
        if cycle['direction'] not in ('sell_synthetic', 'buy_synthetic'):
            raise ValueError('图表缺少可识别的开仓方向')
        direction_label = '方向1：买期货、卖Call、买Put' if cycle['direction'] == 'sell_synthetic' else '方向2：卖期货、买Call、卖Put'
        opening = instant(cycle['open_day'], cycle['open_time'])
        flat = cycle['flat_verified'] == '1'
        finish = instant(cycle['close_day'], cycle['close_time']) if flat else dt.datetime.fromisoformat(metadata['end'] + ' 14:57:00')
        units = int(cycle.get('units', 1))
        times, entry, closing, observations = curves(metadata, cycle['strike'], opening - dt.timedelta(minutes=5), finish + dt.timedelta(minutes=5), cycle['direction'], detailed=True, units=units)
        changes = sorted((instant(row['day'], row['time']), float(row['threshold_points'])) for row in decisions if row['session'] == cycle['session'] and row['kind'] == '5')
        thresholds = [next((value for stamp, value in reversed(changes) if stamp <= time), -.5) for time in times]
        events = []
        for kind, source in [('报单', orders), ('成交', fills)]:
            for row in source:
                if row['session'] != cycle['session']:
                    continue
                original = submitted[row['session'], row['reference']]
                phase = 0 if original['offset'] == '0' else 1
                time = instant(row['day'], row['time'])
                label = '撤单请求' if row.get('action') == 'cancel' else kind
                point = bisect.bisect_right(times, time) - 1
                value = observations['raw_entry' if phase == 0 else 'raw_exit'][point] if point >= 0 else None
                flag = observations['entry_flags' if phase == 0 else 'exit_flags'][point] if point >= 0 else 32
                value = value if value is not None else math.nan
                if point < 0 or (time - times[point]).total_seconds() > 1:
                    value = math.nan
                    flag |= 32 if point < 0 else 2
                detail = f"{'开仓' if phase == 0 else '平仓'} · {symbols[original['instrument']]} {'买' if original['side'] == 'buy' else '卖'} {row.get('quantity', original['quantity'])}手"
                if label == '成交':
                    detail += f" @ {row['price_points']}（模拟）"
                elif label == '报单':
                    detail += f" 限价{original['limit_points']}"
                else:
                    detail = f"{symbols[original['instrument']]} 撤销委托#{original['reference']}（请求，未表示生效）"
                events.append(dict(time=time, phase=phase, kind=label, detail=detail, value=value, flags=flag))
        events.sort(key=lambda event: (event['time'], {'报单': 0, '撤单请求': 1, '成交': 2}[event['kind']]))
        close_orders = [event for event in events if event['phase'] == 1 and event['kind'] == '报单']
        close_time = close_orders[0]['time'] if close_orders else None
        checks = 0
        for row in decisions:
            if row['session'] == cycle['session'] and row['kind'] in ('0', '1') and row['issue'] == 'valid':
                point = times.index(instant(row['day'], row['time']))
                value = (entry if row['kind'] == '0' else closing)[point]
                assert math.isclose(value, float(row['line_points']), abs_tol=1e-8)
                checks += 1
        fig = plt.figure(figsize=(13, 9), facecolor='white')
        grid = fig.add_gridspec(2, 2, width_ratios=[3.1, 1.7])
        fig.subplots_adjust(left=.075, right=.98, bottom=.13, top=.82, hspace=.66, wspace=.2)
        for phase, origin in enumerate([opening, close_time]):
            axis = fig.add_subplot(grid[phase, 0])
            notes = fig.add_subplot(grid[phase, 1])
            notes.axis('off')
            if origin is None:
                axis.axis('off')
                axis.text(.05, .6, '本周期尚未平仓', fontsize=23, transform=axis.transAxes)
                axis.text(.05, .4, '不生成退出曲线窗口或平仓标记', fontsize=14, transform=axis.transAxes)
                continue
            left, right = origin - dt.timedelta(seconds=15), origin + dt.timedelta(seconds=15)
            selected = [i for i, time in enumerate(times) if left <= time <= right]
            values = observations['raw_entry' if phase == 0 else 'raw_exit']
            flags = observations['entry_flags' if phase == 0 else 'exit_flags']
            color = BLUE if phase == 0 else ORANGE
            axis.plot([times[i] for i in selected], [values[i] for i in selected], color=color,
                      linestyle='-' if phase == 0 else '-.', linewidth=1.2)
            for i in selected:
                if values[i] is None:
                    continue
                flag = flags[i]
                marker = '+' if flag & (8 | 16 | 32) else 'x' if flag & 3 and flag & 4 else 'D' if flag & 3 else 's' if flag & 4 else 'o'
                met = values[i] >= (5 if phase == 0 else thresholds[i]) - 1e-8
                options = dict(color=color) if marker in ('x', '+') else dict(edgecolors=color, facecolors=color if not flag and met else 'white')
                axis.scatter([times[i]], [values[i]], marker=marker, s=27, linewidths=1.2, zorder=3, **options)
            axis.plot([times[i] for i in selected], [5 if phase == 0 else thresholds[i] for i in selected], color='black', linestyle='--', linewidth=1.4)
            phase_events = [event for event in events if event['phase'] == phase and left <= event['time'] <= right]
            for event in phase_events:
                if math.isfinite(event['value']):
                    marker = {'报单': '^', '成交': 'o', '撤单请求': 'x'}[event['kind']]
                    options = dict(color='black') if marker == 'x' else dict(edgecolors='black', facecolors='white' if marker == 'o' else 'black')
                    axis.scatter([event['time']], [event['value']], marker=marker, s=110, zorder=5, linewidths=1.8, **options)
            axis.axvline(origin, color='black', linewidth=1, linestyle=':')
            title = f"{'开仓' if phase == 0 else '平仓'}窗口 · {origin:%m-%d %H:%M:%S}"
            axis.set_title(title, loc='left', fontsize=17, pad=14)
            axis.set_xlim(left, right)
            axis.xaxis.set_major_formatter(mdates.DateFormatter('%H:%M:%S'))
            axis.xaxis.set_major_locator(mdates.SecondLocator(interval=10))
            axis.grid(alpha=.15)
            axis.set_ylabel('价差（点）')
            axis.set_xlabel('虚线为阈值；标记对应已观察价差，不是成交价格', fontsize=11)
            reason = f"入场：{cycle['entry_line']} ≥ 5点" if phase == 0 else ('持有第二日 14:50 定时强退' if cycle['exit_reason'] == 'schedule' else '反向价差达到平仓阈值')
            notes.text(0, .98, reason, fontsize=15, fontweight='bold', va='top', wrap=True)
            grouped = {}
            for event in phase_events:
                grouped.setdefault((event['time'], event['kind']), []).append(event)
            descriptions = []
            for (time, kind), group in sorted(grouped.items()):
                legs = '、'.join('期货' if 'IM' in e['detail'] else '看涨' if '-C-' in e['detail'] else '看跌' for e in group)
                descriptions.append(f"{time:%H:%M:%S}.{time.microsecond // 1000:03d}  {kind} · {legs}")
            # 每个事实保留时间，较多的撤改按更紧的行距排版。
            notes.text(0, .84, '\n'.join(descriptions), fontsize=11 if len(descriptions) > 5 else 13, va='top', linespacing=1.35)
        fig.suptitle(f"周期 {index}  ·  K={cycle['strike']}  ·  {'已平仓' if flat else '仍持有'}\n实际开仓 {direction_label}（{units}:{2*units}:{2*units}手）\n▲ 报单   ○ 模拟成交   × 撤单请求", fontsize=17, ha='left', x=.075, y=.98)
        fig.supxlabel('● 达阈值  ○ 未达阈值  □ 数量不足  ◇ 时间不齐/过旧  × 时间与数量均不符  + 其他条件\n静态图为事件±15秒；交互图提供长时间轴、全部观测点及拖动缩放。参考价差不代表可成交。', fontsize=10, y=.01)
        png, svg = f'spread-cycle-{index}.png', f'spread-cycle-{index}.svg'
        fig.savefig(output / png, dpi=140)
        fig.savefig(output / svg)
        path = output / svg
        path.write_text('\n'.join(line.rstrip() for line in path.read_text(encoding='utf8').splitlines()) + '\n', encoding='utf8')
        plt.close(fig)
        manifest['charts'].append(dict(cycle=index, png=png, svg=svg, points=len(times), decision_checks=checks,
            orders=sum(e['kind'] == '报单' for e in events), trades=sum(e['kind'] == '成交' for e in events), cancels=sum(e['kind'] == '撤单请求' for e in events),
            png_sha256=digest(output / png), svg_sha256=digest(output / svg)))
        payload.append(dict(cycle=index, units=units, strike=cycle['strike'], direction=cycle['direction'], exit_reason=cycle['exit_reason'], entry_line=float(cycle['entry_line']), opening=opening.isoformat(), closing=close_time.isoformat() if close_time else None,
            time=[time.isoformat() for time in times], entry=[v if math.isfinite(v) else None for v in entry],
            exit=[v if math.isfinite(v) else None for v in closing], thresholds=thresholds,
            **observations,
            events=[dict(e, time=e['time'].isoformat(), value=e['value'] if math.isfinite(e['value']) else None) for e in events]))
        print(f'READABLE CHART cycle={index} checks={checks}', flush=True)
    html = (Path(__file__).with_name('spread_viewer.html')).read_text(encoding='utf8')
    html = html.replace('__PLOTLY__', get_plotlyjs()).replace('__DATA__', json.dumps(payload, ensure_ascii=False, separators=(',', ':'), allow_nan=False))
    html = '\n'.join(line.rstrip() for line in html.splitlines()) + '\n'
    (output / 'spread-interactive.html').write_text(html, encoding='utf8')
    manifest['interactive'] = 'spread-interactive.html'
    manifest['interactive_sha256'] = digest(output / 'spread-interactive.html')
    (output / 'chart-metadata.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
