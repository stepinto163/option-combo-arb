"""逐笔账单阅读页：事前分类居前，事后成交独立展示，不汇总假想到期盈亏。"""
import html

LABELS = {'upper_negative':'零交割费也覆盖不了到期成本', 'fee_scenario_negative':'计入交割费预算后不足', 'positive_unverified':'账面有余量，持有能力未证实'}


def fmt(value):
    return '—' if value is None else f'{value:,.2f}'


def table(rows):
    return '<table class="detail">'+''.join('<tr><th>'+html.escape(label)+'</th><td>'+html.escape(str(value))+'</td></tr>' for label,value in rows)+'</table>'


def details(bill):
    s,a=bill['signal'],bill['actual']
    legs=[(symbol,f"{'买' if q>0 else '卖'}{abs(q)}手，触发时五档均价{p:g}点") for symbol,q,p in zip(bill['symbols'],s['quantities'],s['prices'])]
    capital,budget=s['capital'],s['opening_budget']
    account=[('期货名义金额（不是本金占用）',fmt(s['future_notional_yuan'])),
             ('期权收到 / 支付 / 净收到权利金',' / '.join(fmt(s[k]) for k in ('premium_in_yuan','premium_out_yuan','premium_net_yuan'))),
             ('预计开仓费 / 交割费预算',fmt(s['opening_fee_yuan'])+' / '+fmt(s['delivery_fee_reserve_yuan'])),
             ('开仓前现金（前快照补计利息）',fmt(s['pre_account']['collateral_yuan'])),
             ('假定建齐：期货 / 卖方期权保证金',fmt(capital['future_margin_yuan'])+' / '+fmt(capital['option_margin_yuan'])),
             ('假定建齐后可用 / 压力最低可用资金',fmt(capital['available_yuan'])+' / '+fmt(capital['stress_min_available_yuan'])),
             ('原引擎双方向保守开仓所需资金',fmt(float(budget['required_cents'])/100) if budget else '无该时刻记录，不用后来样本补填'),
             ('到期情景可覆盖的最大借款本金',fmt(s['max_supported_borrowing_yuan'])),
             ('覆盖到期费息所需开仓点差',fmt(s['required_entry_points'])),
             ('毛利扣开仓和交割预算后能付几天全额利息',fmt(s['break_even_days'])),
             ('真实末张盘口与决策均价差（期货/Call/Put）',' / '.join(fmt(x) for x in s['raw_minus_decision_points']))]
    actual=[('建齐状态','完整建仓' if a['complete'] else a['reason'])]
    if a['complete']:
        actual += [('建齐时刻',a['completed_at']),('实际三腿均价',' / '.join(fmt(p) for p in a['prices'])),
                   ('实际建仓价差 / 名义到期毛利',fmt(a['entry_spread'])+' / '+fmt(a['terminal_gross_yuan'])),
                   ('建仓后到期情景净额',fmt(a['net_scenario_yuan']))]
    observed=bill['observed_result']
    actual += [('原退出（未用于筛选）',observed['closed_at']+' / '+observed['exit_reason']),
               ('原毛损益 / 手续费（未分摊账户利息）',fmt(observed['gross_yuan'])+' / '+fmt(observed['fees_yuan']))]
    return '<details><summary>展开三腿、权利金、保证金与成交后复核</summary><h3>开仓时可知</h3>'+table(legs+account)+'<h3>成交后才可知，不参与分类</h3>'+table(actual)+'</details>'


def values(b):
    s=b['signal']
    return [b['symbol']+'/'+b['session'],b['opened_at'],str(b['strike'])+'/'+('卖合成' if b['direction']=='sell_synthetic' else '买合成'),fmt(s['entry_spread']),fmt(s['remaining_days']),fmt(s['terminal_gross_yuan']),fmt(s['interest_to_expiry_yuan']),fmt(s['net_upper_before_delivery_yuan']),fmt(s['net_scenario_yuan']),LABELS[s['classification']]]


def summary_rows(payload):
    result=[]
    for segment in payload['segments']:
        s=segment['summary'];counts=s['signal_classes']
        result.append([segment['spec']['name'],str(s['cycles']),str(counts.get('upper_negative',0)),str(counts.get('fee_scenario_negative',0)),str(counts.get('positive_unverified',0)),str(s['actual_complete'])])
    return result


