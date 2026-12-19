"""独立复核模拟柜台对账检查点；不以终止进程或EOF推断归零。"""
import csv
import json
from decimal import Decimal


def rows(path):
    with path.open(encoding='utf8', newline='') as stream:
        return list(csv.DictReader(stream))


def report_rows(output):
    checks = rows(output / 'reconciliations.csv')
    orders = rows(output / 'orders.csv')
    fills = rows(output / 'fills.csv')
    if not checks or checks[0]['stage'] != 'startup' or checks[-1]['stage'] != 'end_of_data':
        raise ValueError('历史市场缺少启动或期末独立对账')
    previous = {}
    for check in checks:
        session = check['session']
        submitted = [row for row in orders if row['session'] == session and row['action'] == 'submit']
        trades = [row for row in fills if row['session'] == session]
        count, traded = int(check['orders']), int(check['trades'])
        before = previous.get(session, (0, 0))
        if check['status'] != 'passed' or not before[0] <= count <= len(submitted) or not before[1] <= traded <= len(trades):
            raise ValueError('对账状态、委托或成交检查点无效')
        previous[session] = (count, traded)
        position = {}
        for fill in trades[:traded]:
            if (fill['day'], fill['time']) > (check['day'], check['time']):
                raise ValueError('对账使用了检查时刻之后的成交')
            position[fill['instrument']] = position.get(fill['instrument'], 0) + int(fill['quantity']) * (1 if fill['side']=='buy' else -1)
        if sum(abs(value) for value in position.values()) != int(check['position_lots']):
            raise ValueError('对账持仓与独立成交累计不一致')
        if check['stage']=='startup' and any(int(check[key]) for key in ('orders','trades','position_lots','active_orders')):
            raise ValueError('启动对账不是空白已归零会话')
        for field in ('equity_cents','margin_cents','frozen_cents','interest_cents'):
            value = Decimal(check[field])
            if not value.is_finite() or (field != 'equity_cents' and value < 0):
                raise ValueError('对账资金数值无效')
    result = dict(status='passed', checkpoints=len(checks), startup_checks=sum(row['stage']=='startup' for row in checks),
                  ending_position_lots=int(checks[-1]['position_lots']), ending_active_orders=int(checks[-1]['active_orders']),
                  evidence='historical_simulated_market')
    (output/'reconciliation-verification.json').write_text(json.dumps(result, ensure_ascii=False, indent=2)+'\n', encoding='utf8')
    text = ['## 历史市场完整链路核验', '',
            '本次由统一启动器运行历史行情与模拟柜台；未连接易达或CTP，所有订单和成交均为模拟。策略侧与柜台侧独立记账，逐笔核对订单、成交、预占和持仓；资金另经报告中的独立账单复核。', '',
            f'对账检查点 **{len(checks)}次，全部通过**。期末仍有{result["ending_position_lots"]}手腿持仓、{result["ending_active_orders"]}笔在途；通过对账表示两份账一致，不表示必然归零。', '',
            '| 日期 / 时间 | 阶段 | 会话 | 委托 / 成交 | 在途 | 腿持仓总手数 | 账户权益（元） |',
            '| --- | --- | ---: | ---: | ---: | ---: | ---: |']
    for row in checks:
        stage = {'startup':'启动核对','end_of_data':'期末核对'}.get(row['stage'], '平仓核对' if row['position_lots']=='0' else '持仓核对')
        equity = Decimal(row['equity_cents']) / 100
        text.append(f'| {row["day"]} {row["time"]} | {stage} | {row["session"]} | {row["orders"]} / {row["trades"]} | {row["active_orders"]} | {row["position_lots"]} | {equity:,.2f} |')
    return text + ['', '[对账检查点](reconciliations.csv) · [独立核验结果](reconciliation-verification.json) · [实际启动配置](runtime-config.ini)', '']
