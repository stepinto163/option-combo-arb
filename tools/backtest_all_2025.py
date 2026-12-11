"""回测目录内全部2025年录制区间；不把间断数据拼接成全年连续账户。"""
import argparse
import html
import os
from pathlib import Path

from backtest_volatile_periods import audit, run_case, valuation_context, archive_capital_evidence
from evaluate_spread_parameters import read_json, write_json


EXPIRIES = {'IM2506': '2025-06-20', 'IM2509': '2025-09-19', 'IM2512': '2025-12-19'}


def make_plan(data_root):
    """从实际目录取得全部日期，新增未知月份直接拒绝，避免猜测到期日。"""
    inventory = audit(data_root)
    periods = []
    seen_days = set()
    for segment in inventory:
        days = [item['day'] for item in segment['days']]
        if not days or any(not day.startswith('2025') for day in days):
            raise ValueError('目录必须包含2025年有效期货日期')
        if seen_days.intersection(days):
            raise ValueError('存在重叠日期，须先确认账户及数据口径')
        seen_days.update(days)
        start, end = min(days), max(days)
        iso = lambda day: f'{day[:4]}-{day[4:6]}-{day[6:]}'
        periods.append((f'{start}-{end}', segment['segment'], iso(start), iso(end), EXPIRIES[segment['future']]))
    return dict(state='running', periods=periods, universe_audit=inventory,
                trading_days=len(seen_days), scope='目录内全部录制日，各区间独立账户；非全年连续回测')


