"""按已记录资金快照划分净亏损区间，回查真实历史盘口并拆解估值原因。"""
import argparse
import csv
import datetime as dt
import hashlib
import html
import json
from collections import defaultdict
from pathlib import Path

DAY_NS = 86_400_000_000_000


def read_rows(path):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


def timestamp(row):
    seconds, fraction = divmod(int(row["mono_ns"]) % DAY_NS, 1_000_000_000)
    day = dt.datetime.strptime(row["day"], "%Y%m%d")
    return (day + dt.timedelta(seconds=seconds)).strftime("%Y-%m-%d %H:%M:%S") + f".{fraction // 1000:06d}"


def multiplier(symbol):
    # 本工具仅核对本轮 IM/MO，未知品种必须报错，不能默认沿用乘数。
    if symbol.startswith("IM"):
        return 200
    if symbol.startswith("MO"):
        return 100
    raise ValueError(f"尚未配置品种乘数：{symbol}")


def extract_legs(positions, symbols):
    """将成本总金额还原为持仓均价；空头符号只施加于损益。"""
    legs = []
    for position in positions:
        symbol = symbols[position["instrument"]]
        quantity = int(position["quantity"])
        cost = float(position["cost_cents"]) / (100 * abs(quantity) * multiplier(symbol))
        mark = float(position["mark_points"])
        legs.append(dict(symbol=symbol, quantity=quantity, cost=cost, mark=mark,
                         pnl=(mark - cost) * quantity * multiplier(symbol),
                         book_ns=position["book_ns"], book_day=position["book_day"]))
    return legs


def position_key(legs):
    return tuple(sorted((leg["symbol"], leg["quantity"], leg["cost"]) for leg in legs))


def build_episodes(capital, marks, fills, symbols, initial, threshold):
    """相邻超限快照合并；恢复是观察边界，不冒充两条记录之间的精确穿越时刻。"""
    episodes, current = [], []
    baselines = {}
    for row in capital:
        row["net"] = float(row["equity_cents"]) / 100 - initial
        legs = extract_legs(marks[row["frame"]], symbols)
        if legs:
            baselines.setdefault(position_key(legs), dict(time=timestamp(row), legs=legs))
            row["baseline"] = baselines[position_key(legs)]
        else:
            # 归零之后属于新一轮持仓，即使成本碰巧相同也不复用上轮基准。
            baselines.clear()
        if row["net"] <= -threshold:
            current.append(row)
        elif current:
            episodes.append((current, row))
            current = []
    if current:
        episodes.append((current, None))
    ranked = sorted(episodes, key=lambda episode: min(row["net"] for row in episode[0]))
    results = []
    for rank, (sequence, recovery) in enumerate(ranked, 1):
        trough = min(sequence, key=lambda row: row["net"])
        # 按快照已纳入的成交数截断，防止同一时间戳后续成交混入当前账单。
        realized = sum(int(fill["realized_cents"]) for fill in fills[:int(trough["fill_count"])]) / 100
        legs = extract_legs(marks[trough["frame"]], symbols)
        floating = sum(leg["pnl"] for leg in legs)
        fee = float(trough["fee_cents"]) / 100
        interest = float(trough["interest_cents"]) / 100
        assert abs(realized + floating - fee - interest - trough["net"]) < .001
        results.append(dict(rank=rank, start=timestamp(sequence[0]), trough=timestamp(trough),
                            recovery=timestamp(recovery) if recovery else "截至期末仍超限",
                            samples=len(sequence), net=trough["net"], realized=realized,
                            floating=floating, fee=fee, interest=interest, stale=int(trough["stale"]),
                            legs=legs, baseline=trough.get("baseline"),
                            day=trough["day"], mono_ns=trough["mono_ns"]))
    return results