NOTES = [
    '主判断：若开仓后不依赖提前平仓，独自承担整笔150万元、3%贷款直到到期，这笔交易能否覆盖成本。不是短线交易必亏判断；各笔假想到期利息时间重叠，禁止相加，不能据此计算筛选后的账户收益。',
    '名义到期毛收益＝有符号期货手数×200×(K−期货开仓价)＋期权净收入；三腿按1:2:2和同一结算价抵消。此恒等式未计资金时间价值、费用及资金路径。',
    '未扣交割费上限＝名义到期毛收益−开仓费−从开仓到到期15:00的全额贷款利息（约123.29元/自然日）。之前已发生利息是沉没成本，不重复计入。',
    '交割预算按开仓期货价代理未知结算价，期货万分之一、两条期权共4手各2元预留。两腿费用同时预留偏保守；没有引入未来结算价格，不等于券商最终收费。',
    '未达到自动行权最低盈利金额、利率或保证金变化、被迫退出等可能削弱理想终值。正值仅账面余量，不是确定可兑现利润。',
    '保证金是当时静态估算。压力沿用标的上下10%、时间价值×1.5、保证金率×1.3；不证明到期前每一步均有足够资金。原引擎预算按双方向保守估算，不是实际已占用保证金。',
    '最大可支持借款是假设其他成本不变的算术上限，不表示能自动归还贷款或该本金足够支付保证金。',
    '实际建仓与原退出结果另列事后复核，不用未来成交或平仓结果改变分类；缺腿不计算已锁定到期收益。原交易、收益和策略不变。',
    '若150万元已借入且不能归还，拒绝某笔交易也不会自动省下贷款利息。因此这是单笔持有到期承载能力，不是边际开仓决策或最优资金分配；闲置现金和卖方权利金沿用原模型不额外计投资收益。',
    '原始盘口只取开仓时刻及之前。同毫秒多条记录使用末张，可能与核心逐批决策顺序不同；价差判断仍使用原决策，不把行情复算值回填。',
]
HEADINGS=['合约/周期','开仓时间','K/方向','信号点差','距到期天数','名义到期毛利','全额贷款利息','未扣交割费上限','扣交割预算净额','事前分类']
SUMMARY_HEAD=['合约','周期','零交割费也不足','交割预算后不足','账面有余量未证实','实际完整建仓']


def text_report(payload):
    text=['# 开仓经济账单：2025 IM2512与2026 IM2606','',NOTES[0],'','| '+' | '.join(SUMMARY_HEAD)+' |','| --- | ---: | ---: | ---: | ---: | ---: |']
    text += ['| '+' | '.join(row)+' |' for row in summary_rows(payload)]
    text += ['','[可筛选HTML](report.html) · [CSV](bills.csv) · [计算与证据JSON](bills.json)','','## 逐笔事前判断','','| '+' | '.join(HEADINGS)+' |','| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |']
    text += ['| '+' | '.join(values(b))+' |' for s in payload['segments'] for b in s['bills']]
    text += ['','## 口径','']+NOTES[1:]+['','## 日期与费率来源','']
    text += [f"- [{s['spec']['name']}到期日{s['spec']['expiry']}]({s['spec']['expiry_source']})" for s in payload['segments']]
    text += [f"- [交割/行权费参考]({payload['config']['fee_reference']})；2026-12-13核对，未使用事后结算价。",'']
    return '\n'.join(text)


