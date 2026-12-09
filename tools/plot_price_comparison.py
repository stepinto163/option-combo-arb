"""从真实源CSV生成期货/合成期货买卖价及固定双向Line联动图，不运行交易核心。"""
import argparse
import bisect
import datetime as dt
import json
import math
from pathlib import Path

from plot_backtest import curves, digest, instant, local_path, rows


def generate(output):
    metadata = json.loads((output / 'run-metadata.json').read_text(encoding='utf8'))
    if metadata.get('market_universe', {}).get('future_symbol', 'IM2606') != 'IM2606':
        raise ValueError('旧价格绘图尚未支持其他合约月份，请使用报告开平明细')
    if metadata.get('depth_retained_percent', 100) != 100:
        raise ValueError('旧价格绘图未接入容量压力盘口，请查看压力报告的决策与成交明细')
    from plotly.offline import get_plotlyjs
    cycles = rows(output / 'cycles.csv')
    orders = rows(output / 'orders.csv')
    payload = []
    source_quotes = {}
    checks = 0
    for index, cycle in enumerate(cycles, 1):
        start = instant(cycle['open_day'], cycle['open_time']) - dt.timedelta(minutes=5)
        end = (instant(cycle['close_day'], cycle['close_time']) if cycle['flat_verified'] == '1'
               else dt.datetime.fromisoformat(metadata['end'] + ' 14:57:00')) + dt.timedelta(minutes=5)
        units = int(cycle.get('units', 1))
        # 固定Line1/Line2身份，不因实际入场方向改变公式或交换两条线。
        times, _, _, observations = curves(metadata, cycle['strike'], start, end, 'sell_synthetic', detailed=True, units=units)
        symbols = ['IM2606', f"MO2606-C-{cycle['strike']}", f"MO2606-P-{cycle['strike']}"]
        books = {symbol: [] for symbol in symbols}
        for item in metadata['inputs']:
            if item['symbol'] not in books or not start.strftime('%Y%m%d') <= item['day'] <= end.strftime('%Y%m%d'):
                continue
            path = local_path(item['path'])
            if digest(path) != item['sha256']:
                raise ValueError('源CSV哈希变化，不能绘制价格对照图')
            source_quotes[str(path)] = item['sha256']
            books[item['symbol']].extend((dt.datetime.fromisoformat(row['exch_time']),
                                         float(row['bid_price_1']), float(row['ask_price_1'])) for row in rows(path))
        for quotes in books.values():
            quotes.sort(key=lambda quote: quote[0])
        clocks = {symbol: [quote[0] for quote in quotes] for symbol, quotes in books.items()}
        prices = dict(future_bid=[], future_ask=[], synthetic_bid=[], synthetic_ask=[])
        for position, time in enumerate(times):
            values = [None] * 4
            # 与已有参考线使用同一三腿观察时点；长间隔占位不得补成连续价格。
            if observations['raw_entry'][position] is not None:
                selected = []
                for symbol in symbols:
                    quote_index = bisect.bisect_right(clocks[symbol], time) - 1
                    if quote_index < 0:
                        raise ValueError('价格对照使用了尚未出现的行情')
                    selected.append(books[symbol][quote_index])
                future, call, put = selected
                strike = int(cycle['strike'])
                values = [future[1], future[2], strike + call[1] - put[2], strike + call[2] - put[1]]
                if not math.isclose(values[2] - values[1], observations['raw_entry'][position], abs_tol=1e-8):
                    raise ValueError('价格差与Line1不一致')
                if not math.isclose(values[0] - values[3], observations['raw_exit'][position], abs_tol=1e-8):
                    raise ValueError('价格差与Line2不一致')
                checks += 1
            for name, value in zip(prices, values):
                prices[name].append(value)
        closes = [row for row in orders if row['session'] == cycle['session'] and row['action'] == 'submit' and row['offset'] != '0']
        payload.append(dict(cycle=index, strike=cycle['strike'], units=units, direction=cycle['direction'],
                            opening=instant(cycle['open_day'], cycle['open_time']).isoformat(),
                            closing=instant(closes[0]['day'], closes[0]['time']).isoformat() if closes else None,
                            exit_reason=cycle['exit_reason'], time=[time.isoformat() for time in times],
                            line1=observations['raw_entry'], line2=observations['raw_exit'],
                            flags1=observations['entry_flags'], flags2=observations['exit_flags'],
                            skew_ms=observations['skew_ms'], age_ms=observations['age_ms'], **prices))
        print(f"PRICE COMPARISON cycle={index} points={len(times)}", flush=True)
    template = Path(__file__).with_name('price_comparison_viewer.html')
    html = template.read_text(encoding='utf8').replace('__PLOTLY__', get_plotlyjs()).replace(
        '__DATA__', json.dumps(payload, ensure_ascii=False, separators=(',', ':'), allow_nan=False))
    destination = output / 'price-comparison.html'
    destination.write_text('\n'.join(line.rstrip() for line in html.splitlines()) + '\n', encoding='utf8')
    manifest = dict(interactive=destination.name, interactive_sha256=digest(destination), price_line_checks=checks,
                    source_sha256={name: digest(output / name) for name in ['cycles.csv', 'orders.csv']},
                    source_quote_sha256=source_quotes,
                    generator_sha256={path.name: digest(path) for path in [Path(__file__), template, Path(__file__).with_name('plot_backtest.py')]})
    (output / 'price-comparison-metadata.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    print(f"PASS price/Line identities at {checks} observations", flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path)
    generate(parser.parse_args().report.resolve())