def attach_quotes(results, data_root):
    """流式读取相关文件，只保留诊断需要的时间点，不加载全量行情到内存。"""
    requests = defaultdict(list)
    for result in results:
        targets = result["legs"] + (result["baseline"]["legs"] if result["baseline"] else [])
        for leg in targets:
            requests[(leg["book_day"], leg["symbol"])].append(leg)
    for (day, symbol), targets in requests.items():
        files = list(data_root.glob(f"*/{day}/{symbol}.csv"))
        assert len(files) == 1, (day, symbol, files)
        wanted = {int(leg["book_ns"]) % DAY_NS for leg in targets}
        found = {}
        with files[0].open(encoding="utf-8-sig", newline="") as stream:
            for quote in csv.DictReader(stream):
                clock = dt.datetime.fromisoformat(quote["exch_time"])
                ns = (clock.hour * 3600 + clock.minute * 60 + clock.second) * 1_000_000_000 + clock.microsecond * 1000
                if ns in wanted:
                    found[ns] = quote
        for leg in targets:
            quote = found[int(leg["book_ns"]) % DAY_NS]
            side = "bid" if leg["quantity"] > 0 else "ask"
            price = float(quote[f"{side}_price_1"] or 0)
            quantity = int(float(quote[f"{side}_volume_1"] or 0))
            fields = ["exch_time", "bid_price_1", "ask_price_1", "bid_volume_1", "ask_volume_1"]
            leg["quote"] = {key: quote[key] for key in fields}
            leg["mark_matches_raw"] = abs(price - leg["mark"]) < .00001
            leg["top_quantity_sufficient"] = quantity >= abs(leg["quantity"])
            # 不将缺失或回填价格默认为有效；未覆盖情况中止，要求单独诊断。
            assert leg["mark_matches_raw"], f"{symbol}估值与原盘口不符，需核查回填"
            bid, ask = float(quote["bid_price_1"]), float(quote["ask_price_1"])
            assert 0 < bid <= ask and float(quote["bid_volume_1"]) > 0 and float(quote["ask_volume_1"]) > 0
            leg["midpoint_pnl"] = ((bid + ask) / 2 - leg["cost"]) * leg["quantity"] * multiplier(symbol)
            leg["half_spread_cost"] = (ask - bid) / 2 * abs(leg["quantity"]) * multiplier(symbol)
            assert abs(leg["midpoint_pnl"] - leg["half_spread_cost"] - leg["pnl"]) < .001


def explain_episode(result):
    """中间价只用于算术拆解，不代表可成交价或经模型确认的公允价值。"""
    result["midpoint_pnl"] = sum(leg["midpoint_pnl"] for leg in result["legs"])
    result["half_spread_cost"] = sum(leg["half_spread_cost"] for leg in result["legs"])
    baseline = result["baseline"]
    if baseline:
        initial_midpoint = sum(leg["midpoint_pnl"] for leg in baseline["legs"])
        result["midpoint_change_since_baseline"] = result["midpoint_pnl"] - initial_midpoint
    midpoint, cost = result["midpoint_pnl"], result["half_spread_cost"]
    if result["stale"]:
        label = "旧报价延续，不能视为该时刻实时价差"
    elif baseline and all(leg["book_ns"] == original["book_ns"] for leg, original in zip(result["legs"], baseline["legs"])):
        label = "首次持仓快照的反向盘口估值损失"
    elif midpoint >= 0:
        label = "中间价估值未亏，买卖盘口及费息使净值为负"
    elif cost > abs(midpoint):
        label = "盘口估值折价为主，同时存在中间价浮亏"
    else:
        label = "中间价相对成交成本仍亏，叠加盘口及费息"
    result["cause"] = label
    result["explanation"] = (
        f"{label}。中间价浮盈亏{midpoint:,.2f}元，减去对手价估值折价{cost:,.2f}元，"
        f"得到浮盈亏{result['floating']:,.2f}元；加已实现毛损益{result['realized']:,.2f}元，"
        f"再扣手续费{result['fee']:,.2f}元、利息{result['interest']:,.2f}元，净收益{result['net']:,.2f}元。"
    )
    by_kind = {"future" if leg["symbol"].startswith("IM") else leg["symbol"].split("-")[1]: leg
               for leg in result["legs"]}
    if set(by_kind) == {"future", "C", "P"}:
        future, call, put = by_kind["future"], by_kind["C"], by_kind["P"]
        if (future["quantity"], call["quantity"], put["quantity"]) == (1, -2, 2):
            strike = float(call["symbol"].split("-")[-1])
            result["opening_edge"] = strike + call["cost"] - put["cost"] - future["cost"]
            result["opposite_mark_edge"] = future["mark"] - strike - call["mark"] + put["mark"]
            assert abs((result["opening_edge"] + result["opposite_mark_edge"]) * 200 - result["floating"]) < .001


