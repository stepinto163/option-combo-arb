"""离线报告收益率与夏普：账户本金口径，不改变策略、成交或资金轨迹。"""
import csv
import hashlib
import json
import math
import statistics
from pathlib import Path


def validate_risk_free_rate(value):
    """报告参数为年化小数，与实际借款利率独立，禁止非有限值。"""
    value = float(value)
    if not math.isfinite(value) or not -1 < value <= 1:
        raise ValueError('夏普无风险年利率须大于-1且不超过1，例如0.02表示2%')
    return value


def daily_returns(frames, initial_cents, risk_free_rate):
    """保留每日最后一张资金快照，首日以初始本金为基数；不删除亏损或空仓日。"""
    last_frames = {}
    for frame in frames:
        last_frames[frame['day']] = frame
    previous_equity = initial_cents
    risk_free_daily = math.expm1(math.log1p(risk_free_rate) / 252)
    result = []
    for day, frame in sorted(last_frames.items()):
        equity = float(frame['equity_cents'])
        # 权益非正时百分比序列失去正常金融含义，夏普应显示不可用。
        daily_return = equity / previous_equity - 1 if previous_equity > 0 else None
        result.append(dict(day=day, frame=frame['frame'], calendar_seconds=frame['calendar_seconds'],
                           equity_cents=equity, previous_equity_cents=previous_equity,
                           daily_return=daily_return,
                           excess_return=None if daily_return is None else daily_return - risk_free_daily,
                           stale=frame['stale']))
        previous_equity = equity
    return result


def calculate_metrics(capital, engine, daily, risk_free_rate):
    """年化按365自然日简单折算；夏普按252交易日及样本标准差，不用成交收益代替权益。"""
    initial = float(capital['initial_cents'])
    days = (capital['end_calendar_seconds'] - capital['start_calendar_seconds']) / 86400
    net_realized = engine['realized_gross_cents'] - capital['fee_cents'] - capital['interest_cents']
    account_return = capital['net_pnl_cents'] / initial if initial > 0 else None
    realized_return = net_realized / initial if initial > 0 else None
    excess = [row['excess_return'] for row in daily]
    reason = ''
    if len(excess) < 2:
        reason = '少于2个交易日'
    elif any(value is None for value in excess) or any(row['equity_cents'] <= 0 for row in daily):
        reason = '存在非正账户权益'
    elif statistics.stdev(excess) <= 1e-15:
        reason = '日超额收益波动为零'
    elif engine.get('execution_stopped'):
        reason = '执行提前停止，缺少完整权益序列'
    sharpe = None if reason else statistics.mean(excess) / statistics.stdev(excess) * math.sqrt(252)
    return dict(initial_cents=initial, elapsed_calendar_days=days, trading_days=len(daily),
                net_realized_cents=net_realized, account_return=account_return,
                realized_only_return=realized_return,
                annualized_account_return=account_return * 365 / days if days > 0 and account_return is not None else None,
                annualized_realized_only_return=realized_return * 365 / days if days > 0 and realized_return is not None else None,
                risk_free_annual_rate=risk_free_rate, sharpe=sharpe, sharpe_unavailable_reason=reason,
                stale_day_count=sum(row['stale'] == '1' for row in daily))


def financing_summary_rows(output, metadata, engine):
    """顶部明确列出全期间利息和已实现净额，不把未启用资金模型当作零利息。"""
    if not metadata.get('capital_policy'):
        return ['| 本期借款利息（扣除项） | 未启用资金模型，未计入 |',
                '| 扣费扣息已实现净损益（不含浮盈浮亏） | 不可用 |']
    capital = json.loads((output / 'capital-summary.json').read_text(encoding='utf8'))
    if capital['fee_cents'] != engine['fee_cents']:
        raise ValueError('资金与交易手续费不一致，不能生成顶部净收益')
    interest = capital['interest_cents']
    net_realized = engine['realized_gross_cents'] - engine['fee_cents'] - interest
    return [f"| 本期借款利息（扣除项） | ¥{interest / 100:,.2f} |",
            f"| 扣费扣息已实现净损益（不含浮盈浮亏） | ¥{net_realized / 100:,.2f} |"]