def render(output,payload):
    summary='<table><tr>'+''.join('<th>'+s+'</th>' for s in SUMMARY_HEAD)+'</tr>'+''.join('<tr>'+''.join('<td>'+v+'</td>' for v in row)+'</tr>' for row in summary_rows(payload))+'</table>'
    groups=[]
    for segment in payload['segments']:
        for b in segment['bills']:
            group=f'<tbody class="bill" data-symbol="{b["symbol"]}" data-state="{b["signal"]["classification"]}"><tr>'
            group+=''.join('<td>'+html.escape(v)+'</td>' for v in values(b))
            groups.append(group+f'</tr><tr><td colspan="10">{details(b)}</td></tr></tbody>')
    sources=' · '.join(f'<a href="{html.escape(s["spec"]["expiry_source"])}">{s["spec"]["name"]}到期{s["spec"]["expiry"]}</a>' for s in payload['segments'])
    document="""<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>开仓经济账单 · 150万元 / 年息3%</title>
<style>body{margin:0;background:#f4f6f8;color:#172330;font:16px/1.65 "Microsoft YaHei",sans-serif}main{max-width:1550px;margin:auto;padding:24px}h1{font-size:27px}h2{font-size:21px}h3{font-size:16px}.panel{background:white;border:1px solid #c7d0da;border-radius:7px;padding:16px;margin:16px 0}.notice{border-left:5px solid #00549e;padding:12px;background:#eaf1f7}.scroll{overflow:auto}table{border-collapse:collapse;width:100%;font-size:14px}th,td{border-bottom:1px solid #d3dbe3;padding:9px;text-align:right;white-space:nowrap}th{background:#edf2f6}th:first-child,td:first-child{text-align:left}.detail th,.detail td{white-space:normal;text-align:left}.detail th{width:45%}summary{cursor:pointer;text-align:left;font-weight:bold}a{color:#00549e}input,select,button{font:inherit;padding:7px;max-width:100%;box-sizing:border-box}.controls{display:flex;gap:10px;flex-wrap:wrap;align-items:center}.bill[data-state="upper_negative"]>tr:first-child{border-left:4px solid #222}.bill[data-state="fee_scenario_negative"]>tr:first-child{border-left:4px dashed #a95600}.bill[data-state="positive_unverified"]>tr:first-child{border-left:4px solid #00549e}[hidden]{display:none!important}@media(max-width:650px){main{padding:10px}.panel{padding:10px}h1{font-size:23px}}</style><main>
<h1>开仓经济账单：150万元全部借入，年息3%</h1><p>2025 IM2512：9月16日—12月15日 · 2026 IM2606：5月11日—6月5日 · 原回测逐笔补充，未改交易。</p>
<div class="notice"><strong>这笔交易若一直持有到期，能否独自承担整笔贷款成本？</strong><p>__NOTICE__</p></div>
<section class="panel"><h2>只用开仓时已知信息分类</h2><div class="scroll">__SUMMARY__</div><p>第一类即便交割费为零也不足；第二类计入交割预算后不足；第三类账面有余量，持有能力未证实。全部金额单位为元。</p></section>
<section class="panel"><h2>87笔开仓账单</h2><div class="controls"><label>合约 <select id="symbol"><option value="">全部</option><option>IM2512</option><option>IM2606</option></select></label><label>分类 <select id="state"><option value="">全部</option><option value="upper_negative">零交割费也不足</option><option value="fee_scenario_negative">交割预算后不足</option><option value="positive_unverified">账面有余量未证实</option></select></label><input id="query" placeholder="搜索日期、周期或行权价"><button id="clear">清除</button><span id="count"></span></div><p><a href="bills.csv">下载CSV</a> · <a href="report.md">文本报告</a> · <a href="bills.json">计算与证据</a></p><div class="scroll"><table id="bills"><thead><tr>__HEAD__</tr></thead>__ROWS__</table></div></section>
<section class="panel"><h2>口径与边界</h2>__NOTES__<p>日期核对：__SOURCES__ · <a href="__FEES__">交割/行权费参考</a>。只核对规则日期，不使用事后结算价格。</p></section></main>
<script>const el=id=>document.getElementById(id);function filter(){let n=0;for(const row of document.querySelectorAll('tbody.bill')){const ok=(!el('symbol').value||row.dataset.symbol===el('symbol').value)&&(!el('state').value||row.dataset.state===el('state').value)&&row.textContent.toLowerCase().includes(el('query').value.trim().toLowerCase());row.hidden=!ok;if(ok)n++;}el('count').textContent=`显示 ${n} 笔`;}for(const id of ['symbol','state','query'])el(id).addEventListener('input',filter);el('clear').onclick=()=>{for(const id of ['symbol','state','query'])el(id).value='';filter();};filter();</script></html>"""
    document=document.replace('__NOTICE__',NOTES[0]).replace('__SUMMARY__',summary).replace('__HEAD__',''.join('<th>'+h+'</th>' for h in HEADINGS)).replace('__ROWS__',''.join(groups)).replace('__NOTES__',''.join('<p>'+html.escape(n)+'</p>' for n in NOTES[1:])).replace('__SOURCES__',sources).replace('__FEES__',html.escape(payload['config']['fee_reference']))
    (output/'report.html').write_bytes(document.encode())
    (output/'report.md').write_bytes(text_report(payload).encode())