def render_table(headers, rows):
    head = "".join(f"<th>{html.escape(str(value))}</th>" for value in headers)
    body = []
    for row in rows:
        cells = "".join(f"<td>{html.escape(str(value))}</td>" for value in row)
        body.append(f"<tr>{cells}</tr>")
    return f'<div class="table"><table><thead><tr>{head}</tr></thead><tbody>{"".join(body)}</tbody></table></div>'


def render_details(result):
    """逐段提供三腿价格、金额及报价时刻，保留陈旧和数量不足提示。"""
    content = [f'<p>首次超限：{result["start"]}；最亏：{result["trough"]}；'
               f'恢复到阈值以上：{result["recovery"]}。共{result["samples"]}张超限快照。</p>',
               f'<p>{result["explanation"]}</p>']
    rows = []
    for leg in result["legs"]:
        quote = leg["quote"]
        rows.append([leg["symbol"], leg["quantity"], f'{leg["cost"]:.2f}', leg["mark"],
                     f'{leg["pnl"]:,.2f}', quote["bid_price_1"], quote["ask_price_1"],
                     quote["bid_volume_1"], quote["ask_volume_1"], quote["exch_time"]])
    content.append(render_table(["合约", "手数（负为空）", "成交成本", "估值价", "浮盈亏/元",
                                 "买一", "卖一", "买量", "卖量", "实际使用的报价时刻"], rows))
    if "opening_edge" in result:
        content.append(f'<p>价差复算：成交开仓价差{result["opening_edge"]:.2f}点＋当前一档反向估值价差'
                       f'{result["opposite_mark_edge"]:.2f}点，乘以200元/点＝浮盈亏'
                       f'{result["floating"]:,.2f}元。开仓价差按实际成交均价计算，不是配置门槛。</p>')
    if result["baseline"]:
        change = result["midpoint_change_since_baseline"]
        content.append(f'<p>与首次同持仓、同成本快照（{result["baseline"]["time"]}）相比，'
                       f'中间价组合估值变动{change:+,.2f}元。正值表示估值改善，'
                       '所以累计净收益仍为负，不等于开仓后价差一直向不利方向变化。</p>')
    insufficient = [leg["symbol"] for leg in result["legs"] if not leg["top_quantity_sufficient"]]
    warning = "以下腿的平仓对手一档量不足以覆盖持仓：" + "、".join(insufficient) if insufficient else "各腿平仓对手一档量均覆盖持仓。"
    content.append(f'<p>盘口核对：估值逐项匹配原始CSV。{warning} 核心陈旧标记：{result["stale"]}。'
                   '一档全量估值不等于完整数量跨档成交结果，三腿同时成交也未由此保证。</p>')
    return "".join(content)


