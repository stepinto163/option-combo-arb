"""2025年四个合约区间的投资人报告：保留完整交易，不拼接独立账户绩效。"""
import base64
import hashlib
import html
import io
import json
from pathlib import Path
import zipfile

from build_investor_reports import ROOT, STYLE, load_case, table, performance_rows, activity_rows, money, percent
from investor_report_events import render_events
from exit_schedule_comparison import summarize

CASES = [
    ('IM2503', 'rolling-opposite-cross-period/IM2503/dynamic', 'rolling-opposite-cross-period/IM2503/baseline'),
    ('IM2506', '2025-IM2506-rolling-single-unit/dynamic', 'rolling-opposite-cross-period/IM2506/baseline'),
    ('IM2509', 'rolling-opposite-cross-period/IM2509/dynamic', 'rolling-opposite-cross-period/IM2509/baseline'),
    ('IM2512', '2025-IM2512-rolling-opposite-study/dynamic', '2025-IM2512-rolling-opposite-study/baseline'),
]
OUTPUT = ROOT/'docs/investor-reports/2025-rolling-opposite'
FILENAME = '2025年期货期权价差策略回测报告.html'
ZIPNAME = '2025年期货期权价差策略回测报告.zip'


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_cases():
    """只选指定四段；归档模型与本金一致性核对后读取，不改原交易或估值。"""
    result = []
    for symbol, current, baseline in CASES:
        data = load_case(current)
        policy = data['metadata']['capital_policy']
        assert policy['initial_cents'] == policy['borrowed_cents'] == 150000000
        assert policy['annual_rate'] == .03 and data['metadata']['latency_ms'] == .5
        assert data['metadata']['dynamic_entry_exit'] and data['metadata']['exit_mode'] == 'spread-only'
        assert data['metadata']['quote_depth'] == 5
        settings = json.loads((ROOT/'docs/reports'/current).parent.joinpath('preparation.json').read_text(encoding='utf-8'))['settings']
        assert settings == dict(window_trading_days=5, minimum_valid_minutes=600, exit_quantile=.75, funding_budget_natural_days=1, execution_buffer_points=.5, net_target_points=1., maximum_units=5)
        assert data['metadata']['seed'] == 20261201 and data['metadata']['loss_weight'] == 1
        expected = dict(future_margin_rate=.15, option_margin_rate=.15, future_fee_rate=.000023, future_close_today_rate=.00023, option_fee_cents=1500, stress_move=.10, stress_time_value_multiplier=1.5, stress_margin_multiplier=1.3)
        assert all(policy[key] == value for key, value in expected.items())
        data['baseline_source'] = baseline
        data['symbol'] = symbol
        data['source'] = current
        data['baseline'], _ = summarize(ROOT/'docs/reports'/baseline, '固定开7/平−4')
        data['activity'], _ = summarize(ROOT/'docs/reports'/current, symbol)
        result.append(data)
    return result


def grid(headers, rows, css='summary-table'):
    """宽表放在独立滚动容器，低分辨率仍可逐列查看，不缩成不可读小字。"""
    heading = ''.join('<th>'+html.escape(str(x))+'</th>' for x in headers)
    body = ''.join('<tr>'+''.join('<td>'+html.escape(str(x))+'</td>' for x in row)+'</tr>' for row in rows)
    return f'<div class="event-scroll"><table class="{css}"><thead><tr>{heading}</tr></thead><tbody>{body}</tbody></table></div>'


