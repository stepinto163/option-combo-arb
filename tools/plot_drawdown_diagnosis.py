"""从原始盘口与资金快照绘制回撤图；缺侧不补价，报价阶梯不代表持续可成交。"""
import csv
import datetime as dt
import hashlib
import json
from pathlib import Path

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
import matplotlib.dates as mdates
from matplotlib.font_manager import FontProperties
import plotly.graph_objects as go
from plotly.subplots import make_subplots

from exit_schedule_comparison import records

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT/'docs/reports/2025-drawdown-diagnosis'
FONT = FontProperties(fname='C:/Windows/Fonts/msyh.ttc')
BLUE, ORANGE = '#00549e', '#a94b00'
CASES = [dict(key='IM2506', start='2025-04-07 14:05:00', end='2025-04-07 14:30:00', recovery='2025-04-07 14:27:40.400'),
         dict(key='IM2512', start='2025-10-13 09:30:00', end='2025-10-13 09:36:00', recovery='2025-10-13 09:30:59.700')]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def numeric(value):
    return float(value) if value else None


def quote_series(source, start, end):
    """保留窗口全部快照及窗口前最后一张；缺价或零量绘成空值，不沿用另一侧。"""
    path = Path(source['path'].replace('/mnt/d/', 'D:/'))
    assert digest(path) == source['sha256']
    with path.open(encoding='utf-8-sig', newline='') as stream:
        raw = list(csv.DictReader(stream))
    window, prior, minute = [], None, {}
    for row in raw:
        stamp = dt.datetime.fromisoformat(row['exch_time'])
        price = numeric(row['price'])
        bucket = stamp.replace(second=0, microsecond=0).isoformat()
        if price is not None:
            value = minute.setdefault(bucket, [price, price, price])
            value[:] = [price, min(value[1], price), max(value[2], price)]
        point = dict(time=stamp.isoformat(), latest=price)
        for side in ['bid', 'ask']:
            quantity = int(row[side+'_volume_1'])
            point[side] = numeric(row[side+'_price_1']) if quantity > 0 else None
            point[side+'_qty'] = quantity
        if stamp < start:
            prior = point
        elif stamp <= end:
            window.append(point)
    if prior is not None:
        window.insert(0, prior)
    assert window
    # 右端仅延续最后一次观测状态，保留原报价时刻用于悬停与年龄检查。
    for point in window:
        point['quote_time'] = point['time']
    if window[-1]['time'] < end.isoformat():
        window.append(dict(window[-1], time=end.isoformat()))
    return dict(symbol=source['symbol'], source_sha256=source['sha256'], points=window,
                minutes=[dict(time=k, last=v[0], low=v[1], high=v[2]) for k,v in sorted(minute.items())])


def load_case(case, evidence):
    """资金序列使用原始估值，不按新盘口反算或修平回撤。"""
    start, end = [dt.datetime.fromisoformat(case[key]) for key in ['start', 'end']]
    trough = evidence['snapshots'][-1]
    legs = [quote_series(leg['source'], start, end) for leg in trough['legs']]
    folder = ROOT/'docs/reports'/evidence['source']
    capital, prior = [], None
    for row in records(folder/'capital.csv'):
        stamp = dt.datetime.fromtimestamp(float(row['calendar_seconds']),dt.timezone.utc).replace(tzinfo=None)
        point = dict(time=stamp.isoformat(), equity=float(row['equity_cents'])/100, stale=int(row['stale']), frame=row['frame'])
        if stamp < start:
            prior = point
        elif stamp <= end:
            capital.append(point)
    if prior is not None:
        capital.insert(0,prior)
    assert any(row['frame']==trough['capital']['frame'] for row in capital)
    return dict(**case, legs=legs, capital=capital, trough=trough['market_time'],
                peak=evidence['snapshots'][0]['market_time'], peak_equity=float(evidence['snapshots'][0]['capital']['equity_cents'])/100,
                drawdown=evidence['intraday_drawdown_yuan'])


def decorate(axis, title, label):
    axis.set_title(title, fontproperties=FONT, fontsize=12, loc='left', pad=10)
    axis.set_ylabel(label, fontproperties=FONT, fontsize=10)
    axis.grid(alpha=.2)
    axis.spines[['top','right']].set_visible(False)
    axis.tick_params(labelsize=9)


