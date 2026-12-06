"""从已归档回测生成三份无外链、无附属资源的投资人简版，不重新计算交易。"""
import argparse
import base64
import csv
import html
import io
import json
import math
from pathlib import Path
import zipfile

from investor_report_events import render_events


ROOT = Path(__file__).resolve().parents[1]
CASES = (
    ('2026-05-11-to-06-05-depth5-1m-rate3', '方案一', '100万元 · 10ms', '01_100万元_10ms.html'),
    ('2026-05-11-to-06-05-depth5-1m-rate3-0.5ms', '方案二', '100万元 · 0.5ms', '02_100万元_0.5ms.html'),
    ('2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4', '方案三',
     '150万元 · 0.5ms · 7/−4阈值', '03_150万元_0.5ms_开7平负4.html'),
)


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def read_csv(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def money(cents):
    return f'{float(cents) / 100:,.2f}'


def percent(value):
    return '不适用' if value is None else f'{value:.4%}'


def table(rows, extra_class=''):
    """所有单元格按文本转义；对外页面不包含指向内部证据的超链接。"""
    body = ''.join('<tr><th>' + html.escape(str(label)) + '</th><td>'
                   + html.escape(str(value)) + '</td></tr>' for label, value in rows)
    return f'<table class="{extra_class}"><tbody>{body}</tbody></table>'


def load_case(name):
    """先核对归档状态与会计恒等式，防止展示口径混用或把浮盈当已实现收益。"""
    folder = ROOT / 'docs/reports' / name
    data = {key: read_json(folder / filename) for key, filename in (
        ('metadata', 'run-metadata.json'), ('summary', 'summary.json'),
        ('capital', 'capital-summary.json'), ('metrics', 'performance-metrics.json'))}
    data['daily'] = read_csv(folder / 'daily-returns.csv')
    data['cycles'] = read_csv(folder / 'cycles.csv')
    for key in ('decisions', 'orders', 'fills'):
        data[key] = read_csv(folder / f'{key}.csv')
    metadata, summary, capital, metrics = (data[key] for key in ('metadata', 'summary', 'capital', 'metrics'))
    if metadata['state'] != 'completed_and_independently_checked' or summary['execution_stopped']:
        raise ValueError(f'回测未完整核验或提前停止：{name}')
    realized = summary['realized_gross_cents'] - capital['fee_cents'] - capital['interest_cents']
    if not math.isclose(realized, metrics['net_realized_cents'], abs_tol=0.01):
        raise ValueError(f'已实现净收益不一致：{name}')
    if not math.isclose(capital['ending_equity_cents'] - capital['initial_cents'], capital['net_pnl_cents'], abs_tol=0.01):
        raise ValueError(f'账户权益不一致：{name}')
    if not math.isclose(float(data['daily'][-1]['equity_cents']), capital['ending_equity_cents'], abs_tol=0.01):
        raise ValueError(f'净值曲线终值不一致：{name}')
    if len(data['daily']) != metrics['trading_days']:
        raise ValueError(f'每日记录不完整：{name}')
    return data


def equity_chart(data, font_path):
    """绘制每日末次估值净值；包含期初1.0和亏损日期，不截去不利时段。"""
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    from matplotlib.font_manager import FontProperties
    from matplotlib.ticker import FormatStrFormatter, MaxNLocator

    font = FontProperties(fname=str(font_path))
    initial = data['capital']['initial_cents']
    values = [1.0] + [float(row['equity_cents']) / initial for row in data['daily']]
    dates = ['期初'] + [row['day'][4:6] + '/' + row['day'][6:] for row in data['daily']]
    fig, axis = plt.subplots(figsize=(10.6, 2.35), dpi=160)
    axis.plot(range(len(values)), values, color='#173e63', linewidth=1.8,
              marker='o', markersize=3.4, markerfacecolor='#17212b', markeredgewidth=0)
    axis.axhline(1.0, color='#65717d', linestyle='--', linewidth=0.8)
    axis.yaxis.set_major_formatter(FormatStrFormatter('%.4f'))
    axis.yaxis.set_major_locator(MaxNLocator(5))
    ticks = [0, 1, 5, 10, 15, 20]
    axis.set_xticks(ticks, [dates[index] for index in ticks], fontproperties=font, fontsize=9)
    axis.tick_params(axis='both', labelsize=9, length=0, pad=7)
    axis.grid(axis='y', color='#e1e5e9', linewidth=0.7)
    axis.spines[['top', 'right']].set_visible(False)
    axis.spines[['left', 'bottom']].set_color('#c4cbd2')
    axis.margins(x=0.015, y=0.18)
    fig.subplots_adjust(left=0.075, right=0.985, top=0.94, bottom=0.18)
    buffer = io.BytesIO()
    fig.savefig(buffer, format='png', facecolor='white', metadata={'Software': 'Backtest report'})
    plt.close(fig)
    return base64.b64encode(buffer.getvalue()).decode('ascii')


def strategy_rows(data):
    metadata = data['metadata']
    policy = metadata['strategy_policy']
    capital = metadata['capital_policy']
    exits = [policy[key] for key in ('exit_threshold_points', 'exit_1030_points', 'exit_1330_points', 'exit_1430_points')]
    closing = f'反向价差 ≥ {exits[0]:g}点（全天）' if len(set(exits)) == 1 else '反向价差 ≥ −0.5点；次日起10:30 / 13:30 / 14:30依次为−1 / −1.5 / −2点'
    return [
        ('交易合约 / 配比', 'IM2606 / MO2606；每份期货1手、Call与Put各2手'),
        ('初始资金 / 借款', f"{money(capital['initial_cents'])} / {money(capital['borrowed_cents'])} 元"),
        ('融资年利率', f"{capital['annual_rate']:.2%}，按自然时间计息"),
        ('开仓 / 补腿门槛', f"价差 ≥ {policy['open_threshold_points']:g} / {policy['repair_threshold_points']:g} 点"),
        ('平仓门槛', closing),
        ('行情深度 / 模拟延迟', f"前{policy['quote_depth']}档 / {metadata['latency_ms']:g}ms"),
        ('退出安排', '不设定时退出；保留资金风险与异常退出'),
        ('交易手续费假设', '期货开仓及平昨万分之0.23，平今万分之2.3；期权15元/手'),
    ]


def performance_rows(data):
    capital, summary, metrics = (data[key] for key in ('capital', 'summary', 'metrics'))
    floating = capital['net_pnl_cents'] - metrics['net_realized_cents']
    return [
        ('已实现毛收益', money(summary['realized_gross_cents']) + ' 元'),
        ('交易手续费', '−' + money(capital['fee_cents']) + ' 元'),
        ('融资利息', '−' + money(capital['interest_cents']) + ' 元'),
        ('已实现净收益', money(metrics['net_realized_cents']) + ' 元'),
        ('期末浮动损益', money(floating) + ' 元'),
        ('含浮动损益净收益', money(capital['net_pnl_cents']) + ' 元'),
        ('期末账户权益', money(capital['ending_equity_cents']) + ' 元'),
        ('不含浮动损益：收益率 / 简单年化', percent(metrics['realized_only_return']) + ' / ' + percent(metrics['annualized_realized_only_return'])),
        ('含浮动损益：收益率 / 简单年化', percent(metrics['account_return']) + ' / ' + percent(metrics['annualized_account_return'])),
        ('夏普比率（日估值样本）', '不适用' if metrics['sharpe'] is None else f"{metrics['sharpe']:.4f}"),
    ]


def activity_rows(data):
    summary, capital = data['summary'], data['capital']
    closed = [row for row in data['cycles'] if row['flat_verified'] == '1']
    same_day = sum(row['open_day'] == row['close_day'] for row in closed)
    remaining = f"{summary['active']}组未平仓" if summary['active'] else '全部平仓'
    return [
        ('已结束周期 / 当日结束', f"{len(closed)} / {same_day}"),
        ('其中完整建仓后退出 / 异常处置', f"{summary['completed_held_cycles']} / {len(closed) - summary['completed_held_cycles']}"),
        ('期末持仓', remaining),
        ('最高持仓保证金', money(capital['maximum_margin_cents']) + ' 元'),
        ('最低可用资金', money(capital['minimum_available_cents']) + ' 元'),
        ('最高实际 / 压力资金占用率', f"{capital['maximum_utilization']:.2%} / {capital['maximum_stress_utilization']:.2%}"),
        ('资金风险退出 / 资金缺口观测', f"{capital['risk_exit_triggers']} / {capital['margin_call_frames']} 次"),
    ]


def selection_note(name):
    """候选报告保留选参区间和后段不利结果，不能将样本内优选写成独立业绩。"""
    if 'open7-exit4' not in name:
        return ''
    study = ROOT / 'docs/reports/2026-05-11-to-06-05-spread-study-1.5m'
    results = read_json(study / 'validate-results.json')
    baseline = next(row for row in results if row['name'] == 'baseline')
    selected = next(row for row in results if row['name'] == 'open7_exit4')
    return '<section class="selection"><h2>参数检验</h2><p>7/−4参数由5月11—29日六组候选比较选取。6月1—5日另以150万元空仓账户检验，结果如下。</p>' + table([
        ('7/−4参数：扣费扣息净收益', f"{selected['net_realized_yuan']:,.2f} 元"),
        ('同资金原规则：扣费扣息净收益', f"{baseline['net_realized_yuan']:,.2f} 元"),
    ]) + '<p class="small">后段检验收益低于原规则。全区间结果包含选参数据；本方案与100万元方案同时存在资金规模及阈值差异。</p></section>'


STYLE = '''
*{box-sizing:border-box}body{margin:0;background:#eceff2;color:#1d2731;font:15px/1.6 "Microsoft YaHei","PingFang SC",sans-serif}
main{max-width:1100px;margin:28px auto;background:#fff;padding:40px 46px}header{border-bottom:2px solid #213f5a;padding-bottom:19px}
.eyebrow{font-size:13px;letter-spacing:2px;color:#4e5b66}h1{font-size:27px;line-height:1.35;margin:7px 0 8px;font-weight:650}
.subtitle{font-size:17px}.period{font-size:13px;color:#53616d;margin-top:8px}.kpis{display:grid;grid-template-columns:repeat(5,minmax(0,1fr));gap:0;margin:24px 0 12px;border-bottom:1px solid #d4dbe1;padding-bottom:20px}
.kpi{padding-left:14px;border-left:1px solid #d4dbe1}.kpi:first-child{padding-left:0;border:0}.kpi span{display:block;color:#52616e;font-size:12px}.kpi strong{display:block;font-size:25px;font-weight:600;color:#183d60;margin:5px 0}.kpi small{font-size:12px;color:#52616e}
h2{font-size:17px;margin:22px 0 11px;border-left:3px solid #213f5a;padding-left:10px}.chart{width:100%;height:auto;display:block}.caption,.small{font-size:12px;color:#52616e;line-height:1.6;margin:5px 0 9px}
.columns{display:grid;grid-template-columns:1fr 1fr;gap:28px}table{width:100%;border-collapse:collapse;font-size:13px;table-layout:fixed}th,td{padding:8px 9px;border-bottom:1px solid #dce2e7;vertical-align:top;overflow-wrap:anywhere}th{text-align:left;font-weight:400;color:#445360;width:53%}td{text-align:right;font-variant-numeric:tabular-nums}tr:nth-child(odd){background:#f5f7f9}.parameters th{width:29%}.parameters td{text-align:left}.selection p{font-size:13px;margin:7px 0}.selection table{max-width:650px}.notes{margin-top:25px;border-top:1px solid #aab6c1;padding-top:13px}.notes h2{margin:0 0 8px;border:0;padding:0;font-size:14px}.notes p{font-size:12px;line-height:1.65;margin:6px 0;color:#46545f}footer{font-size:11px;color:#63707a;margin-top:22px;text-align:right}
.cycle-scroll,.event-scroll{overflow:auto;max-width:100%}.cycle-scroll{max-height:550px;border:1px solid #c8d1d9}.cycle-table{min-width:900px;table-layout:fixed}.cycle-table th,.cycle-table td{width:auto;font-size:12px}.cycle-table th:nth-child(1){width:10%}.cycle-table th:nth-child(2){width:23%}.cycle-table th:nth-child(3){width:25%}.cycle-table td:nth-child(-n+3){text-align:left}.cycle-table thead th{position:sticky;top:0;background:#e7edf2;color:#243f56;font-weight:600;z-index:1}.trading-events h3{font-size:15px;margin:20px 0 8px}.cycle-detail{margin:8px 0;border:1px solid #c8d1d9;border-radius:2px}.cycle-detail summary{cursor:pointer;padding:12px 13px;background:#f1f5f8;font-size:13px;font-weight:600}.event-body{padding:10px 13px}.event-table{min-width:850px;margin:10px 0 16px}.event-table th,.event-table td{width:auto;text-align:left;font-size:12px}.event-table th:nth-child(1){width:23%}.event-table th:nth-child(2){width:16%}.event-table thead th,.leg-table thead th{background:#e7edf2;color:#243f56;font-weight:600}.event-table .time{white-space:nowrap}.leg-table{min-width:760px}.leg-table th,.leg-table td{width:auto;font-size:12px}.leg-table th:first-child{width:27%;text-align:left}.leg-table td:first-child{text-align:left}.position-note{font-size:13px;font-weight:600}.trading-events{margin-top:30px}
@media(max-width:700px){main{margin:0;padding:22px 18px}h1{font-size:23px}.columns{grid-template-columns:1fr;gap:0}.kpis{grid-template-columns:repeat(2,minmax(0,1fr));gap:15px 0}.kpi{padding-left:9px}.kpi:nth-child(odd){padding-left:0;border:0}.kpi strong{font-size:21px}.kpi span{font-size:11px}table{font-size:12px}.parameters th{width:33%}.cycle-detail summary{font-size:12px}}
@media print{@page{size:A4;margin:12mm}body{background:white;font-size:10pt}main{margin:0;padding:0;max-width:none}h1{font-size:20pt}.chart{max-height:53mm;object-fit:contain}.kpis{margin:15px 0 8px;padding-bottom:12px}.kpi strong{font-size:21pt}h2{font-size:12pt;margin-top:15px}table{font-size:9pt}th,td{padding:5px 7px}section,.columns,.notes{break-inside:avoid}h2{break-after:avoid}p{orphans:3;widows:3}header{break-inside:avoid}.notes p,.caption,.small{font-size:8.5pt}*{-webkit-print-color-adjust:exact;print-color-adjust:exact}}
@media print{.kpi strong{font-size:16pt}.trading-events{break-inside:auto}.cycle-scroll{max-height:none;overflow:visible}.cycle-table{min-width:0}.cycle-table th,.cycle-table td{font-size:7.5pt;padding:4px}.cycle-table thead th{position:static}.cycle-detail{break-inside:auto}.event-table,.leg-table{min-width:0}.event-table th,.event-table td,.leg-table th,.leg-table td{font-size:7.5pt}.event-scroll{overflow:visible}.event-table .time{white-space:normal}}
'''


def render_case(name, number, title, data, chart):
    capital, metrics, metadata = (data[key] for key in ('capital', 'metrics', 'metadata'))
    policy = metadata['capital_policy']
    funding = f"{money(capital['borrowed_cents'])}元借款；年息{policy['annual_rate']:.0%}"
    cards = ''.join('<div class="kpi"><span>' + label + '</span><strong>' + value + '</strong><small>' + note + '</small></div>'
                    for label, value, note in (
                        ('已实现净收益（元）', money(metrics['net_realized_cents']), '已扣交易手续费及融资利息'),
                        ('含浮动损益净收益（元）', money(capital['net_pnl_cents']), '含期末未平仓估值'),
                        ('账户收益率', percent(metrics['account_return']), '按初始账户资金计算'),
                        ('简单年化收益率', percent(metrics['annualized_account_return']), '含浮动损益；样本折算'),
                        ('夏普比率', '不适用' if metrics['sharpe'] is None else f"{metrics['sharpe']:.4f}", '日估值样本；无风险利率0%')))
    notes = [
        '本报告为历史模拟回测，不代表实盘业绩。样本为IM2606/MO2606五档盘口，约500ms快照；撮合采用前后盘口概率模型，成交概率未经真实委托记录校准。延迟为模拟参数，结果仅基于一组固定随机序列。',
        f'资金口径：{funding}。收益率分母包含借款，非自有资金收益率。已扣模型交易手续费和全额借款利息；未平仓按期末买一/卖一价估值，未扣未来平仓费用。',
        f"简单年化按{metrics['elapsed_calendar_days']:.4f}个自然日折算，非全年收益预测。夏普采用20个交易日的末次账户估值，按252日年化、无风险年利率0%；其中{metrics['stale_day_count']}日的持仓估值超过1秒或跨日，并非正式结算净值。",
        '保证金按期货15%、期权卖方调整系数15%模拟，不假设组合保证金抵扣。压力情景为标的±10%、期权时间价值×1.5、保证金率×1.3；压力占用率不是风险发生概率。',
    ]
    return '<!doctype html><html lang="zh-CN"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>中证1000期货期权套利回测报告｜' + html.escape(title) + '</title><style>' + STYLE + '</style></head><body><main>' \
        + '<header><div class="eyebrow">历史模拟回测 · ' + number + '</div><h1>中证1000期货期权套利回测报告</h1><div class="subtitle">' + title + '</div><div class="period">2026年5月11日—6月5日　｜　20个交易日　｜　金额单位：人民币元</div></header>' \
        + '<div class="kpis">' + cards + '</div><section><h2>账户净值</h2><img class="chart" alt="每日末次账户估值净值，包含浮动损益，期初为1" src="data:image/png;base64,' + chart + '"><p class="caption">期初净值为1；每日末次账户估值，含持仓浮盈亏，已扣交易手续费及融资利息。</p></section>' \
        + '<div class="columns"><section><h2>收益与成本</h2>' + table(performance_rows(data)) + '</section><section><h2>交易与资金</h2>' + table(activity_rows(data)) + '<p class="small">周期包含完整组合平仓及未建齐后的异常处置；各资金极值分别统计，不一定发生在同一时点。</p></section></div>' \
        + '<section><h2>策略设置</h2>' + table(strategy_rows(data), 'parameters') + '<p class="small">价差以各腿可执行盘口计算；平仓门槛指反向交易价差。支持双向组合，按资金与盘口容量整批开平。</p></section>' \
        + selection_note(name) + '<section class="notes"><h2>统计口径与假设</h2>' + ''.join('<p>' + note + '</p>' for note in notes) + '</section>' \
        + render_events(data) + '<footer>报告编制日期：2026年12月6日</footer></main></body></html>'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, default=ROOT / 'docs/investor-reports/2026-05-11-to-06-05')
    parser.add_argument('--font', type=Path, default=Path('C:/Windows/Fonts/msyh.ttc'))
    args = parser.parse_args()
    if not args.font.is_file():
        parser.error('请通过--font指定可用中文字体文件')
    args.output.mkdir(parents=True, exist_ok=True)
    outputs = []
    for name, number, title, filename in CASES:
        data = load_case(name)
        page = render_case(name, number, title, data, equity_chart(data, args.font))
        output = args.output / filename
        output.write_text(page, encoding='utf8', newline='\n')
        outputs.append(output)
        print(f'REPORT {output.name} net_realized={money(data["metrics"]["net_realized_cents"])}')
    archive = args.output / '三组回测报告_20260511-20260605.zip'
    with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED) as bundle:
        for output in outputs:
            bundle.write(output, output.name)
    print(f'PACKAGE {archive.name}: {len(outputs)} self-contained reports')


if __name__ == '__main__':
    main()