def headline(data):
    """合计只做独立损益相加，不把它除以150万元冒充全年账户收益率。"""
    realized = sum(row['metrics']['net_realized_cents'] for row in data)
    net = sum(row['capital']['net_pnl_cents'] for row in data)
    complete = sum(row['summary']['completed_held_cycles'] for row in data)
    active = sum(row['summary']['active'] for row in data)
    days = sum(row['metrics']['trading_days'] for row in data)
    cards = [('已实现净损益合计', money(realized), '元；扣费扣息'),
             ('含浮动净损益合计', money(net), '元；四段独立结果相加'),
             ('完整开平仓', str(complete), '次；含异常退出的全部周期见附表'),
             ('区间末未平组合', str(active), '组；保留浮动损益与实际费用'),
             ('历史覆盖', str(days), '个交易日；截至12月15日')]
    body = ''.join(f'<div class="kpi"><span>{a}</span><strong>{b}</strong><small>{c}</small></div>' for a,b,c in cards)
    return '<div class="kpis">'+body+'</div><p class="small">四段均以150万元独立空仓启动，未模拟连续换月。损益合计不是连续年度账户业绩，不计算统一年度年化收益或夏普比率。</p>'


def strategy_section():
    """说明可解释的入场经济账单及目标锁定，避免将滚动分位称为未来预测。"""
    rows = [
        ('开仓位置', '原固定开仓价差≥7点；现按最近5个交易日的对边可执行价差，逐分钟更新入场门槛。'),
        ('退出目标', '取对边有效分钟价差的75%分位。每笔开仓时锁定该目标，已有持仓不随新统计反复移动。'),
        ('成本覆盖', '开仓价差＋锁定退出目标，须覆盖往返手续费预算、整笔借款1自然日利息、0.5点执行缓冲及1点目标净空间。'),
        ('观察与时序', '每段先观察5个完整交易日；不足600个有效分钟不新开仓。只使用决策时刻之前的数据，按行权价、方向、份数分别统计。'),
        ('风险处置', '不设置第二天定时强平；保留资金风险及缺腿处置。历史分位不保证未来能达到，等待期间持续计息。'),
        ('份数限制', '当前执行配置最多1份。IM2506已按1份重跑；其余段为之前最多5份配置，实际IM2503曾开2份、IM2509和IM2512均为1份。')]
    formula = '开仓门槛＝（往返手续费预算＋1日借款利息）÷（200×份数）＋0.5＋1.0－历史退出目标'
    return '<section><h2>策略逻辑优化</h2>'+table(rows,'parameters')+'<p class="formula">'+formula+'</p><p class="small">价差单位为指数点；1份＝1手IM期货＋2手看涨期权＋2手看跌期权，每点200元。150万元、年息3%的1日利息预算约123.29元；实际账户按完整自然时间计息，空仓、观察期和节假日均不免息。两方向均可交易，五档数量必须足够。该优化不假设价差必然回到零。</p></section>'


def summary_section(data):
    """前后比较逐段呈现；IM2506份数变化与观察期差异明确披露。"""
    rows, performance = [], []
    for item in data:
        metrics, activity = item['metrics'], item['activity']
        rows.append([item['symbol'], f"{item['baseline']['net_equity_yuan']:,.2f}", money(metrics['net_realized_cents']),
                     money(item['capital']['net_pnl_cents']-metrics['net_realized_cents']), money(item['capital']['net_pnl_cents'])])
        performance.append([item['symbol'], percent(metrics['account_return']), percent(metrics['annualized_account_return']),
                            f"{metrics['sharpe']:.4f}", f"{activity['max_drawdown_yuan']:,.2f}"])
    return '<section><h2>分段结果与原规则对照</h2>'+grid(['合约','原固定规则账户净额','动态规则已实现净额','动态规则期末浮动','动态规则账户净额'],rows)+ '<p class="small">金额均为元，已扣手续费和全额融资利息。原规则为开7/平−4，同样不定时强平；动态规则新增首5日观察。IM2506还包含份数上限调整，差额不能全部归因于动态门槛。IM2512期末浮动−880元来自陈旧/不可执行盘口估值，仅供参考，不代表可按此价格退出。</p><h2>分段收益率与风险</h2>'+grid(['合约','账户收益率','简单年化','夏普比率','账户最大回撤（元）'],performance)+'<p class="small">收益率分母为每段150万元，包含借款；简单年化按各段自然日数折算，非年度收益预测。夏普基于每日末次账户估值，按252日折算、无风险利率0%；最大回撤使用区间内资金快照，可能大于日末净值图所见回撤。</p></section>'