def draw_detail(data):
    """四面板共用时间轴；线型与文字同时区分报价，空侧直接标注。"""
    fig, axes = plt.subplots(4,1,figsize=(13.6,12),sharex=True)
    for axis, leg in zip(axes[:3],data['legs']):
        times = [dt.datetime.fromisoformat(row['time']) for row in leg['points']]
        for side, label, color, style in [('bid','买一：卖出可参考',BLUE,'-'),('ask','卖一：买入可参考',ORANGE,'--')]:
            values = [row[side] if row[side] is not None else float('nan') for row in leg['points']]
            axis.step(times,values,where='post',color=color,linestyle=style,linewidth=1.6,label=label)
            if all(row[side] is None for row in leg['points']):
                axis.text(.02,.82, f'本窗口无有效{label.split("：")[0]}，不补价', transform=axis.transAxes,fontproperties=FONT,fontsize=11)
        decorate(axis,leg['symbol'],'指数点')
        axis.step(times,[row['latest'] for row in leg['points']],where='post',color='#555555',linestyle=':',linewidth=1.3,label='最近成交价')
        axis.legend(prop=FONT,loc='lower right',bbox_to_anchor=(1,1.02),ncol=3,frameon=False)
    call = data['legs'][1]
    highest = max((row for row in call['points'] if row['ask'] is not None),key=lambda row:row['ask'])
    axes[1].text(.02,.82,f"窗口最高卖一 {highest['ask']:g}；当张数量 {highest['ask_qty']}手（持仓需买回2手）",transform=axes[1].transAxes,fontproperties=FONT,fontsize=11)
    times = [dt.datetime.fromisoformat(row['time']) for row in data['capital']]
    axes[3].step(times,[row['equity']/10000 for row in data['capital']],where='post',color='#111111',linewidth=1.7)
    axes[3].axhline(data['peak_equity']/10000,color='#666666',linestyle=':',linewidth=1.1)
    decorate(axes[3],f"账户权益；回撤基准高点 {data['peak']}；最大回撤 {data['drawdown']:,.2f}元",'万元')
    for axis in axes:
        axis.axvline(dt.datetime.fromisoformat(data['trough']),color='#111111',linestyle=':',linewidth=1.4)
        axis.axvline(dt.datetime.fromisoformat(data['recovery']),color='#777777',linestyle='-.',linewidth=1.2)
        axis.set_xlim(dt.datetime.fromisoformat(data['start']),dt.datetime.fromisoformat(data['end']))
    axes[3].xaxis.set_major_formatter(mdates.DateFormatter('%H:%M:%S'))
    fig.suptitle(data['key']+' 回撤时段：报价与账户权益',fontproperties=FONT,fontsize=17,y=.99)
    fig.text(.09,.02,'黑色竖点线：权益低点；灰色点划线：Call卖一恢复时刻。阶梯表示最近观测状态，不保证持续可成交。',fontproperties=FONT,fontsize=11)
    fig.subplots_adjust(left=.09,right=.98,top=.94,bottom=.075,hspace=.42)
    fig.savefig(OUTPUT/(data['key']+'-detail.png'),dpi=160,facecolor='white')
    plt.close(fig)


def draw_day(data):
    """用分钟最后价及分钟高低范围呈现全天背景，午休断开，不丢分钟极值。"""
    fig, axes = plt.subplots(2,1,figsize=(13.6,6.8))
    for axis, item in zip(axes,data):
        points = item['legs'][0]['minutes']
        for session in [('09:00','12:00'),('13:00','16:00')]:
            subset = [p for p in points if session[0]<=p['time'][11:16]<=session[1]]
            times = [dt.datetime.fromisoformat(row['time']) for row in subset]
            axis.plot(times,[r['last'] for r in subset],color=BLUE,linewidth=1.5)
            axis.fill_between(times,[r['low'] for r in subset],[r['high'] for r in subset],color=BLUE,alpha=.18)
        axis.axvspan(dt.datetime.fromisoformat(item['start']),dt.datetime.fromisoformat(item['end']),color='#777777',alpha=.16)
        axis.axvline(dt.datetime.fromisoformat(item['trough']),color='#111111',linestyle=':')
        decorate(axis,item['key']+'｜'+item['start'][:10]+'｜灰色区域为下方放大时段','期货最新价 / 点')
        axis.xaxis.set_major_formatter(mdates.DateFormatter('%H:%M'))
    fig.tight_layout(pad=2)
    fig.savefig(OUTPUT/'futures-day.png',dpi=160,facecolor='white')
    plt.close(fig)


