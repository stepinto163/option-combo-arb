"""区分已平交易、已计融资和未平估值；到期项仅作附条件的成本后上限。"""
import argparse
import csv
import datetime as dt
import html
from decimal import Decimal
from pathlib import Path

from evaluate_spread_parameters import read_json, write_json, digest


def records(path):
    with path.open(encoding='utf-8-sig',newline='') as stream:
        return list(csv.DictReader(stream))


def terminal_gross(positions, universe):
    """用真实剩余成本计算同到期、同K的1:2:2组合名义终值，单位分。"""
    held = {int(row['instrument']):row for row in positions if int(row['quantity'])}
    if len(held) != 3 or 1 not in held:
        raise ValueError('剩余仓位不是完整三腿')
    call = next((instrument for instrument in held if instrument != 1 and instrument % 2 == 0),None)
    if call is None or call+1 not in held:
        raise ValueError('Call和Put不是同一行权价')
    quantities = {instrument:int(row['quantity']) for instrument,row in held.items()}
    future_quantity = quantities[1]
    if quantities[call] != -2*future_quantity or quantities[call+1] != 2*future_quantity:
        raise ValueError('剩余手数未按合约乘数完全对冲')
    strike = universe['first_strike']+(call-2)//2*100
    costs = sum((Decimal(row['cost_cents'])*(1 if quantities[instrument]>0 else -1)
                 for instrument,row in held.items()),Decimal(0))
    return float(Decimal(future_quantity*strike*20000)-costs)


def analyze(folder):
    metadata = read_json(folder/'run-metadata.json')
    if metadata['state'] != 'completed_and_independently_checked':
        raise ValueError('未通过独立核验，不能分析收益')
    engine = read_json(folder/'engine-summary.json')
    capital = read_json(folder/'capital-summary.json')
    cycles = records(folder/'cycles.csv')
    closed = [row for row in cycles if row['flat_verified']=='1']
    closed_gross = sum(int(row['realized_gross_cents']) for row in closed)
    closed_fees = sum(int(row['fee_cents']) for row in closed)
    realized_net = engine['realized_gross_cents']-capital['fee_cents']-capital['interest_cents']
    result = dict(name=folder.name,closed_trade_net_cents=closed_gross-closed_fees,
                  closed_gross_cents=closed_gross,closed_fees_cents=closed_fees,
                  unfinished_realized_gross_cents=engine['realized_gross_cents']-closed_gross,
                  unfinished_fee_cents=capital['fee_cents']-closed_fees,
                  incurred_interest_cents=capital['interest_cents'],realized_net_cents=realized_net,
                  unrealized_cents=capital['net_pnl_cents']-realized_net,
                  account_net_cents=capital['net_pnl_cents'],expiry_projection=None,
                  evidence_sha256={name:digest(folder/name) for name in
                      ('run-metadata.json','engine-summary.json','capital-summary.json','cycles.csv','positions.csv')})
    open_cycles = [row for row in cycles if row['flat_verified']!='1']
    if not engine['active']:
        result['projection_reason'] = '已归零，无需到期假设'
        return result
    # 缺腿、退出进行中或回报未决不得套用完整组合到期恒等式。
    if (engine['execution_stopped'] or engine['gate']!='trading' or len(open_cycles)!=1
            or open_cycles[0]['reached_holding']!='1' or open_cycles[0]['exit_reason']):
        result['projection_reason'] = '存在执行停止、缺腿或已开始退出，不能当作完整持有组合'
        return result
    try:
        gross = terminal_gross(records(folder/'positions.csv'),metadata['market_universe'])
    except ValueError as error:
        result['projection_reason'] = str(error)
        return result
    expiry = str(metadata['market_universe']['expiry'])
    settlement = dt.datetime.strptime(expiry,'%Y%m%d').replace(hour=15,tzinfo=dt.timezone.utc).timestamp()
    seconds = max(0,settlement-capital['end_calendar_seconds'])
    policy = metadata['capital_policy']
    additional_interest = policy['borrowed_cents']*(policy['annual_rate']+policy['funding_spread_bps']/10000)*seconds/(policy['day_basis']*86400)
    # 不假设未知的交割/行权费为实际零；未扣这些费用的值明确叫上限。
    result['expiry_projection'] = dict(expiry=expiry,remaining_gross_cents=gross,
        additional_interest_cents=additional_interest,remaining_calendar_days=seconds/86400,
        account_net_upper_bound_cents=realized_net+gross-additional_interest)
    result['projection_reason'] = '假设从末日停止交易，原组合可完整持有到期；未计新增结算费和追加资金成本'
    return result