def render_report(run_name, parameters, capital, results, threshold, notes):
    """报告并列排名与全量明细，不把重复观察当成独立交易或已实现亏损。"""
    content = ["<h1>回测累计净亏损归因</h1>",
               f'<p>{parameters["start"]}—{parameters["end"]}；本金{float(parameters["initial_yuan"]):,.0f}元，'
               f'借款{float(parameters["borrowed_yuan"]):,.0f}元，年息{parameters["rate_percent"]}%，'
               f'开{parameters["open_points"]} / 平{parameters["exit_points"]}，{parameters["units"]}份，'
               f'{parameters["depth"]}档，延迟{parameters["latency_us"]}微秒，种子{parameters["seed"]}。</p>',
               f'<p>完整运行 {run_name}。期末累计净收益{capital[-1]["net"]:+,.2f}元（含未平仓浮盈亏）。</p>',
               f'<p><b>阈值：累计净收益≤−{threshold:,.0f}元，共{len(results)}段。</b>'
               '连续超限快照合并，跨日连续也合并；每段取最亏点排序。恢复仅指回到亏损阈值以上，不等于转盈。'
               '这些是亏损区间，不是独立交易，金额不可相加。</p>',
               f'<p>来源共{len(capital)}张资金快照，包含分钟采样、成交/委托变化、资金风险极值及日末等记录。'
               '<b>排名仅覆盖已记录快照，不保证覆盖每个tick的瞬时极值。</b>'
               '这是相对期初资金的累计亏损，不是从历史高点计算的最大回撤。</p>',
               '<h2>怎样读这份账单</h2><p>累计净收益＝已实现毛损益＋浮动损益−手续费−利息。'
               '为分离盘口影响，再拆为：浮动损益＝中间价浮盈亏−对手价估值折价。'
               '每腿折价＝（卖一−买一）÷2×手数×乘数；中间价浮盈亏按实际成交成本计算。'
               '<b>中间价不是可成交价，也不等于公允价值。</b>旧报价的拆分只解释程序账面数字，不能解释当刻市场。</p>']
    if notes:
        content.append("<h2>本次核验结论</h2>" + "".join(f"<p>{html.escape(note)}</p>" for note in notes))
    ranking = [[item["rank"], item["trough"], f'{item["net"]:,.2f}',
                f'{item["midpoint_pnl"]:,.2f}', f'{item["half_spread_cost"]:,.2f}', item["cause"]]
               for item in results[:10]]
    content.append("<h2>最深的十段</h2>" + render_table(
        ["排名", "最亏快照时间", "累计净收益/元", "中间价浮盈亏/元", "对手价估值折价/元", "原因分类"], ranking))
    for result in results[:10]:
        content.append(f'<h2>第{result["rank"]}段 · {result["net"]:,.2f}元</h2>' + render_details(result))
    content.append('<h2>全部超限区间</h2><p>逐项展开可查看三腿账单与归因。'
                   '<a href="episodes.csv">下载区间表CSV</a> · <a href="analysis.json">下载核验数据JSON</a></p>')
    for result in results:
        content.append(f'<details><summary>#{result["rank"]}　{result["trough"]}　'
                       f'{result["net"]:,.2f}元　{result["cause"]}</summary>{render_details(result)}</details>')
    style = 'body{font:16px/1.7 Microsoft YaHei,sans-serif;margin:32px;color:#182433}table{border-collapse:collapse;width:100%;font-size:14px}td,th{border:1px solid #ccd3dc;padding:8px;text-align:right;white-space:nowrap}th{background:#e9eef4}.table{overflow:auto}h2{margin-top:36px}p{max-width:1200px}details{border-bottom:1px solid #ccd3dc;padding:12px}summary{cursor:pointer;font-weight:bold}'
    return '<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>累计净亏损归因</title><style>' + style + '</style><body>' + ''.join(content) + '</body></html>'


def analyze(run, data_root, output, threshold, notes_path):
    metadata = json.loads((run / "terminal-run.json").read_text())
    assert metadata["status"] == "completed" and metadata["mode"] == "historical"
    source = run / "output"
    capital = read_rows(source / "capital.csv")
    fills = read_rows(source / "fills.csv")
    marks = defaultdict(list)
    for row in read_rows(source / "capital-positions.csv"):
        marks[row["frame"]].append(row)
    symbols = {row["instrument"]: row["symbol"] for row in read_rows(source / "inputs.csv")}
    results = build_episodes(capital, marks, fills, symbols, float(metadata["profile"]["initial_yuan"]), threshold)
    attach_quotes(results, data_root)
    for result in results:
        explain_episode(result)
    output.mkdir(parents=True, exist_ok=True)
    fields = ["rank", "start", "trough", "recovery", "samples", "net", "realized", "floating", "fee", "interest",
              "stale", "midpoint_pnl", "half_spread_cost", "midpoint_change_since_baseline", "cause", "explanation"]
    with (output / "episodes.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(results)
    hashes = {name: hashlib.sha256((source / name).read_bytes()).hexdigest()
              for name in ["capital.csv", "capital-positions.csv", "fills.csv", "inputs.csv"]}
    evidence = dict(run=run.name, parameters=metadata["profile"], threshold=threshold,
                    recorded_frames=len(capital), episodes=results, source_sha256=hashes)
    (output / "analysis.json").write_text(json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf8")
    notes = json.loads(notes_path.read_text(encoding="utf8")) if notes_path else []
    page = render_report(run.name, metadata["profile"], capital, results, threshold, notes)
    (output / "report.html").write_text(page, encoding="utf8")
    keys = ["rank", "trough", "net", "midpoint_pnl", "half_spread_cost", "midpoint_change_since_baseline", "cause"]
    print(json.dumps(dict(episodes=len(results), top10=[{key: item[key] for key in keys}
          for item in results[:10]]), ensure_ascii=False))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", type=Path, required=True)
    parser.add_argument("--data", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--threshold", type=float, default=1000, help="累计净亏损阈值，元，默认1000")
    parser.add_argument("--notes", type=Path, help="已核验的人工结论，JSON字符串数组")
    args = parser.parse_args()
    if args.threshold <= 0:
        parser.error("阈值必须大于零")
    analyze(args.run, args.data, args.output, args.threshold, args.notes)