def interactive(data):
    """离线交互版保留所有窗口快照；图例可隐藏，悬停同时显示盘口数量和报价时间。"""
    titles = [leg['symbol'] for leg in data['legs']]+['账户权益（元），虚线为历史权益高点']
    figure = make_subplots(rows=4,cols=1,shared_xaxes=True,subplot_titles=titles,vertical_spacing=.09)
    for row, leg in enumerate(data['legs'],1):
        points=leg['points']
        for side,label,color,dash in [('bid','买一',BLUE,'solid'),('ask','卖一',ORANGE,'dash'),('latest','最近成交价','#555555','dot')]:
            figure.add_trace(go.Scatter(x=[p['time'] for p in points],y=[p[side] for p in points],
                mode='lines+markers',marker={'size':3},connectgaps=False,name=leg['symbol']+' '+label,
                line={'color':color,'dash':dash,'shape':'hv'},customdata=[[p.get(side+'_qty','—'),p['quote_time']] for p in points],
                hovertemplate='%{x}<br>价格 %{y}<br>数量 %{customdata[0]}手<br>报价时刻 %{customdata[1]}<extra>%{fullData.name}</extra>'),row=row,col=1)
    figure.add_trace(go.Scatter(x=[p['time'] for p in data['capital']],y=[p['equity'] for p in data['capital']],name='账户权益',
        mode='lines',line={'color':'#111111','shape':'hv'},customdata=[[p['stale']] for p in data['capital']],
        hovertemplate='%{x}<br>权益 %{y:,.2f}元<br>陈旧/缺侧标志 %{customdata[0]}<extra></extra>'),row=4,col=1)
    figure.add_hline(y=data['peak_equity'],line_dash='dot',row=4,col=1)
    for row in range(1,5):
        for when,dash in [(data['trough'],'dot'),(data['recovery'],'dashdot')]:
            figure.add_shape(type='line',x0=when,x1=when,y0=0,y1=1,xref='x'+(str(row) if row>1 else ''),yref=('y'+(str(row) if row>1 else '')+' domain'),line={'color':'#555555','dash':dash})
    figure.update_xaxes(range=[data['start'],data['end']],tickformat='%H:%M:%S')
    figure.update_layout(height=1200,template='plotly_white',font={'family':'Microsoft YaHei','size':13},margin={'t':140},legend={'orientation':'h','y':1.14},dragmode='zoom')
    payload=figure.to_html(include_plotlyjs=True,full_html=True,config={'displaylogo':False,'scrollZoom':True})
    note='<h2>'+data['key']+' 原始快照放大图</h2><p>点击图例隐藏/恢复线；框选放大、双击恢复。点线为权益低点，点划线为Call卖一恢复。缺侧留空；阶梯只维持最近观测状态，不保证连续可成交。IM2512的历史权益高点在9月30日，位于此窗口之外。</p>'
    payload=payload.replace('<body>','<body style="font-family:Microsoft YaHei;margin:16px">'+note)
    (OUTPUT/(data['key']+'-interactive.html')).write_bytes(payload.encode())


def main():
    evidence=json.loads((OUTPUT/'evidence.json').read_text(encoding='utf-8'))
    data=[load_case(case,item) for case,item in zip(CASES,evidence)]
    for item in data:
        draw_detail(item)
        interactive(item)
    draw_day(data)
    (OUTPUT/'chart-data.json').write_bytes((json.dumps(data,ensure_ascii=False,separators=(',',':'))+'\n').encode())
    print(json.dumps({'cases':[(d['key'],[len(l['points']) for l in d['legs']],len(d['capital'])) for d in data],'files':6}))


if __name__=='__main__':
    main()