def metric_rows(metrics):
    """双口径并列，不把忽略浮亏后的结果冒充总账户回报；陈旧估值显式提示。"""
    percent = lambda value: '不可用' if value is None else f'{value:.4%}'
    sharpe = f"{metrics['sharpe']:.4f}" if metrics['sharpe'] is not None else '不可用：' + metrics['sharpe_unavailable_reason']
    rows = ['## 收益率、年化与夏普', '', '| 指标（已扣手续费和利息） | 结果 |', '| --- | ---: |',
            f"| 不含浮盈浮亏的净损益 | ¥{metrics['net_realized_cents'] / 100:,.2f} |",
            f"| 不含浮盈浮亏的收益率 / 简单年化 | {percent(metrics['realized_only_return'])} / {percent(metrics['annualized_realized_only_return'])} |",
            f"| 含浮盈浮亏的账户收益率 / 简单年化 | {percent(metrics['account_return'])} / {percent(metrics['annualized_account_return'])} |",
            f'| 夏普比率（每日末次权益快照，样本估算） | {sharpe} |',
            f"| 样本交易日 / 自然经过天数 | {metrics['trading_days']} / {metrics['elapsed_calendar_days']:.6f} |",
            f"| 夏普无风险年利率 / 年化交易日 | {percent(metrics['risk_free_annual_rate'])} / 252 |",
            f"| 每日末次持仓估值陈旧的天数 | {metrics['stale_day_count']} |", '',
            '收益率分母为初始账户本金（包含借款），不是扣除负债后的自有资金；100%借入时不计算自有资金收益率。未平组合的已发生手续费及全账户利息仍扣除，不含浮动损益口径同时排除浮盈与浮亏。', '',
            '简单年化＝样本净收益÷初始账户本金×365÷实际自然经过天数，非复利。日收益＝当日最后快照权益÷上一交易日最后快照权益−1，首日分母为初始本金；包含空仓日、手续费、借款利息及持仓浮盈浮亏，周末借款成本在后续交易日体现。', '',
            '夏普＝日超额收益均值÷日超额收益样本标准差（ddof=1）×√252；日无风险收益＝(1＋无风险年利率)^(1/252)−1。无风险基准与借贷利率独立，借款成本已在权益中扣除。', '',
            '**这是短样本外推，不是全年预期收益或实盘业绩。** 每日使用最后记录的权益快照，不等于官方收盘结算净值；陈旧标志表示持仓估值超过1秒或跨日，相关夏普仅作参考，未删除这些天。', '',
            '[逐日权益与收益](daily-returns.csv) · [收益指标与计算来源](performance-metrics.json) · [报告参数](report-settings.json)', '']
    return rows


def report_rows(output, metadata, risk_free_rate=None):
    """仅消费已经独立核验的资金与成交；单独保存展示参数，不改交易运行元数据。"""
    if not metadata.get('capital_policy'):
        return ['', '未启用资金模型，缺少账户本金及权益轨迹，收益率、年化和夏普不可用。', '']
    settings_path = output / 'report-settings.json'
    settings = json.loads(settings_path.read_text(encoding='utf8')) if settings_path.exists() else {}
    rate = validate_risk_free_rate(settings.get('risk_free_annual_rate', 0) if risk_free_rate is None else risk_free_rate)
    capital = json.loads((output / 'capital-summary.json').read_text(encoding='utf8'))
    engine = json.loads((output / 'engine-summary.json').read_text(encoding='utf8'))
    with (output / 'capital.csv').open(encoding='utf-8-sig', newline='') as stream:
        daily = daily_returns(csv.DictReader(stream), capital['initial_cents'], rate)
    expected_days = sorted({item['day'] for item in metadata['inputs']})
    if [row['day'] for row in daily] != expected_days:
        raise ValueError('每日权益序列未覆盖全部回测日期，不能补零或跳日计算夏普')
    metrics = calculate_metrics(capital, engine, daily, rate)
    sources = ['capital.csv', 'capital-summary.json', 'engine-summary.json']
    metrics['input_sha256'] = {name: hashlib.sha256((output / name).read_bytes()).hexdigest() for name in sources}
    metrics['calculator_sha256'] = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
    with (output / 'daily-returns.csv').open('w', encoding='utf8', newline='') as stream:
        writer = csv.DictWriter(stream, fieldnames=list(daily[0]))
        writer.writeheader()
        writer.writerows(daily)
    (output / 'performance-metrics.json').write_text(json.dumps(metrics, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    settings_path.write_text(json.dumps(dict(risk_free_annual_rate=rate), indent=2) + '\n', encoding='utf8')
    return metric_rows(metrics)
