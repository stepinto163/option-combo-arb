"""按期货波动选取2025年固定区间回测；串行执行，不按收益筛选或重新调参。"""
import argparse
import csv
import html
import json
import os
import signal
import subprocess
import sys
import gzip
import shutil
from pathlib import Path

from evaluate_spread_parameters import collect_result, read_json, write_json, digest

REPO = Path(__file__).resolve().parents[1]
PERIODS = (
    ('april', 'IM2506 25.4.1-25.4.15', '2025-04-01', '2025-04-11', '2025-06-20'),
    ('september', 'IM2509 25.8.25-25.9.8', '2025-09-01', '2025-09-05', '2025-09-19'),
)


def audit(root):
    """只扫描期货计算选样指标，不读收益；完整三腿覆盖由正式回测入口核验。"""
    result = []
    for segment in sorted(root.iterdir()):
        if not segment.is_dir():
            continue
        contracts = list(csv.DictReader((segment/'contracts.csv').open(encoding='utf-8-sig')))
        future = next(row['symbol'] for row in contracts if row['type'] == 'future')
        days = []
        for path in sorted(segment.glob(f'*/*/{future}.csv')):
            first = last = low = high = None
            count = 0
            with path.open(encoding='utf-8-sig', newline='') as stream:
                for row in csv.DictReader(stream):
                    price = float(row['price'])
                    if price <= 0:
                        continue
                    first = price if first is None else first
                    last = price
                    low = price if low is None else min(low, price)
                    high = price if high is None else max(high, price)
                    count += 1
            days.append(dict(day=path.parent.name, first=first, last=last, low=low, high=high,
                             range_pct=(high-low)/first*100 if first else None, future_rows=count))
        result.append(dict(segment=segment.name, future=future, contract_count=len(contracts), days=days))
    return result


def run_case(args, name, segment, start, end, expiry):
    """每段独立账户，段内连续持仓跨日；保留区间末未平，不人工强平美化结果。"""
    folder = args.output/name
    command = [sys.executable, 'tools/backtest_week.py', '--data-root', str(args.data_root/segment),
               '--start', start, '--end', end, '--contract-expiry', expiry,
               '--strategy-config', 'configs/strategy-candidate-open7-exit4.cfg',
               '--capital-config', 'configs/capital-borrowed-1.5m.cfg',
               '--backtest-config', 'configs/backtest-0.5ms.cfg', '--exit-mode', 'spread-only',
               '--output', str(folder)]
    if getattr(args, 'binary', None):
        command += ['--binary', str(args.binary)]
    if getattr(args, 'timeout_seconds', None):
        command += ['--timeout-seconds', str(args.timeout_seconds)]
    print(f'START {name} {start}..{end}', flush=True)
    with (args.output/f'{name}-run.log').open('w',encoding='utf8') as log:
        process = subprocess.Popen(command,cwd=REPO,stdout=log,stderr=subprocess.STDOUT,start_new_session=True)
        try:
            code = process.wait(timeout=getattr(args, 'timeout_seconds', 1200)+300)
        except BaseException:
            os.killpg(process.pid,signal.SIGKILL)
            process.wait()
            raise
    if code:
        raise RuntimeError(f'{name}回测/核验失败，见{name}-run.log')
    result = collect_result(folder,name,'historical_volatility')
    capital = read_json(folder/'capital-summary.json')
    result.update(minimum_available_yuan=capital['minimum_available_cents']/100,
                  max_utilization=capital['maximum_utilization'],
                  ending_stale=capital['ending_stale'],
                  margin_call_frames=capital['margin_call_frames'])
    print(f"COMPLETE {name} closed={result['closed']} active={result['active']} net={result['net_equity_yuan']:.2f}",flush=True)
    return result