def equity_chart(data):
    """四张独立净值图分别从1开始，保留全部交易日、亏损日和未平估值。"""
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    from matplotlib.font_manager import FontProperties
    from matplotlib.ticker import MaxNLocator, FormatStrFormatter
    font = FontProperties(fname='C:/Windows/Fonts/msyh.ttc')
    fig, axes = plt.subplots(2,2,figsize=(12,5.4),dpi=160)
    for axis, item in zip(axes.flat,data):
        dates = ['期初']+[r['day'][4:6]+'/'+r['day'][6:] for r in item['daily']]
        values = [1]+[float(r['equity_cents'])/item['capital']['initial_cents'] for r in item['daily']]
        axis.plot(values,color='#173e63',linewidth=1.5,marker='o',markersize=2.3)
        axis.axhline(1,color='#505050',linestyle='--',linewidth=.8)
        ticks = sorted({round(i*(len(values)-1)/4) for i in range(5)})
        axis.set_xticks(ticks,[dates[i] for i in ticks],fontproperties=font,fontsize=9)
        axis.set_title(item['symbol']+' · '+str(item['metrics']['trading_days'])+'个交易日',fontproperties=font,fontsize=11)
        axis.yaxis.set_major_locator(MaxNLocator(5))
        axis.yaxis.set_major_formatter(FormatStrFormatter('%.4f'))
        axis.grid(axis='y', color='#dce2e7')
        axis.spines[['top','right']].set_visible(False)
    fig.tight_layout(pad=2)
    buffer = io.BytesIO()
    fig.savefig(buffer, format='png', facecolor='white', metadata={'Software':'Backtest report'})
    plt.close(fig)
    return base64.b64encode(buffer.getvalue()).decode()


def segment_section(item):
    """分段保留收益、费用、占用、陈旧估值与全部交易事件，不筛去亏损周期。"""
    metadata, metrics, activity = item['metadata'], item['metrics'], item['activity']
    dates = metadata['start']+'—'+metadata['end']
    units = '、'.join(sorted({r['units'] for r in item['cycles']}))
    heading = f"<section class=segment data-symbol={item['symbol']}><h2>{item['symbol']}｜{dates}</h2>"
    info = f"{metrics['trading_days']}个交易日；配置最多{int(metadata['capital_policy']['max_batch_units'])}份，实际{units}份；已平完整周期平均{activity['mean_hours']:.2f}小时，最长{activity['max_hours']:.2f}小时。"
    note = f"时间加权资金占用率{activity['time_weighted_utilization']:.2%}；日末估值陈旧{metrics['stale_day_count']}日。日末净值为盘口估值，并非交易所结算净值。"
    if item['summary']['active']:
        last = next(r for r in item['cycles'] if r['flat_verified']=='0')
        note += f"期末未平：{last['open_day']}开仓，K={last['strike']}，{last['units']}份；目标可能长期不可达，期末浮动未扣未来平仓费用。"
    return heading+'<p class="small">'+info+'</p><div class="columns"><section><h3>收益与成本</h3>'+table(performance_rows(item))+'</section><section><h3>交易与资金</h3>'+table(activity_rows(item))+'</section></div><p class="small">'+note+'</p>'+render_events(item)+'</section>'