def build_report(output):
    plan = read_json(output/'selection.json')
    results = [analyze(output/period[0]) for period in plan['periods']]
    write_json(output/'loss-attribution.json',results)
    fields = [('已平周期毛损益','closed_gross_cents'),('已平周期手续费','closed_fees_cents'),
              ('已平周期交易净损益（未分摊融资）','closed_trade_net_cents'),
              ('未平周期已实现毛损益','unfinished_realized_gross_cents'),('未平周期已支付手续费','unfinished_fee_cents'),
              ('账户已计融资成本','incurred_interest_cents'),('不含浮动的账户净损益','realized_net_cents'),
              ('期末未平浮动损益','unrealized_cents'),('含浮动的账户净损益','account_net_cents')]
    money = lambda value: f'{0 if abs(value)<.5 else value/100:,.2f}'
    table = '<tr><th>金额：元</th>'+''.join('<th>'+html.escape(row['name'])+'</th>' for row in results)+'</tr>'
    for label,key in fields:
        table += '<tr><td>'+label+'</td>'+''.join('<td>'+money(row[key])+'</td>' for row in results)+'</tr>'
    for label,key in [('剩余仓位条件性到期毛收益','remaining_gross_cents'),('继续持有的额外融资','additional_interest_cents'),
                      ('到期账户净损益上限（未扣新增结算费）','account_net_upper_bound_cents')]:
        table += '<tr><td>'+label+'</td>'+''.join('<td>'+(money(row['expiry_projection'][key]) if row['expiry_projection'] else '不适用')+'</td>' for row in results)+'</tr>'
    notes = []
    for row in results:
        description = row['projection_reason']
        if row['expiry_projection']:
            projection = row['expiry_projection']
            expiry = projection['expiry']
            description += f"；到期日{expiry[:4]}-{expiry[4:6]}-{expiry[6:]}，剩余约{projection['remaining_calendar_days']:.1f}个自然日"
        notes.append('<p><b>'+html.escape(row['name'])+'</b>：'+html.escape(description)+'</p>')
    notes = ''.join(notes)
    page = '<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>损益来源与到期条件测算</title><style>body{max-width:1400px;margin:32px auto;padding:0 20px;font:17px/1.7 system-ui;color:#14283e}.table{overflow:auto}table{border-collapse:collapse;width:100%}td,th{padding:10px;border-bottom:1px solid #ccd4dd;text-align:right;white-space:nowrap}td:first-child{text-align:left}th{background:#14283e;color:white}a{color:#174d85}</style><h1>损益来源与到期条件测算</h1><p>已平交易以模拟实际成交及手续费核对；融资按整段150万元借款计入账户，不重复分摊到每笔。它们都是回测结果，并非实盘账户流水。</p><div class="table"><table>'+table+'</table></div><p>到期栏不是新增回测成交：假设合约按规则结算、完整配比保持、期间不会被迫退出，融资按现有本金和利率延续；没有模拟后续保证金路径或结算费用。上限仍为负，说明即便不计新增费用，该情景也覆盖不了成本；上限为正不证明实际能够盈利。五段账户独立，投影不能拼成全年业绩。</p>'+notes+'<p><a href="report.html">返回完整回测</a></p></html>'
    (output/'loss-attribution.html').write_text(page,encoding='utf8')
    summary = output/'report.html'
    text = summary.read_text(encoding='utf8')
    if 'href="loss-attribution.html"' not in text:
        text = text.replace('</h1>','</h1><p><a href="loss-attribution.html">损益来源：已平仓、融资成本、浮动损益及条件性到期测算</a></p>',1)
        summary.write_text(text,encoding='utf8')
    return results


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output',type=Path)
    build_report(parser.parse_args().output)