def valuation_context(folder):
    """定位最大账面回撤及各腿报价，保留不足量/缺侧证据，不当作真实清算成交。"""
    capital = read_json(folder/'capital-summary.json')
    peak_value = capital['initial_cents']
    peak = None
    worst = dict(drawdown_cents=0, peak=None, trough=None)
    with (folder/'capital.csv').open(encoding='utf8', newline='') as stream:
        for row in csv.DictReader(stream):
            equity = float(row['equity_cents'])
            if equity > peak_value:
                peak_value, peak = equity, row
            if peak_value-equity > worst['drawdown_cents']:
                worst = dict(drawdown_cents=peak_value-equity, peak=peak, trough=row)
    metadata = read_json(folder/'run-metadata.json')
    marks = []
    if worst['trough']:
        with (folder/'capital-positions.csv').open(encoding='utf8', newline='') as stream:
            marks = [row for row in csv.DictReader(stream) if row['frame']==worst['trough']['frame']]
    source_quotes = []
    for mark in marks:
        item = next(item for item in metadata['inputs'] if item['day']==mark['book_day'] and item['instrument']==mark['instrument'])
        if digest(Path(item['path'])) != item['sha256']:
            raise ValueError('回撤证据对应的源行情哈希已变化')
        micros = int(mark['book_ns'])//1000 % 86400000000
        hours, remainder = divmod(micros, 3600000000)
        minutes, remainder = divmod(remainder, 60000000)
        seconds, fraction = divmod(remainder, 1000000)
        stamp = f'{hours:02}:{minutes:02}:{seconds:02}.{fraction:06}'
        with Path(item['path']).open(encoding='utf-8-sig', newline='') as stream:
            quote = next(row for row in csv.DictReader(stream) if row['exch_time'][11:]==stamp)
        fields = ('symbol','exch_time','bid_price_1','ask_price_1','bid_volume_1','ask_volume_1')
        source_quotes.append(dict(position=int(mark['quantity']), **{key:quote[key] for key in fields}))
    worst.update(position_marks=marks, source_quotes=source_quotes)
    write_json(folder/'valuation-context.json',worst)
    return worst


def render(output, results):
    """对照同时列已实现和浮动损益；不同样本长度不直接比较年化优劣。"""
    lines=['# 2025年波动行情回测', '',
           '固定150万元全部借入、3%年息、开7/补3/平−4、五档、0.5ms、权重1、种子20261201；无人工缩量。',
           '4月保留4月1日起的建仓过程后经历假期跳空；9月选择下跌后反弹的完整一周。选样依据期货波动，未按回测收益选样或调参。',
           '费用和15%保证金沿用对照配置，是统一成本情景，不宣称还原2025年逐日真实柜台参数。概率成交模型未实盘校准。', '',
           '| 指标 | 4月1—11日 | 9月1—5日 |','| --- | ---: | ---: |']
    fields=[('实际行情行数','rows',',d'),('归零周期','closed','d'),('期末活跃组合','active','d'),
            ('已实现毛损益（元）','gross_yuan',',.2f'),('手续费（元）','fees_yuan',',.2f'),
            ('融资利息（元）','interest_yuan',',.2f'),('扣费扣息已实现净损益（元）','net_realized_yuan',',.2f'),
            ('期末浮动损益（元）','unrealized_yuan',',.2f'),('含浮动损益净结果（元）','net_equity_yuan',',.2f'),
            ('记录快照最大回撤（元）','max_recorded_drawdown_yuan',',.2f'),
            ('最低可用资金（元）','minimum_available_yuan',',.2f'),('最高实际占用','max_utilization','.2%'),
            ('资金风险退出触发','risk_exits','d'),('资金缺口快照数','margin_call_frames','d')]
    for label,key,formatting in fields:
        lines.append('| '+label+' | '+' | '.join(format(row[key],formatting) for row in results)+' |')
    lines.append('| 执行提前停止 | '+' | '.join('是' if row['stopped'] else '否' for row in results)+' |')
    lines.append('| 期末估值陈旧或不可执行 | '+' | '.join('是' if row['ending_stale'] else '否' for row in results)+' |')
    lines += ['', '期末估值并不等于立即可成交的清算现金；保留所有未平仓和异常。两段各自从空账户开始，收益不能直接拼成连续账户收益。', '',
              '[4月报告及开平明细](april/report.html) · [9月报告及开平明细](september/report.html)']
    context = valuation_context(output/'april')
    valuation_context(output/'september')
    lines += ['', '4月最大账面回撤的盘口证据：以下是该估值时点各腿最后收到的真实报价。空侧、宽价差及不足量不能解释为可立即完成整组平仓；回撤包含这些指示估值，不是已经实现的成交损失。', '',
              '| 合约 / 持仓 | 报价时间 | 买一价 / 量 | 卖一价 / 量 |', '| --- | --- | --- | --- |']
    for quote in context['source_quotes']:
        lines.append(f"| {quote['symbol']} / {quote['position']:+d} | {quote['exch_time']} | {quote['bid_price_1'] or '无报价'} / {quote['bid_volume_1']} | {quote['ask_price_1'] or '无报价'} / {quote['ask_volume_1']} |")
    (output/'report.md').write_text('\n'.join(lines)+'\n',encoding='utf8')
    blocks=[]
    table=False
    for line in lines:
        if line.startswith('| ---'):
            continue
        if line.startswith('|'):
            if not table:
                blocks.append('<div class="table"><table>')
                table=True
            blocks.append('<tr>'+''.join('<td>'+html.escape(cell.strip())+'</td>' for cell in line.strip('|').split('|'))+'</tr>')
        else:
            if table:
                blocks.append('</table></div>')
                table=False
            if line.startswith('# '):
                blocks.append('<h1>'+html.escape(line[2:])+'</h1>')
            elif line and not line.startswith('['):
                blocks.append('<p>'+html.escape(line)+'</p>')
    if table:
        blocks.append('</table></div>')
    blocks.append('<p><a href="april/report.html">4月报告及开平明细</a> · <a href="september/report.html">9月报告及开平明细</a></p>')
    (output/'report.html').write_text('<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>2025年波动行情回测</title><style>body{max-width:1100px;margin:32px auto;padding:0 20px;font:17px/1.7 system-ui;color:#14283e}.table{overflow:auto}table{width:100%;border-collapse:collapse}td{padding:10px;border-bottom:1px solid #ccd4dd;text-align:right;white-space:nowrap}td:first-child{text-align:left}tr:first-child{background:#14283e;color:white}a{color:#174d85}</style>'+''.join(blocks)+'</html>',encoding='utf8')
    write_json(output/'comparison.json',results)