def render(output, results, plan):
    """各段净损益、未平和风控并列展示；不合成缺失月份的年化收益。"""
    coverage = ('日历覆盖2025全年，但换月后没有旧合约行情，未实现跨月份连续账户。'
                if plan.get('full_calendar') else '数据并非2025全年；区间之间缺少行情。')
    rows = ['# 2025年全部已录制行情回测', '',
            f"覆盖{len(results)}段、{plan['trading_days']}个交易日，已读取{sum(row['rows'] for row in results):,}行行情。{coverage}各段独立以150万元空账户启动，段内连续持仓。",
            '固定参数：150万元全部借入，年息3%，开仓7／补齐3／平仓−4，前五档可见且可交易，延迟0.5ms，权重1，种子20261201。取消定时退出，保留资金和异常退出；未重新调参，未人工缩量。',
            '费用及15%保证金是沿用的对照情景，非2025年逐日真实柜台标准；概率成交模型未实盘校准。借款利息仅覆盖各自回放观察期，数据空档不虚构持仓、收益或融资。', '',
            '| 指标 | ' + ' | '.join(row['start']+'—'+row['end'] for row in results) + ' |',
            '| --- | ' + ' | '.join('---:' for _ in results) + ' |']
    fields = [('行情行数','rows',',d'),('已归零周期','closed','d'),('期末活跃组合','active','d'),
              ('已实现毛损益（元）','gross_yuan',',.2f'),('手续费（元）','fees_yuan',',.2f'),
              ('融资利息（元）','interest_yuan',',.2f'),('扣费扣息已实现净损益（元）','net_realized_yuan',',.2f'),
              ('期末浮动损益（元）','unrealized_yuan',',.2f'),('含浮动损益净结果（元）','net_equity_yuan',',.2f'),
              ('快照最大账面回撤（元）','max_recorded_drawdown_yuan',',.2f'),
              ('最低可用资金（元）','minimum_available_yuan',',.2f'),('最高实际占用率','max_utilization','.2%'),
              ('最高压力占用率','max_stress_utilization','.2%'),('风险退出触发','risk_exits','d'),
              ('资金缺口快照数','margin_call_frames','d')]
    for label, key, fmt in fields:
        # 金额显示消除浮点舍入的负零，不改动原始审计数值。
        values = [0.0 if fmt == ',.2f' and abs(row[key]) < 0.005 else row[key] for row in results]
        rows.append('| '+label+' | '+' | '.join(format(value,fmt) for value in values)+' |')
    for label, key in [('期末估值陈旧或不可执行','ending_stale'),('执行提前停止','stopped')]:
        rows.append('| '+label+' | '+' | '.join('是' if row[key] else '否' for row in results)+' |')
    rows += ['', '未平仓按期末参考盘口估值，不能视为可立即成交的清算现金。各段最大账面回撤包含宽价差、缺侧或不足量的指示估值；具体源盘口证据保存在各段valuation-context.json。', '',
             '各段独立报告包含开平仓事件、账户资金、年化和夏普。分段年化不是全年收益；不将各段相加或拼接为连续账户绩效。']
    for result in results:
        if result['max_recorded_drawdown_yuan'] < 100000:
            continue
        context = read_json(output/result['name']/'valuation-context.json')
        quotes = context['source_quotes']
        descriptions = [f"{quote['symbol']}买一{quote['bid_price_1'] or '无报价'}／{quote['bid_volume_1']}手，卖一{quote['ask_price_1'] or '无报价'}／{quote['ask_volume_1']}手，持仓{quote['position']:+d}手" for quote in quotes]
        rows += ['', f"{result['start']}起区间的最大回撤盘口："+'；'.join(descriptions)+'。这些盘口不能代表整组可立即按估值成交，账面回撤不等于已实现亏损。']
    for result in results:
        rows += ['', f"[{result['start']}—{result['end']}：报告与开平仓明细]({result['name']}/report.html)"]
    (output/'report.md').write_text('\n'.join(rows)+'\n',encoding='utf8')
    blocks = []
    in_table = False
    for row in rows:
        if row.startswith('| ---'):
            continue
        if row.startswith('|'):
            if not in_table:
                blocks.append('<div class="table"><table>')
                in_table = True
            blocks.append('<tr>'+''.join('<td>'+html.escape(cell.strip())+'</td>' for cell in row.strip('|').split('|'))+'</tr>')
        else:
            if in_table:
                blocks.append('</table></div>')
                in_table = False
            if row.startswith('# '):
                blocks.append('<h1>'+html.escape(row[2:])+'</h1>')
            elif row.startswith('['):
                label, target = row[1:].split('](')
                blocks.append('<p><a href="'+html.escape(target[:-1],quote=True)+'">'+html.escape(label)+'</a></p>')
            elif row:
                blocks.append('<p>'+html.escape(row)+'</p>')
    style = 'body{max-width:1400px;margin:32px auto;padding:0 20px;font:17px/1.7 system-ui;color:#14283e}.table{overflow:auto}table{width:100%;border-collapse:collapse}td{padding:10px;border-bottom:1px solid #ccd4dd;text-align:right;white-space:nowrap}td:first-child{text-align:left}tr:first-child{background:#14283e;color:white}a{color:#174d85}'
    (output/'report.html').write_text('<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>2025年全部已录制行情回测</title><style>'+style+'</style>'+''.join(blocks)+'</html>',encoding='utf8')
    write_json(output/'comparison.json',results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data-root',type=Path,required=True)
    parser.add_argument('--output',type=Path,required=True)
    args = parser.parse_args()
    args.data_root = args.data_root.resolve()
    args.output = args.output.resolve()
    if os.name != 'posix':
        parser.error('请在Ubuntu执行，以启用进程组看门狗')
    if args.output.exists() and any(args.output.iterdir()):
        parser.error('输出目录必须为空，保留既有结果')
    plan = make_plan(args.data_root)
    args.output.mkdir(parents=True,exist_ok=True)
    (args.output/'.gitattributes').write_text('* -text whitespace=blank-at-eol,blank-at-eof,space-before-tab,cr-at-eol\n',encoding='utf8')
    write_json(args.output/'selection.json',plan)
    print(f"PLAN segments={len(plan['periods'])} days={plan['trading_days']}",flush=True)
    results = []
    try:
        for period in plan['periods']:
            result = run_case(args,*period)
            capital = read_json(args.output/result['name']/'capital-summary.json')
            result['max_stress_utilization'] = capital['maximum_stress_utilization']
            valuation_context(args.output/result['name'])
            results.append(result)
            write_json(args.output/'comparison.json',results)
        render(args.output,results,plan)
        archive_capital_evidence(args.output)
        plan['state'] = 'completed_and_independently_checked'
    except BaseException:
        plan['state'] = 'failed_or_unverified'
        raise
    finally:
        write_json(args.output/'selection.json',plan)


if __name__ == '__main__':
    main()