def render(data):
    """沿用上次投资人版式，无外链、网络资源或内部代码路径。"""
    extra = '.summary-table{min-width:760px;table-layout:auto}.summary-table th{width:auto;font-weight:600}.summary-table th,.summary-table td{text-align:right}.summary-table th:first-child,.summary-table td:first-child{text-align:left}.segment{border-top:2px solid #213f5a;margin-top:35px;padding-top:8px}.formula{background:#eef2f6;padding:12px;font-size:14px}.segment h3{font-size:15px}.kpi strong{font-size:23px}'
    header = '<header><div class="eyebrow">历史模拟回测 · 2025年研究报告</div><h1>中证1000期货期权价差策略</h1><div class="subtitle">滚动历史目标与动态开仓门槛</div><div class="period">2025年1月2日—12月15日｜四个合约区间｜231个交易日｜金额单位：人民币元</div></header>'
    chart = '<section><h2>分段账户净值</h2><img class="chart" alt="四段独立账户每日净值，包含期初、全部交易日及未平估值" src="data:image/png;base64,'+equity_chart(data)+'"><p class="caption">各段独立以1为期初净值，含浮动损益，已扣手续费与融资利息；四条序列不连接。不含12月16—31日，不能视作完整自然年度实盘业绩。</p></section>'
    notes = '<section class="notes"><h2>回测口径</h2><p>本报告为历史模拟，非实盘业绩。使用已录制五档盘口；0.5ms为模拟延迟，前后盘口概率撮合未经真实委托记录校准，权重1、固定种子20261201。信号仅依赖当时可知的历史数据，成交模拟使用相邻盘口。</p><p>每段150万元全部借入、年息3%；手续费假设为期货开仓及平昨万分之0.23、平今万分之2.3，期权15元/手。期货保证金率15%、期权卖方调整系数15%，未假设组合保证金抵扣；这些统一假设不代表2025年逐日实际柜台标准。</p><p>压力情景：标的上下10%、期权时间价值乘1.5、保证金比例乘1.3。压力占用率不是风险发生概率。统计期内的异常退出、未平仓和费用均保留。</p><p>策略方案在已观察的历史数据上形成，本报告不是严格未见样本检验。缩短等待、提高周转和降低风险是设计目标，不是收益保证。借款计息覆盖各独立区间；合计不补造区间间隙、换月成本或旧仓到期结算。</p></section>'
    return '<!doctype html><html lang="zh-CN"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>2025年期货期权价差策略回测报告</title><style>'+STYLE+extra+'</style></head><body><main>'+header+headline(data)+strategy_section()+summary_section(data)+chart+notes+''.join(segment_section(x) for x in data)+'<footer>报告编制日期：2026年12月13日</footer></main></body></html>'


def main():
    """只外发单一自包含HTML；来源哈希另存维护目录，不放入外发压缩包。"""
    data = load_cases()
    OUTPUT.mkdir(parents=True, exist_ok=True)
    path = OUTPUT/FILENAME
    path.write_bytes(render(data).encode())
    with zipfile.ZipFile(OUTPUT/ZIPNAME,'w',compression=zipfile.ZIP_DEFLATED) as bundle:
        bundle.write(path,path.name)
    evidence = {item['symbol']:{'source':item['source'],'files':{name:digest(ROOT/'docs/reports'/item['source']/name) for name in ['run-metadata.json','cycles.csv','daily-returns.csv','performance-metrics.json','capital-summary.json','summary.json','decisions.csv','orders.csv','fills.csv']}} for item in data}
    for item in data:
        evidence[item['symbol']]['baseline_source'] = item['baseline_source']
        evidence[item['symbol']]['baseline_files'] = {name:digest(ROOT/'docs/reports'/item['baseline_source']/name) for name in ['run-metadata.json','capital-summary.json','engine-summary.json','cycles.csv']}
    (OUTPUT/'source-manifest.json').write_bytes((json.dumps(evidence,ensure_ascii=False,indent=2)+'\n').encode())
    print(json.dumps({'cycles':sum(len(x['cycles']) for x in data),'net_realized':sum(x['metrics']['net_realized_cents'] for x in data)/100,'net_equity':sum(x['capital']['net_pnl_cents'] for x in data)/100,'bytes':path.stat().st_size}))


if __name__=='__main__':
    main()