def archive_capital_evidence(output, threshold_bytes=5_000_000):
    """超过阈值的资金审计CSV压缩入库，原CSV本机保留；不打包原始行情。"""
    archives = []
    ignored = []
    for path in sorted(output.glob('*/capital*.csv')):
        if path.stat().st_size <= threshold_bytes:
            continue
        compressed = path.with_suffix('.csv.gz')
        with path.open('rb') as source, compressed.open('wb') as target:
            with gzip.GzipFile(filename='',mode='wb',fileobj=target,mtime=0) as zipped:
                shutil.copyfileobj(source,zipped)
        relative = path.relative_to(output).as_posix()
        archives.append(dict(path=relative, bytes=path.stat().st_size, sha256=digest(path),
                             archive=compressed.relative_to(output).as_posix(), archive_sha256=digest(compressed)))
        ignored.append(relative)
    (output/'.gitignore').write_text('\n'.join(ignored)+'\n',encoding='utf8')
    write_json(output/'capital-evidence-archive.json',archives)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data-root',type=Path,required=True)
    parser.add_argument('--output',type=Path,required=True)
    args=parser.parse_args()
    args.data_root=args.data_root.resolve()
    args.output=args.output.resolve()
    if os.name!='posix':
        parser.error('请在Ubuntu执行，以启用进程组看门狗')
    if args.output.exists() and any(args.output.iterdir()):
        parser.error('输出目录必须为空')
    args.output.mkdir(parents=True)
    selection=dict(state='running',periods=PERIODS,universe_audit=audit(args.data_root))
    write_json(args.output/'selection.json',selection)
    try:
        results=[run_case(args,*period) for period in PERIODS]
        render(args.output,results)
        archive_capital_evidence(args.output)
        selection['state']='completed_and_independently_checked'
    except BaseException:
        selection['state']='failed_or_unverified'
        raise
    finally:
        write_json(args.output/'selection.json',selection)


if __name__=='__main__':
    main()
