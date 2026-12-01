"""按用户提供费率对已有成交事后核算；不改写原撮合或资金风控。"""
import csv
import json
from decimal import Decimal, ROUND_HALF_UP
from pathlib import Path
import hashlib


def calculate(fill, config=None):
    config = config or dict(future_open_close_yesterday_rate='.000023', future_close_today_rate='.00023', option_per_lot_cny='15')
    quantity = int(fill['quantity'])
    if fill['instrument'] == '1':
        rate = Decimal(config['future_close_today_rate'] if fill['offset'] == '1' else config['future_open_close_yesterday_rate'])
        amount = Decimal(fill['price_points']) * 200 * quantity * rate
    else:
        amount = Decimal(config['option_per_lot_cny']) * quantity
    return int((amount * 100).quantize(Decimal(1), rounding=ROUND_HALF_UP))


def report_rows(output, cycles):
    config_path = output / 'fee-scenario-config.json'
    if not config_path.exists():
        return []
    config = json.loads(config_path.read_text(encoding='utf8'))
    for field in ('future_open_close_yesterday_rate', 'future_close_today_rate', 'option_per_lot_cny'):
        if not Decimal(config[field]).is_finite() or Decimal(config[field]) < 0:
            raise ValueError('手续费情景参数必须为非负有限数')
    with (output / 'fills.csv').open(encoding='utf8', newline='') as handle:
        fills = list(csv.DictReader(handle))
    details = []
    for fill in fills:
        details.append(dict(session=fill['session'], trade_id=fill['trade_id'], day=fill['day'], time=fill['time'],
                            instrument=fill['instrument'], offset=fill['offset'], quantity=fill['quantity'],
                            price_points=fill['price_points'], scenario_fee_cents=calculate(fill, config)))
    total = sum(row['scenario_fee_cents'] for row in details)
    gross = sum(int(cycle['realized_gross_cents']) for cycle in cycles)
    table = ['', '## 按用户提供费率扣费的情景', '',
             f"期货开仓/平昨：成交价×200×手数×{config['future_open_close_yesterday_rate']}；平今改用{config['future_close_today_rate']}。期权每次成交{config['option_per_lot_cny']}元/手。本情景按每条成交回报四舍五入到分，未核实账户结算舍入及期货公司加收。", '',
             f"[用户提供的费率来源]({config['source_url']})：{config['source_status']}。本节仅对已有成交事后扣费，没有重跑含费用的资金门禁；不改写上方原无手续费模拟结果。", '',
             '| 周期 | 已实现毛收益（元） | 已发生手续费（元） | 毛收益减该周期手续费（元） | 状态 |',
             '| --- | ---: | ---: | ---: | --- |']
    for index, cycle in enumerate(cycles, 1):
        fees = sum(row['scenario_fee_cents'] for row in details if row['session'] == cycle['session'])
        realized = int(cycle['realized_gross_cents'])
        table.append(f"| {index} | {realized / 100:.2f} | {fees / 100:.2f} | {(realized - fees) / 100:.2f} | {'已平仓' if cycle['flat_verified'] == '1' else '仍持有；仅列已发生费用'} |")
    table += [f'| 合计 | {gross / 100:.2f} | {total / 100:.2f} | {(gross - total) / 100:.2f} | 不含期末未平浮盈亏 |', '',
              '未平组合的开仓手续费已计入；其未来平仓手续费尚未发生。未平组合扣费为负不代表其最终亏损。此数不是完整账户周收益。', '',
              '[逐笔手续费核算](fee-scenario.csv)', '']
    with (output / 'fee-scenario.csv').open('w', encoding='utf8', newline='') as handle:
        writer = csv.DictWriter(handle, fieldnames=details[0].keys())
        writer.writeheader()
        writer.writerows(details)
    result = dict(total_fee_cents=total, realized_gross_less_incurred_fees_cents=gross - total,
                  fills_sha256=hashlib.sha256((output / 'fills.csv').read_bytes()).hexdigest(), scenario_only=True, config=config)
    (output / 'fee-scenario.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    return table
