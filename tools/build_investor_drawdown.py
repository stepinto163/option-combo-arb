"""生成投资人回撤补充说明：归档成交/盘口核对，真实观测点绘图，单文件离线交付。"""
import base64
import csv
import datetime as dt
import hashlib
import html
import json
from pathlib import Path
import zipfile

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
import matplotlib.dates as mdates
from matplotlib.font_manager import FontProperties

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'docs/reports/2025-drawdown-diagnosis'
OUTPUT = ROOT / 'docs/investor-reports/2025-drawdown-explanation'
TITLE = '2025年极端行情与组合回撤说明'
FONT = FontProperties(fname='C:/Windows/Fonts/msyh.ttc')
BLUE, ORANGE = '#00549e', '#a94b00'


def read_rows(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_events():
    """以真实成交均价复算低点三腿损益，校验完整周期已实现收益和费用。"""
    evidence = json.loads((SOURCE / 'evidence.json').read_text(encoding='utf-8'))
    charts = json.loads((SOURCE / 'chart-data.json').read_text(encoding='utf-8'))
    result = []
    for item, chart, session in zip(evidence, charts, ['14', '17']):
        folder = ROOT / 'docs/reports' / item['source']
        fills = [r for r in read_rows(folder / 'fills.csv') if r['session'] == session]
        cycle = next(r for r in read_rows(folder / 'cycles.csv') if r['session'] == session)
        legs = []
        for index, leg in enumerate(item['snapshots'][-1]['legs']):
            instrument = str(leg['mark']['instrument'])
            opens = [r for r in fills if r['instrument'] == instrument and r['offset'] == '0']
            quantity = sum(int(r['quantity']) for r in opens)
            entry = sum(float(r['price_points']) * int(r['quantity']) for r in opens) / quantity
            mark = float(leg['mark']['mark_points'])
            signed = int(leg['mark']['quantity'])
            pnl = (mark - entry) * signed * (200 if index == 0 else 100)
            assert abs(signed) == quantity
            legs.append(dict(symbol=leg['symbol'], quantity=signed, entry=entry, mark=mark, pnl=pnl))
            raw = Path(leg['source']['path'].replace('/mnt/d/', 'D:/'))
            assert sha(raw) == leg['source']['sha256']
        gross = sum(int(r['realized_cents']) for r in fills) / 100
        fees = sum(int(r['fee_cents']) for r in fills) / 100
        assert abs(gross - int(cycle['realized_gross_cents']) / 100) < 1e-8
        assert abs(fees - int(cycle['fee_cents']) / 100) < 1e-8
        result.append(dict(evidence=item, chart=chart, cycle=cycle, legs=legs,
                           gross=gross, fees=fees, net=gross-fees,
                           floating=sum(leg['pnl'] for leg in legs), folder=folder))
    assert abs(result[0]['floating'] + 163600) < 1e-7
    assert abs(result[1]['floating'] + 164240) < 1e-7
    return result


def plot_observations(event):
    """仅画原记录点；删除绘图边界延续点，不跨行情空档补线。"""
    data = event['chart']
    fig, axes = plt.subplots(4, 1, figsize=(12.8, 11), sharex=True)
    for axis, leg in zip(axes[:3], data['legs']):
        points = [p for p in leg['points'] if p['time'] == p['quote_time'] and
                  data['start'].replace(' ', 'T') <= p['time'] <= data['end'].replace(' ', 'T')]
        for field, label, color, marker in [('bid', '买一', BLUE, 'o'),
                                          ('ask', '卖一', ORANGE, 's'),
                                          ('latest', '最近成交价', '#555555', 'x')]:
            valid = [p for p in points if p[field] is not None]
            axis.scatter([dt.datetime.fromisoformat(p['time']) for p in valid],
                         [p[field] for p in valid], s=13, color=color, marker=marker, label=label, linewidths=.7)
        missing = [name for field, name in [('bid', '买一'), ('ask', '卖一')] if all(p[field] is None for p in points)]
        if missing:
            axis.text(.02, .82, '本窗口无有效' + '、'.join(missing), transform=axis.transAxes, fontproperties=FONT)
        axis.set_title(leg['symbol'], loc='left', fontproperties=FONT, fontsize=12, pad=12)
        axis.set_ylabel('指数点', fontproperties=FONT)
        axis.legend(prop=FONT, ncol=3, loc='lower right', bbox_to_anchor=(1, 1.01), frameon=False)
    capital = data['capital']
    axes[3].step([dt.datetime.fromisoformat(p['time']) for p in capital],
                 [p['equity'] / 10000 for p in capital], where='post', color='#111111', linewidth=1.6)
    axes[3].set_title('账户指示权益（原回测记录，含费息）', loc='left', fontproperties=FONT, fontsize=12)
    axes[3].set_ylabel('万元', fontproperties=FONT)
    for axis in axes:
        axis.axvline(dt.datetime.fromisoformat(data['trough']), color='#111111', linestyle=':', linewidth=1)
        axis.axvline(dt.datetime.fromisoformat(data['recovery']), color='#777777', linestyle='-.', linewidth=1)
        axis.grid(alpha=.16)
        axis.spines[['top', 'right']].set_visible(False)
        axis.set_xlim(dt.datetime.fromisoformat(data['start']), dt.datetime.fromisoformat(data['end']))
    axes[3].xaxis.set_major_formatter(mdates.DateFormatter('%H:%M:%S'))
    fig.suptitle(data['key'] + '｜' + data['start'][:10] + '｜报价观测点与账户估值', fontproperties=FONT, fontsize=16)
    fig.text(.09, .02, '报价仅画原记录点；空白表示无记录或该侧缺失。点线为权益低点，点划线为Call卖一恢复。', fontproperties=FONT, fontsize=10)
    fig.subplots_adjust(left=.09, right=.98, top=.92, bottom=.075, hspace=.48)
    path = OUTPUT / (data['key'] + '-observations.png')
    fig.savefig(path, dpi=155, facecolor='white')
    plt.close(fig)
    return path


def table(headers, rows):
    header = '<thead><tr>' + ''.join('<th>' + html.escape(str(v)) + '</th>' for v in headers) + '</tr></thead>'
    body = '<tbody>' + ''.join('<tr>' + ''.join('<td>' + html.escape(str(v)) + '</td>' for v in row) + '</tr>' for row in rows) + '</tbody>'
    return '<div class="scroll"><table>' + header + body + '</table></div>'


def picture(path, caption):
    data = base64.b64encode(path.read_bytes()).decode()
    return '<figure><img alt="' + html.escape(caption) + '" src="data:image/png;base64,' + data + '"><figcaption>' + html.escape(caption) + '</figcaption></figure>'


def event_section(event, number, intro):
    """同一低点展开持仓成本及三腿损益；账户回撤与单组合浮亏分别列示。"""
    cycle, data = event['cycle'], event['chart']
    body = f'<section><h2>{number}. {data["key"]}：{data["start"][:10]}</h2><p>{intro}</p>'
    body += f'<p>持仓：期货多1手、Call空2手、Put多2手；行权价{cycle["strike"]}。开仓信号：{cycle["open_day"]} {cycle["open_time"]}；三腿模拟成交在该时刻后0.5毫秒完成。</p>'
    body += table(['合约 / 持仓', '开仓成交均价', '账户低点时估值', '单腿毛浮盈亏（元）'],
                  [[leg['symbol'] + (' 多' if leg['quantity'] > 0 else ' 空') + str(abs(leg['quantity'])) + '手',
                    f'{leg["entry"]:g}', f'{leg["mark"]:g}', f'{leg["pnl"]:+,.2f}'] for leg in event['legs']] +
                  [['组合合计', '相对实际开仓成本', data['trough'], f'{event["floating"]:+,.2f}']])
    body += '<p class="note">价格单位：指数点。期货每点每手200元，期权每点每手100元。多头盈亏＝（估值−开仓价）×数量×乘数；空头方向相反。表内为未扣费息的指示浮盈亏，不是足量可执行平仓损益。</p>'
    if data['key'] == 'IM2506':
        body += '<p>期货从开仓5613.2跌至5432.6，产生36,120元浮亏，Put上涨抵消其中24,520元。主要估值冲击来自Call卖一936.8：当时买一103.2、最近成交142，可见卖方总量仅1手。期货无买盘，模型借用卖一5432.6估值；Put买一573.2、数量3手，无卖盘。</p>'
        body += '<p>当天688张完整持仓资金快照中，最大毛浮亏为163,600元，首次记录于14:27:02.400。14:08组合曾浮盈4,800元，因此组合峰谷下降为4,800＋163,600＝168,400元；加上两时点之间约1.68元账户利息，对应168,401.68元账户回撤。期货在这两个峰谷时点均已跌停，故该段新增回撤中期货贡献为0，不代表开仓以来期货没有亏损。</p>'
        body += '<p>14:27:39.300账户低点时，Call与Put报价分别已36.9秒、105.9秒未更新。14:27:40.400，Call卖一恢复为197.4、数量3手，后续账户估值回升，期间未新增成交。</p>'
    else:
        body += '<p>低点时，期货买一7185.8、卖一7187.6，仍有双边报价。Call买一240、卖一1041且可见卖方总量仅1手；Put买一400、卖一485。三腿报价年龄均为0.4秒，但新鲜报价仍可能极宽或不足量。09:30:59.700，Call卖一恢复为240.4、数量6手。</p>'
        body += '<p>单组合低点毛浮亏164,240元，与账户回撤165,455.68元不是同一口径。账户高点在9月30日14:58，早于本笔开仓；差额涉及此前账户收益、费用和利息。期货上涨带来5,560元浮盈，没有抵消按极端卖一计出的Call空头浮亏。</p>'
    body += picture(plot_observations(event), '上三图为真实报价记录点，下图为已保存资金快照；不同面板纵轴范围不同。')
    if data['key'] == 'IM2506':
        body += '<p class="note">14:05—14:30期货有1,151条记录，价格均为5432.6。Call仅36条、Put仅29条；最大记录间隔分别为2分47秒、8分24秒。记录空档不能证明市场报价一直不变，也不能区分真实无更新与漏录。Call尖峰拉大纵轴，小幅变动在全幅图上不明显。</p>'
    body += f'<p><strong>最终模拟退出：</strong>{cycle["close_day"]} {cycle["close_time"]}，持仓归零。毛收益{event["gross"]:,.2f}元，手续费{event["fees"]:,.2f}元，扣手续费后{event["net"]:,.2f}元；未分摊全账户融资利息。没有按上述极端Call卖价实际模拟平仓。</p></section>'
    return body


def build_page(events):
    rows = []
    for label, field in [('盘中账户指示估值最大回撤（元）', 'intraday_drawdown_yuan'), ('仅日末快照最大回撤（元）', 'daily_drawdown_yuan')]:
        rows.append([label] + [f'{e["evidence"][field]:,.2f}' for e in events])
    body = '<header><p class="eyebrow">回测风险补充说明 · 2026年12月16日</p><h1>' + TITLE + '</h1><p>IM2506与IM2512两次盘中异常盘口事件</p></header>'
    body += '<section><h2>1. 结论与口径</h2><p>两次约16万元的账户回撤，主要受到空头Call极宽卖价的估值影响。低点时三腿均已完整建仓，但盘口不足以支持整组同步、足量退出。回撤金额属于模型指示估值，不能直接解释为已实现损失；最终模拟平仓盈利，也不意味着当时没有流动性和资金风险。</p>'
    body += table(['项目', 'IM2506', 'IM2512'], rows)
    body += '<p>盘中回撤在各自合约回测区间内，逐张比较“此前最高账户权益−当前权益”，取最大值，不按天清零、不累加每次下跌。快照间隔并不固定；日末指标只取每日最后一张快照，仍采用同一估值模型，均不是经托管复核的基金净值回撤。</p>'
    body += '<p>两段账户初始资金各150万元，按全额借入、年利率3%计息；本说明沿用五档盘口、0.5毫秒概率撮合回测。概率模型未经过实盘校准，以下成交均为模拟结果。两次案例用于解释原报告中的突出回撤，不代表全部异常事件普查。</p>'
    body += picture(SOURCE / 'futures-day.png', '期货全天走势：分钟最后记录的最新成交价及分钟高低范围；灰色区域为后文放大时段，午休断开。') + '</section>'
    body += event_section(events[0], 2, '4月7日是清明假期后A股及中金所股指期货恢复交易的首个交易日。此前美方宣布新关税、中方宣布反制，全球市场剧烈波动；当日期货大幅下跌并触及跌停。关税冲突属于重要同期背景，不能仅凭时间先后认定某项政策单独导致跌停，更不能直接解释14:27的Call盘口异常。')
    body += event_section(events[1], 3, '10月13日处于贸易摩擦消息引发市场波动的背景下，IM2512低开后回升。具体Call卖盘为何突然稀疏，现有快照不能区分成交消耗、撤单或数据问题。')
    body += '<section><h2>4. 风险含义</h2>'
    body += table(['风险', '本次观察与解释'], [
        ['估值可靠性', '多头按买一、空头按卖一；缺侧回退到另一侧，且整笔数量按一档价格估值。极端单档、缺侧和陈旧报价会显著影响账面结果。'],
        ['退出流动性', 'Call平空仓需要买回，看卖盘；两手空仓只有一手可见卖量，无法确定完整退出成本。跌停无买盘的期货也不能视为可按跌停价卖出。'],
        ['对冲与资金', '匹配的三腿可抵消部分方向风险，但资金占用、追加保证金、盘口不足与拆腿风险仍存在。'],
        ['后续改进方向', '分别记录参考估值、足量退出成本与账户资金风险；增加报价质量及持续时间判断。相关风控优化尚未在本次结果中实施。']])
    body += '<p>本说明保留原始不利记录，不以最近成交价替代异常卖价重新美化收益。数据来源为录制行情与归档回测成交、资金记录；市场背景参考财新2025年4月7日报道、财联社当日快讯、美联社2025年4月4日报道及瑞达期货2025年10月13日日报。来源和复算证据另行内部留档。</p></section>'
    style = 'body{margin:0;background:#eef2f5;color:#1d2b38;font:16px/1.75 "Microsoft YaHei",sans-serif}main{max-width:1120px;margin:24px auto;background:white;padding:38px 44px}h1{font-size:30px;margin:6px 0}h2{font-size:22px;border-left:5px solid #24445b;padding-left:12px;margin-top:34px}.eyebrow,.note,figcaption{color:#526272;font-size:14px}.scroll{overflow:auto}table{border-collapse:collapse;width:100%;font-size:15px}th,td{padding:10px 12px;border-bottom:1px solid #dce3e8;text-align:left}th{background:#e9eff4}figure{margin:24px 0}img{display:block;width:100%;height:auto}figcaption{margin-top:8px}section{margin-bottom:34px}@media(max-width:650px){main{margin:0;padding:20px 14px}table{min-width:650px}h1{font-size:25px}}@media print{body{background:white}main{margin:0;padding:0;max-width:none}h2{break-after:avoid}tr,figure{break-inside:avoid}img{max-height:235mm;object-fit:contain}}'
    return '<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>'+TITLE+'</title><style>'+style+'</style><main>'+body+'</main></html>'


def main():
    OUTPUT.mkdir(parents=True, exist_ok=True)
    events = load_events()
    target = OUTPUT / (TITLE + '.html')
    target.write_text(build_page(events), encoding='utf-8')
    with zipfile.ZipFile(OUTPUT / (TITLE + '.zip'), 'w', zipfile.ZIP_DEFLATED) as archive:
        archive.write(target, target.name)
    sources = [SOURCE / 'evidence.json', SOURCE / 'chart-data.json', SOURCE / 'futures-day.png']
    for event in events:
        sources.extend(event['folder'] / name for name in ['fills.csv', 'cycles.csv', 'capital.csv', 'capital-positions.csv'])
    manifest = {'date':'2026-12-16','report_sha256':sha(target),'sources':{str(p.relative_to(ROOT)):sha(p) for p in sources},
                'floating_at_account_trough':[e['floating'] for e in events], 'net_before_interest':[e['net'] for e in events],
                'packaging':'ZIP仅含内嵌图像HTML；本清单及PNG不在外发包中。'}
    (OUTPUT / 'source-manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')
    print(json.dumps({'report':str(target),'floating':manifest['floating_at_account_trough'],'net_before_interest':manifest['net_before_interest']},ensure_ascii=False))


if __name__ == '__main__':
    main()
