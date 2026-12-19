"""运行指定周或连续日期区间的真实CSV离线回测，独立核对成交与收益并生成中文报告。"""
import argparse
import configparser
import csv
import datetime as dt
from decimal import Decimal
import hashlib
import html
import json
import re
from pathlib import Path
import subprocess
from verify_probability import verify_probability
from report_events import event_sections
from fee_scenario import report_rows as fee_report_rows
from capital_report import report_rows as capital_report_rows, load_policy
from strategy_config import load_strategy, save_strategy
from performance_report import report_rows as performance_report_rows, financing_summary_rows
from backtest_config import load_backtest, save_backtest, latency_nanoseconds
from account_report import report_rows as account_report_rows
from depth_stress import load_depth_stress, stressed_row
from market_universe import load_universe, symbols_for, save_universe, instrument_for_symbol


def digest(path):
    result = hashlib.sha256()
    with path.open('rb') as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b''):
            result.update(chunk)
    return result.hexdigest()


def records(path):
    with path.open(encoding='utf-8-sig', newline='') as handle:
        return list(csv.DictReader(handle))


def money(cents):
    return f'{int(cents) / 100:,.2f}'


def verify_results(output, inputs, latency, metadata=None):
    latency_ns = latency_nanoseconds(latency)
    fills = records(output / 'fills.csv')
    orders = records(output / 'orders.csv')
    submitted = {(row['session'], row['reference']): row for row in orders if row['action'] == 'submit'}
    canceled = {(row['session'], row['reference']): int(row['mono_ns']) + latency_ns
                for row in orders if row['action'] == 'cancel'}
    identities = set()
    executed = {}
    quote_usage = {}
    position = {}
    gross = 0
    for fill in fills:
        identity = (fill['session'], fill['trade_id'])
        if identity in identities:
            raise ValueError('回测成交身份重复')
        identities.add(identity)
        key = (fill['session'], fill['reference'])
        order = submitted[key]
        timestamp = int(fill['mono_ns'])
        if timestamp < int(order['mono_ns']) + latency_ns or timestamp >= canceled.get(key, 2**64):
            raise ValueError('成交早于报单延迟或晚于撤单生效')
        quantity = int(fill['quantity'])
        executed[key] = executed.get(key, 0) + quantity
        if executed[key] > int(order['quantity']) or fill['instrument'] != order['instrument'] or fill['side'] != order['side'] or fill['offset'] != order['offset']:
            raise ValueError('回测超额成交或委托身份不一致')
        price = Decimal(fill['price_points'])
        limit = Decimal(order['limit_points'])
        if (fill['side'] == 'buy' and price > limit) or (fill['side'] == 'sell' and price < limit):
            raise ValueError('成交越过限价')
        usage_key = (fill['day'], fill['instrument'], fill['time'], fill['side'], price)
        old_quantity, old_price = quote_usage.get(usage_key, (0, price))
        quote_usage[usage_key] = (old_quantity + quantity, price)
        held, basis = position.get(fill['instrument'], (0, 0))
        sign = 1 if fill['side'] == 'buy' else -1
        multiplier = 200 if fill['instrument'] == '1' else 100
        amount = int(price * 100 * multiplier * quantity)
        realized = 0
        if fill['offset'] == '0':
            if held and held * sign < 0:
                raise ValueError('独立核对发现开仓方向冲突')
            basis += amount
        else:
            if abs(held) < quantity or held * sign >= 0:
                raise ValueError('独立核对发现无仓平仓')
            allocation, remainder = divmod(basis * quantity, abs(held))
            if remainder:
                raise ValueError('成本分摊不能精确到分')
            realized = amount - allocation if held > 0 else allocation - amount
            basis -= allocation
        position[fill['instrument']] = (held + sign * quantity, basis)
        if realized != int(fill['realized_cents']):
            raise ValueError('逐笔已实现收益核对失败')
        gross += realized
    # 回查真实CSV，而不是用模拟器自己写出的价格/数量作为成交证据。
    probability_check = {}
    if metadata and metadata.get('model') == 'probability-bridge':
        probability_check = verify_probability(output, metadata, fills, submitted, canceled)
    checked = set()
    for item in ([] if probability_check else inputs):
        wanted = {key for key in quote_usage if key[:2] == (item['day'], item['instrument'])}
        if not wanted:
            continue
        with Path(item['path']).open(encoding='utf-8-sig', newline='') as handle:
            for row in csv.DictReader(handle):
                row = stressed_row(row, (metadata or {}).get('depth_retained_percent', 100))
                for side in ('buy', 'sell'):
                    source_side = 'ask' if side == 'buy' else 'bid'
                    for level in range(1, (metadata or {}).get('quote_depth', 1) + 1):
                        price = Decimal(row[f'{source_side}_price_{level}'] or '0')
                        key = (item['day'], item['instrument'], row['exch_time'][11:23], side, price)
                        if key not in wanted:
                            continue
                        quantity, _ = quote_usage[key]
                        if quantity > int(row[f'{source_side}_volume_{level}']):
                            raise ValueError('成交数量超过配置深度内源CSV档位容量')
                        checked.add(key)
        if not wanted <= checked:
            raise ValueError('真实CSV中找不到成交对应时刻')
    expected_positions = {key: value for key, value in position.items() if value[0]}
    actual_positions = {row['instrument']: (int(row['quantity']), int(row['cost_cents'])) for row in records(output / 'positions.csv')}
    if expected_positions != actual_positions:
        raise ValueError('期末持仓/成本与独立逐笔重建不一致')
    return dict(fill_events=len(fills), checked_source_quotes=probability_check.get('checked_source_quotes', len(checked)), realized_gross_cents=gross,
                fee_cents=sum(int(row['fee_cents']) for row in fills), source_quote_check='passed',
                order_limit_quantity_latency_check='passed', independent_pnl_and_positions_check='passed', **{key: value for key, value in probability_check.items() if key != 'checked_source_quotes'})


def report(output, metadata, risk_free_rate=None):
    summary = json.loads((output / 'engine-summary.json').read_text(encoding='utf8'))
    retained_percent = metadata.get('depth_retained_percent', 100)
    if summary.get('depth_retained_percent', 100) != retained_percent:
        raise ValueError('引擎容量压力比例与归档配置不一致')
    daily = records(output / 'daily.csv')
    cycles = records(output / 'cycles.csv')
    positions = records(output / 'positions.csv')
    checked = verify_results(output, metadata['inputs'], metadata['latency_ms'], metadata)
    for key in ('fill_events', 'realized_gross_cents', 'fee_cents'):
        if checked[key] != summary[key]:
            raise ValueError(f'汇总结果与独立核对不符: {key}')
    if sum(int(row['rows']) for row in daily) != summary['rows'] or sum(int(row['realized_gross_cents']) for row in cycles) != summary['realized_gross_cents']:
        raise ValueError('每日/周期与引擎汇总不一致')
    manifest = metadata['manifest']
    if any(int(row['rows']) != manifest['rows_per_day'][row['day']] for row in daily):
        raise ValueError('实际扫描行数与下载清单不一致')
    closed = [row for row in cycles if row['flat_verified'] == '1']
    held = [row for row in closed if row['reached_holding'] == '1']
    winning = sum(int(row['realized_gross_cents']) > 0 for row in closed)
    losing = sum(int(row['realized_gross_cents']) < 0 for row in closed)
    flat_pnl = sum(int(row['realized_gross_cents']) for row in closed)
    fees_known = metadata['future_fee_cents'] is not None or bool(metadata.get('capital_policy'))
    probabilistic = metadata.get('model') == 'probability-bridge'
    if 'quote_depth' in metadata and summary.get('quote_depth') != metadata['quote_depth']:
        raise ValueError('引擎实际深度与报告配置不一致')
    for key, value in metadata.get('backtest_policy', {}).items():
        if metadata.get(key) != value or summary.get(key) != value:
            raise ValueError(f'引擎实际撮合参数与归档配置不一致：{key}')
    strategy = metadata.get('strategy_policy', dict(open_threshold_points=5, repair_threshold_points=3,
        exit_threshold_points=-.5, exit_1030_points=-1, exit_1330_points=-1.5, exit_1430_points=-2))
    dynamic_terms = metadata.get('dynamic_entry_exit', False)
    period = '区间' if metadata.get('range_mode') else '周'
    status = '执行提前停止，后续仅扫描行情' if summary['execution_stopped'] else f'完整{period}已回放，期末仍有持仓或在途' if summary['active'] else f'完整{period}已回放，期末已核对归零'
    universe = metadata.get('market_universe', dict(future_symbol='IM2606', option_month='MO2606'))
    title = f"{universe['future_symbol']}/{universe['option_month']} {period}回测：{metadata['start']}—{metadata['end']}"
    if retained_percent != 100:
        title = f'容量压力情景（保留{retained_percent}%深度）—' + title
    # 先独立核验资金，再从同一份权益轨迹生成收益率，避免展示未经核对的净值。
    capital_rows = capital_report_rows(output, metadata)
    rows = [f'# {title}', '', f'**状态：{status}。**', '',
            ('真实历史价格与时间序列上，逐档数量向下取整缩减并移除零档；已知与后续盘口一致转换，不另加概率惩罚。属于假设压力行情，非真实历史盘口；空侧仅保留指示估值，不能视为可平仓价格。' if retained_percent != 100 else
             '真实录制盘口驱动现有 QuoteCalculator → PortfolioEngine/ComboEngine → OrderLedger；订单由独立的离线模拟柜台撮合。不是实盘成交，也不是单纯统计公式出现次数。'), '',
            '| 指标 | 结果 |', '| --- | ---: |',
            f"| 实际输入 | {len(metadata['inputs'])} 文件 / {summary['rows']:,} 行 / {len(daily)} 日 |",
            f"| 撮合模型 | {'前后盘口逐档概率模型（未校准）' if probabilistic else '旧下一快照模型（不适用于低延迟结论）'} |",
            f"| 退出模式 | {'取消定时退出；保留价差、资金风险及异常退出' if metadata.get('exit_mode') == 'spread-only' else '保留第二个交易日14:50定时退出'} |",
            f"| 可见 / 可交易深度 | 前{metadata.get('quote_depth', 1)}档；同档位范围估值、生成限价及撮合 |",
            f"| 开仓 / 补腿阈值（点） | {'按历史对边及费息逐分钟更新' if dynamic_terms else strategy['open_threshold_points']} / {strategy['repair_threshold_points']} |",
            ('| 平仓阈值 | 开仓时锁定该笔历史目标，后续不按分时表重置 |' if dynamic_terms else
             f"| 平仓阈值（默认 / 次日10:30 / 13:30 / 14:30） | {strategy['exit_threshold_points']} / {strategy['exit_1030_points']} / {strategy['exit_1330_points']} / {strategy['exit_1430_points']} |"),
            f"| 到达延迟 / 损失权重 / 随机种子 | {metadata['latency_ms']}ms / {metadata.get('loss_weight', '不适用')} / {metadata.get('seed', '不适用')} |",
            f"| 开仓尝试周期 | {len(cycles)} |",
            f"| 已核对归零周期 | {len(closed)}（其中完整三腿持有后退出 {len(held)}，其余为开仓撤回/缺腿处置） |",
            f'| 已归零周期盈利 / 亏损 / 持平 | {winning} / {losing} / {len(closed) - winning - losing} |',
            f'| 已归零周期毛收益 | ¥{money(flat_pnl)} |',
            f"| 全部已实现毛收益 | ¥{money(summary['realized_gross_cents'])} |",
            f"| 报单 / 撤单 / 成交回报 | {summary['orders']} / {summary['cancels']} / {summary['fill_events']} |",
            f"| 期末活动组合 / 核心门禁 | {summary['active']} / {summary['gate']} |",
            f"| 原模拟手续费 | {'¥' + money(summary['fee_cents']) if fees_known else '未计入；下方另列用户费率情景' if (output / 'fee-scenario-config.json').exists() else '未提供，不计算净收益'} |",
            f"| 扣手续费后的已实现收益（未扣利息） | {'¥' + money(summary['realized_gross_cents'] - summary['fee_cents']) if fees_known else '见下方事后扣费情景，未重跑资金门禁' if (output / 'fee-scenario-config.json').exists() else '未知'} |"]
    rows += financing_summary_rows(output, metadata, summary)
    rows += ['', '已实现口径不含未平浮盈亏；借款利息按资金模型覆盖的完整回放期间计提，包含空仓及非交易时段。含浮盈浮亏的账户收益率、年化与夏普见下表。', '']
    if dynamic_terms:
        rows += ['本次使用滚动历史开平仓目标；开仓门槛替代固定值，每笔退出目标在开仓时锁定，未通过历史样本要求时不新开。原始生效规则见[规则表](entry-filter.csv)，统计参数及方法见上级实验报告。', '']
    elif metadata.get('entry_filter_sha256'):
        rows += ['本次启用盘前历史入场筛选，固定开仓阈值仅为底线；实际每日/行权价/方向门槛见[筛选表](entry-filter.csv)。未通过时不新开，已有持仓退出规则不变。', '']
    if metadata.get('backtest_policy'):
        rows += ['[本次生效的延迟与惩罚权重配置](backtest-config.cfg)（包含命令行覆盖值）', '']
    if metadata.get('market_universe'):
        rows += ['', '缺失报价估值：单侧价格为空时用当前另一侧作指示价；双侧都为空时沿用最后已观察参考价，并标记不可执行/陈旧。仅用于资金估算，不会补造策略行情或成交；跌停无买盘不代表资产价值为零，也不代表能够退出。', '']
    if metadata.get('runtime_mode') == 'historical':
        from historical_reconciliation import report_rows as reconciliation_report_rows
        rows += reconciliation_report_rows(output)
    rows += account_report_rows(output, metadata)
    rows += performance_report_rows(output, metadata, risk_free_rate)
    held_pnl = sum(int(row['realized_gross_cents']) for row in held)
    rows += [f'完整建仓后退出的 {len(held)} 个周期合计毛收益 ¥{money(held_pnl)}；未建齐即撤回/减仓并归零的 {len(closed) - len(held)} 个周期合计 ¥{money(flat_pnl - held_pnl)}。这一区分有助于识别价差收敛与缺腿处置各自的影响。', '']
    if summary['execution_stopped']:
        rows += [f"执行在 {summary['stop_day']} {summary['stop_time']} 停止：`{summary['stop_reason']}`。后续记录虽被读取，但没有继续策略交易；完整周执行未完成。参见 [诊断日志](alerts.csv)。", '']
    rows += ['## 每日结果', '', '| 日期 | 代理ATM | 行情行数 | 新周期 | 归零周期 | 已实现毛收益（元） | 活动组合 |',
             '| --- | ---: | ---: | ---: | ---: | ---: | ---: |']
    for row in daily:
        rows.append(f"| {row['day']} | {row['proxy_atm']} | {int(row['rows']):,} | {row['cycles_started']} | {row['cycles_flat']} | {money(row['realized_gross_cents'])} | {row['active']} |")
    rows += ['', '## 交易周期', '', '| 周期 | 份数（F:C:P手数） | 开始 | 行权价 / 方向 | 入场观察线 | 结束 | 退出原因 | 毛收益（元） | 状态 |',
             '| --- | --- | --- | --- | ---: | --- | --- | ---: | --- |']
    reasons = {'spread': '反向价差达标', 'schedule': '第二天14:50强退', 'opening_timeout': '开仓/缺腿等待超时',
               'repair_spread': '补齐价差不足', 'repair_limit': '补齐次数耗尽', 'repair_quotes': '补齐行情不可用',
               'repair_execution': '补齐数量/价格不可执行', 'risk_permission': '开仓许可撤回', 'account_risk': '账户资金风险退出'}
    for cycle_number, row in enumerate(cycles, 1):
        direction = '卖合成+买期货' if row['direction'] == 'sell_synthetic' else '买合成+卖期货'
        finish = row['close_day'] + ' ' + row['close_time'] if row['flat_verified'] == '1' else '未归零'
        units = int(row.get('units', 1))
        rows.append(f"| {cycle_number} | {units}（{units}:{2*units}:{2*units}） | {row['open_day']} {row['open_time']} | {row['strike']} / {direction} | {row['entry_line']} | {finish} | {reasons.get(row['exit_reason'], row['exit_reason'] or '尚未触发')} | {money(row['realized_gross_cents'])} | {'已核对归零' if row['flat_verified'] == '1' else '仍有敞口/在途'} |")
    if positions:
        symbols = {item['instrument']: item['symbol'] for item in metadata['inputs']}
        rows += ['', '## 未平持仓', '', '| 合约 | 有符号手数 | 剩余开仓成本（元） |', '| --- | ---: | ---: |']
        for row in positions:
            rows.append(f"| {symbols[row['instrument']]} | {row['quantity']} | {money(row['cost_cents'])} |")
        rows += ['', '正数为多头，负数为空头；期货成本列为入场价格×乘数×手数的名义价值，并非支付了该金额。期权成本列为入场权利金金额；均不是保证金或浮亏。期末不虚构平仓，需延长行情范围后继续评估。']
    rows += capital_rows
    rows += fee_report_rows(output, cycles)
    comparison_path = output / 'price-comparison-metadata.json'
    if comparison_path.exists():
        comparison = json.loads(comparison_path.read_text(encoding='utf8'))
        if any(digest(output / name) != expected for name, expected in comparison['source_sha256'].items()):
            raise ValueError('价格对照图来源已变化，请重新生成')
        if digest(output / comparison['interactive']) != comparison['interactive_sha256']:
            raise ValueError('价格对照图哈希不一致')
        rows += ['', '## 实际期货与合成期货价格对照', '',
                 f"[打开价格对照图：实际期货／合成期货买卖价＋Line1／Line2]({comparison['interactive']})", '',
                 '上下图共用时间轴。合成买价=K+Call bid−Put ask；合成卖价=K+Call ask−Put bid；Line1=合成买价−期货卖一，Line2=期货买一−合成卖价。两个方向固定显示，新开仓均比较＋5点。原始三腿观察点不抽样，失败条件以符号和悬停说明；按周期切换K，报价不是最新成交价。', '']
    chart_path = output / 'chart-metadata.json'
    if chart_path.exists():
        chart_metadata = json.loads(chart_path.read_text(encoding='utf8'))
        for name, expected in chart_metadata['source_sha256'].items():
            if digest(output / name) != expected:
                raise ValueError('图表来源日志已变化，请重新生成图表')
        rows += ['', '## 价差曲线与报单／成交标记', '',
                 '深蓝实线=开仓价差，橙色点划线=平仓价差，黑虚线=阈值。上下分图、线型、符号和文字同时区分事件，不依赖颜色识别。卖合成组合：开仓线=K+Call bid−Put ask−Future ask，平仓线=Future bid−K−Call ask+Put bid。', '',
                 '▲报单、○模拟成交、×撤单请求直接标在事件时已观察价差上，不是成交价格。图片默认开仓/平仓各前后15秒；精确时间和合约写在图右侧。重叠标记可用交互图放大及下方事件表辨认；观察价差不可用时保留事件记录而不虚构纵坐标。', '',
                 '曲线从原始买卖一报价重建，保留不满足条件但仍可计算的参考价差。●检查通过且达阈值、○检查通过但未达阈值、□数量不足、◇时间不齐/过旧、×时间与数量均不符、＋其他条件不符；悬停列出全部原因。检查包含100ms三腿配对、1秒新鲜度、完整1:2:2买卖一数量及单腿价差，不代表完整入场许可或剩余腿退出许可。缺少必要报价、长间隔和休市仍断线，不恢复500ms内部路径。', '']
        if chart_metadata.get('interactive'):
            if digest(output / chart_metadata['interactive']) != chart_metadata['interactive_sha256']:
                raise ValueError('交互图哈希不一致')
            rows += [f"[打开逐点交互图：长时间轴／底部滑块／缩放／条件说明]({chart_metadata['interactive']})", '',
                     '交互主图不抽样，每个可计算的原始观测都有符号。默认开/平仓附近10分钟，录制边界自动靠齐；提供30秒、2分钟、10分钟、30分钟及整个周期。底部滑块拖动平移或伸缩，可框选/滚轮缩放、按前/后一窗口移动。休市保留真实时间空白；密集点需放大辨认。静态图片仍为事件前后15秒预览。', '']
        for chart in chart_metadata['charts']:
            for extension in ('png', 'svg'):
                if digest(output / chart[extension]) != chart[extension + '_sha256']:
                    raise ValueError('图表图片哈希不一致')
            rows += [f"![周期 {chart['cycle']} 价差及交易事件]({chart['png']})", '',
                     f"[周期 {chart['cycle']} 高清矢量图]({chart['svg']})", '']
    rows += event_sections(cycles, records(output / 'decisions.csv'), records(output / 'orders.csv'),
                           records(output / 'fills.csv'), {item['instrument']: item['symbol'] for item in metadata['inputs']})
    if dynamic_terms:
        rows += ['动态模式补充：下列分时退出配置为兼容默认值，本次由每笔锁定目标替代，不会每天重新收紧。', '']
    rows += ['', '## 固定规则与模拟假设', '',
             ('- 退出模式spread-only：取消第二个交易日起14:50定时退出、14:55截止失败及最多持有两日限制；保留价差平仓、资金风险退出和异常处置。配比1:2:2；开仓、补腿及分时平仓阈值见上方配置。每日14:50后不再新开。不是只允许盈利平仓，也不是自动持有到期结算。'
              if metadata.get('exit_mode') == 'spread-only' else '- 配比1:2:2；阈值见上方配置，第二日分时调整并在14:50强退，14:55仍未完成则保留异常。每日14:50后不再新开。'),
             '- 同一指数最多一个组合；每日第一张期货快照最新价代理ATM，取ATM±200的五个行权价。它不是已确认的当天第一笔成交价。',
             '- 等时间标签作为一个批次；全部候选更新后选优。只使用已观察到的报价，不从未来补齐三腿。100ms配对、1秒回放新鲜度、100点最大单腿价差和配置深度内的执行价量继续检查。',
             (f"- 报单/撤单延迟为{metadata['latency_ms']}ms；新单在到达时刻处理，无需等到下一张500ms快照。前盘口决定可成交限价和最多可用手数；后盘口仅供模拟柜台计算挂单留存概率，不传给策略。未成交剩余单只在下一张已到时的新盘口重新尝试，不能对同一盘口重复抽样。" if probabilistic else f"- 旧下一快照模型：延迟{metadata['latency_ms']}ms后仍需等新记录；不用于当前低延迟策略结论。"),
             '- 行情之间独立处理报单到达、撤单到期和计时器；在行情时刻先确认到期撤单，再撮合旧订单，再将新盘口批次交给策略。撤单生效前订单仍可成交。没有逐笔队列、真实撤单回报或市场冲击；这是一种明确的模拟假设，不能称为真实成交证明或保证收益的保守下界。',
             '- 开仓超时5秒、缺腿观察超时2秒、撤单/核对超时1秒、退出超时60秒、最多补齐2轮/平仓重报16轮；100ms虚拟计时器不意味着100ms供应商行情。',
             '- 收盘集合竞价不撮合；不因文件结束而强行平仓。正常持仓按原规则跨交易日，模拟柜台持仓和在途核对后才切日。',
             '- 账户初始权益100万元、每组合固定预占10万元、上限80%；权益仅叠加已实现收益并扣已配置费用，未接入每日盯市、真实保证金和期权现金资金模型，因此本报告不是资金风控验收。',
             '- 原始数据缺每日涨跌停价；离线合约使用宽的技术价格边界及0.2点网格，不声称验证历史涨跌停限制。时间戳精度按观测100ms网格作离线假设，接收时间/序号为模拟身份，生产Level-2证据保持未认证。',
             '- 仅在模拟柜台及核心均核对归零、无在途和无未处理回报时归档会话，再以新会话ID继续；历史成交保留在输出中，绝不重置未平仓/异常会话。这样避免离线固定容量账本截断整周回放。',
             '- 合约到期日采用2026-06-22；依据[期货公司交割通知](https://www.ddqh.com/services/noticeinfo/10199.html)，不是把6月第三个周五直接写成6月19日。周内不涉及到期结算。',
             '- 未配置费用时只报告毛收益；配置的期货/期权每手费用是所有开平方向统一的情景值，不能当作实际平今/平昨费率。', '',
             '## 验证与产物', '',
             f"独立Python复核：{checked['fill_events']}条模拟成交，回查{checked['checked_source_quotes']}个源CSV盘口；{'重算前后盘口概率、随机数、共享数量预算和逐笔成交，' if probabilistic else ''}限价/延迟/撤单时序检查通过，重新计算的收益及最终持仓一致。这证明模型按规则实现，不证明抽样成交真实发生。输入每日行数与下载清单一致。", '',
             '- [完整成交](fills.csv) · [委托/撤单](orders.csv) · [决策与公式](decisions.csv) · [周期](cycles.csv) · [每日汇总](daily.csv) · [诊断](alerts.csv)',
             '- [输入哈希、二进制及规则来源](run-metadata.json) · [结构化报告](summary.json)', '',
             'decisions.csv中kind：0开仓检查、1平仓检查、2补齐观察、3撤后补齐重算、4退出原因、5阈值调整、6资金入场检查、7账户减仓。cost_units是目标数量的价量积，单位0.1点；开平仓价格与阈值均为指数点。offset：0开仓、1平今、2平昨。', '',
             '本次真实CSV→现有策略核心→模拟柜台→独立复核→报告链路完成；这不替代真实行情接入、真实柜台报撤单或实盘成交验收。']
    if probabilistic:
        rows += ['', '## 概率模型参数与可追溯证据', '',
                 '设前后盘口时间为 t−、t+，订单到达时间为 ta，r=(ta−t−)/(t+−t−)。对每个可交易档位分别计算：后盘口配置深度内不差于该档价的累计量，扣除前盘口更优档原数量并取非负，得到V+；该档原量为V−，s=min(1,V+/V−)。旧报告无档位字段时沿用旧模型口径。不利价格移动除以前盘口买卖价差（至少一个tick）得到a。', '',
                 '`p = s + (1−s) × (1−r) × exp[−w × r × (a + 1−s)]`', '',
                 f"本次w={metadata['loss_weight']}，共同随机因素占比={metadata['shared_fraction']}，seed={metadata['seed']}，最大插值跨度={metadata['max_bridge_gap_ms']}ms。跨度超界、缺后盘口、跨午休或集合竞价不做概率插值；该委托保留到新盘口/撤单，缺失不会被默认为成交。",
                 'p是拟占用的每手可见流动性的留存概率。每张盘口先分配最多剩余目标手数，再逐手以u<p抽样；未成交抽样代表该手流失，同样从该张盘口预算中扣除。单档足以覆盖当前剩余量时，该档全成概率为p的剩余手数次方，否则为0；这不是跨档整单的联合成交概率；不同腿共享部分随机因素，共同因素占比不等于实际相关系数。成交按前盘口各档分别计价和扣量，同一次10ms到达可跨档成交，严格受原限价和深度约束，不从后盘口挑选更有利的价格。',
                 f"概率尝试 {checked['attempts']} 次，其中可抽样 {checked['sampled_attempts']} 次；状态分布：{checked['statuses']}。", '',
                 '[逐笔概率、两端时间、抽样值与数量预算](probabilities.csv)', '',
                 '**本报告是一组固定种子、未校准参数下的情景结果，不是期望收益或获利保证；尚未用真实委托/成交录制校准，也未给出多种子分布。**']
        symbols = {item['instrument']: item['symbol'] for item in metadata['inputs']}
        status_names = {'sampled': '已抽样', 'gap_too_long': '前后盘口跨度超限',
                        'limit_not_marketable': '盘口价超出委托限价', 'missing_bracket': '缺有效前后盘口',
                        'invalid_previous': '前盘口无效'}
        rows += ['', '## 逐次撮合结果', '',
                 '每手概率是模型值；“分配→成交”列表示本次占用多少手前盘口预算、实际抽中多少手。0→0且概率为“—”表示本次不能抽样，不等于成交概率被估计为零。完整随机值见上方概率CSV。', '',
                 '| 日期 / 尝试时间 | 合约 / 方向 | 前盘口价 | 每手概率 | 分配→成交（手） | 处理原因 |',
                 '| --- | --- | ---: | ---: | ---: | --- |']
        for attempt in records(output / 'probabilities.csv'):
            probability = f"{float(attempt['unit_probability']) * 100:.2f}%" if attempt['status'] == 'sampled' else '—'
            side = '买' if attempt['side'] == 'buy' else '卖'
            outcome = status_names.get(attempt['status'], attempt['status'])
            if attempt['status'] == 'sampled':
                outcome = '预算已被占用' if not int(attempt['allocated']) else '抽样全部成交' if attempt['filled'] == attempt['allocated'] else '抽样部分成交' if int(attempt['filled']) else '抽样未成交'
            rows.append(f"| {attempt['day']} {attempt['time']} | {symbols[attempt['instrument']]} / {side} | {attempt['price_points']} | {probability} | {attempt['allocated']}→{attempt['filled']} | {outcome} |")
    text = '\n'.join(rows) + '\n'
    (output / 'report.md').write_text(text, encoding='utf8')
    # 无外部依赖的离线HTML，表格保持可检索，不把实现日志混成交易结论。
    blocks = []
    table_open = False
    def inline(value):
        value = html.escape(value)
        value = re.sub(r'\[([^\]]+)\]\(([^)]+)\)', r'<a href="\2">\1</a>', value)
        value = re.sub(r'\*\*([^*]+)\*\*', r'<strong>\1</strong>', value)
        return re.sub(r'`([^`]+)`', r'<code>\1</code>', value)
    for line in rows:
        if line.startswith('|'):
            if set(line.replace('|', '').replace(':', '').replace('-', '').replace(' ', '')) == set():
                continue
            if not table_open:
                blocks.append('<div class="table"><table>')
                table_open = True
            blocks.append('<tr>' + ''.join('<td>' + html.escape(cell.strip()) + '</td>' for cell in line.strip('|').split('|')) + '</tr>')
        else:
            if table_open:
                blocks.append('</table></div>')
                table_open = False
            if line.startswith('# '):
                blocks.append('<h1>' + html.escape(line[2:]) + '</h1>')
            elif line.startswith('## '):
                blocks.append('<h2>' + html.escape(line[3:]) + '</h2>')
            elif line.startswith('### '):
                blocks.append('<h3>' + html.escape(line[4:]) + '</h3>')
            elif line.startswith('!['):
                matched = re.fullmatch(r'!\[([^\]]+)\]\(([^)]+)\)', line)
                if not matched:
                    raise ValueError('图表图片引用格式无效')
                blocks.append('<img style="width:100%;height:auto" alt="' + html.escape(matched[1], quote=True)
                              + '" src="' + html.escape(matched[2], quote=True) + '">')
            elif line:
                blocks.append('<p>' + inline(line) + '</p>')
    if table_open:
        blocks.append('</table></div>')
    page = '<!doctype html><html lang="zh-CN"><meta charset="utf-8"><title>' + html.escape(title) + '</title><style>body{font:16px/1.65 system-ui,sans-serif;max-width:1200px;margin:40px auto;padding:0 24px;color:#172b40;background:#f6f8fa}h1{font-size:28px}h2{margin-top:36px}table{border-collapse:collapse;background:white;width:100%}td{padding:9px 12px;border:1px solid #d6dfe7;white-space:nowrap}tr:first-child{font-weight:bold;background:#e8eff6}.table{overflow:auto}p{overflow-wrap:anywhere}</style><body>' + '\n'.join(blocks) + '</body></html>'
    (output / 'report.html').write_text(page, encoding='utf8')
    result = dict(summary, status=status, closed_cycles=len(closed), completed_held_cycles=len(held),
                  closed_cycle_gross_cents=flat_pnl, net_pnl_available=fees_known, verification=checked,
                  daily=daily, cycles_detail=cycles, positions=positions)
    (output / 'summary.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    print(f"REPORT {output / 'report.html'}\nSTATUS {status}\nGROSS_REALIZED_CNY {money(summary['realized_gross_cents'])}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data-root', type=Path, required=True)
    parser.add_argument('--contract-expiry', type=dt.date.fromisoformat, help='按contracts.csv读取IM/MO月份和行权价；显式提供核实的到期日')
    dates = parser.add_mutually_exclusive_group(required=True)
    dates.add_argument('--week', type=dt.date.fromisoformat, help='周一日期，例如2026-05-11')
    dates.add_argument('--start', type=dt.date.fromisoformat, help='连续回测开始日期，须同时提供--end')
    parser.add_argument('--end', type=dt.date.fromisoformat, help='连续回测结束日期（包含），最多366个交易日')
    parser.add_argument('--binary', type=Path, default=Path('build/linux/option_arb_backtest'))
    parser.add_argument('--timeout-seconds', type=int, default=None, help='离线引擎超时秒数；缺省周300、连续区间1200')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--runtime-config', type=Path, help='使用option_arb_live历史市场模式，保存实际启动INI')
    parser.add_argument('--entry-filter', type=Path, help='研究专用盘前入场筛选表，仅接受带明确合约配置的回测')
    parser.add_argument('--depth-stress-config', type=Path, help='可选离线容量压力配置；默认不缩量')
    parser.add_argument('--backtest-config', type=Path, default=Path(__file__).resolve().parents[1] / 'configs/backtest.cfg', help='离线撮合延迟和惩罚权重配置，默认configs/backtest.cfg')
    parser.add_argument('--latency-ms', type=Decimal, help='覆盖延迟毫秒，0.001—5000，步长0.001毫秒（1微秒）')
    parser.add_argument('--model', choices=['probability-bridge', 'next-quote'], default='probability-bridge')
    parser.add_argument('--loss-weight', type=float, help='覆盖配置中的损失惩罚权重，0—100')
    parser.add_argument('--seed', type=int, default=20261201)
    parser.add_argument('--shared-fraction', type=float, default=0.5)
    parser.add_argument('--max-bridge-gap-ms', type=int, default=1000)
    parser.add_argument('--capital-config', type=Path, help='资金/保证金/融资/增仓配置；启用后按配置内费率计费')
    parser.add_argument('--strategy-config', type=Path, default=Path(__file__).resolve().parents[1] / 'configs/strategy.cfg', help='策略深度与开仓/补腿/平仓阈值')
    parser.add_argument('--quote-depth', type=int, choices=range(1, 6), help='覆盖策略配置：可见与可交易统一使用前N档')
    parser.add_argument('--exit-mode', choices=['scheduled', 'spread-only'], default='scheduled', help='scheduled保留定时退出；spread-only仅取消定时退出，保留价差/资金风险退出')
    parser.add_argument('--future-fee', type=Decimal, help='每手期货开平费用情景，人民币元；须与期权费用一同提供')
    parser.add_argument('--option-fee', type=Decimal, help='每手期权开平费用情景，人民币元')
    args = parser.parse_args()
    if args.timeout_seconds is not None and not 1 <= args.timeout_seconds <= 86400:
        parser.error('离线超时须为1到86400秒')
    try:
        strategy_policy = load_strategy(args.strategy_config, args.quote_depth)
        backtest_policy = load_backtest(args.backtest_config, args.latency_ms, args.loss_weight)
        retained_percent = load_depth_stress(args.depth_stress_config)
        universe = load_universe(args.data_root, args.contract_expiry)
    except (ValueError, ArithmeticError, OSError) as error:
        parser.error(str(error))
    args.latency_ms = backtest_policy['latency_ms']
    args.loss_weight = backtest_policy['loss_weight']
    if args.week and (args.week.weekday() != 0 or args.end):
        parser.error('week必须为周一，且不能与end同时使用')
    if args.start and (args.end is None or args.start > args.end):
        parser.error('start须配合不早于开始日期的end')
    if not 0 <= args.loss_weight <= 100 or not 0 <= args.shared_fraction <= 1 or not 0 <= args.seed < 2**64 or not 1 <= args.max_bridge_gap_ms <= 5000:
        parser.error('损失权重0—100、共同因素0—1、64位无符号种子、跨度1—5000ms')
    if (args.future_fee is None) != (args.option_fee is None):
        parser.error('期货和期权费用必须同时提供，或同时省略')
    if args.capital_config and args.future_fee is not None:
        parser.error("资金配置已含费率，不能同时指定固定每手费用")
    fees = []
    for value in (args.future_fee, args.option_fee):
        if value is not None and (not value.is_finite() or value < 0 or value * 100 != (value * 100).to_integral_value() or value > 10000):
            parser.error('费用须为0—10000元且精确到分')
        fees.append(None if value is None else int(value * 100))
    root = args.data_root.resolve()
    binary = args.binary.resolve()
    start = args.week or args.start
    end = args.week + dt.timedelta(days=4) if args.week else args.end
    start_key, end_key = start.strftime('%Y%m%d'), end.strftime('%Y%m%d')
    manifest = json.loads((root / 'pull_summary.json').read_text(encoding='utf-8-sig'))
    paths = sorted(path for path in root.glob('*/*/*.csv') if start_key <= path.parent.name <= end_key)
    days = sorted({path.parent.name for path in paths})
    expected_days = sorted(day for day in manifest['rows_per_day'] if start_key <= day <= end_key)
    symbols = symbols_for(universe)
    if universe and int(end_key) >= universe['expiry']:
        parser.error('当前回放不含到期结算；结束日期必须早于到期日')
    if not days or len(days) > 366 or days != expected_days or (args.week and len(days) != 5):
        parser.error('回测须包含清单内全部交易日，周模式须5日，连续区间最多366日；缺失不能默认为零')
    if args.start and (days[0] != start_key or days[-1] != end_key):
        parser.error('连续区间起止日期必须在数据集中，不能静默缩短范围')
    if any(sorted(path.stem for path in paths if path.parent.name == day) != sorted(symbols) for day in days):
        parser.error(f'每个交易日必须恰有{len(symbols)}个指定合约，不允许缺失或重复；无行情的期权可保留表头')
    if args.output.exists() and any(args.output.iterdir()):
        parser.error('输出目录须为空，避免覆盖既有回测；请为新参数指定新目录')
    args.output.mkdir(parents=True, exist_ok=True)
    inputs = [dict(day=path.parent.name, instrument=str(instrument_for_symbol(path.stem,universe)), symbol=path.stem,
                   path=str(path), bytes=path.stat().st_size, sha256=digest(path)) for path in paths]
    command = [str(binary), str(root), start_key, end_key, str(args.output.resolve()), str(args.latency_ms), str(fees[0] or 0), str(fees[1] or 0),
               args.model, str(args.loss_weight), str(args.seed), str(args.shared_fraction), str(args.max_bridge_gap_ms)]
    capital_policy = load_policy(args.capital_config) if args.capital_config else None
    if args.capital_config:
        config_copy = args.output / 'capital-config.cfg'
        config_copy.write_text(args.capital_config.read_text(encoding='utf-8-sig'), encoding='utf8')
        command.append(str(config_copy.resolve()))
    if not args.capital_config:
        command.append('-')
    strategy_copy = args.output / 'strategy-config.cfg'
    save_strategy(strategy_copy, strategy_policy)
    backtest_copy = args.output / 'backtest-config.cfg'
    save_backtest(backtest_copy, backtest_policy)
    command += [args.exit_mode, str(strategy_copy.resolve())]
    if args.depth_stress_config:
        stress_copy = args.output / 'depth-stress-config.cfg'
        stress_copy.write_text(f'retained_percent={retained_percent}\n', encoding='utf8')
        command.append(str(retained_percent))
    if universe:
        universe_copy = args.output / 'universe-config.cfg'
        save_universe(universe_copy, universe)
        if not args.depth_stress_config:
            command.append('100')
        command.append(str(universe_copy.resolve()))
    if args.entry_filter:
        if not universe:
            parser.error('入场筛选必须指定真实合约及到期日')
        filter_copy = args.output / 'entry-filter.csv'
        filter_copy.write_text(args.entry_filter.read_text(encoding='utf-8-sig'), encoding='utf8')
        command.append(str(filter_copy.resolve()))
    if args.runtime_config:
        launch = configparser.ConfigParser(interpolation=None)
        launch.read(args.runtime_config, encoding='utf-8-sig')
        if launch['runtime'].get('mode') != 'historical':
            parser.error('报告工具只允许历史市场，禁止连接真实柜台')
        launch['runtime']['state_directory'] = str((args.output / 'runtime-state').resolve())
        launch['replay'].update(data_root=str(root), output=str(args.output.resolve()), **{'from': start_key, 'through': end_key})
        launch['strategy']['config'] = str(strategy_copy.resolve())
        launch['strategy']['exit_mode'] = args.exit_mode
        launch['account']['config'] = str(config_copy.resolve())
        launch['simulation'].update(latency_us=str(latency_nanoseconds(args.latency_ms)//1000), loss_weight=str(args.loss_weight),
            seed=str(args.seed), shared_fraction=str(args.shared_fraction), max_gap_ms=str(args.max_bridge_gap_ms), depth_retained_percent=str(retained_percent))
        if universe:
            launch['replay']['universe'] = str(universe_copy.resolve())
        if args.entry_filter:
            launch['strategy']['entry_filter'] = str(filter_copy.resolve())
        effective = args.output / 'runtime-config.ini'
        with effective.open('w', encoding='utf8') as stream:
            launch.write(stream)
        command = [str(binary), '--config', str(effective.resolve())]
    metadata = dict(quote_depth=strategy_policy['quote_depth'], strategy_policy=strategy_policy, strategy_config_sha256=digest(strategy_copy), exit_mode=args.exit_mode, range_mode=bool(args.start), capital_policy=capital_policy, capital_config_sha256=digest(config_copy) if args.capital_config else None, start=str(start), end=str(end), latency_ms=args.latency_ms, future_fee_cents=fees[0], option_fee_cents=fees[1],
                    backtest_policy=backtest_policy, backtest_config_sha256=digest(backtest_copy),
                    mode='offline_simulation', model=args.model, loss_weight=args.loss_weight, shared_fraction=args.shared_fraction,
                    seed=args.seed, max_bridge_gap_ms=args.max_bridge_gap_ms, command=command, binary_sha256=digest(binary), manifest=manifest, inputs=inputs,
                    source_sha256={str(path): digest(path) for path in [Path('apps/backtest_main.cpp'), Path('src/backtest/session.cpp'), Path('include/option_arb/backtest/session.hpp'), Path('include/option_arb/application/trading_port.hpp'), Path('src/backtest/strategy.cpp'), Path('include/option_arb/backtest/strategy.hpp'), Path('tools/strategy_config.py'), Path('src/backtest/csv_replay.cpp'),
                                     Path('src/backtest/probability_matcher.cpp'), Path('src/adapters/historical/market.cpp'), Path('src/adapters/historical/feed.cpp'), Path('include/option_arb/adapters/historical/market.hpp'), Path('src/application/strategy_config.cpp'), Path('tools/backtest_config.py'), Path('src/backtest/capital.cpp'), Path('include/option_arb/backtest/capital.hpp'), Path('tools/capital_report.py'), Path('tools/capital_source_quotes.py'), Path('tools/verify_probability.py'), Path('tools/report_events.py'),
                                     Path('src/application/combo_engine.cpp'), Path('src/application/portfolio.cpp'), Path('include/option_arb/application/portfolio.hpp'), Path('src/domain/pricing.cpp'), Path('src/domain/order_ledger.cpp'), Path(__file__)]},
                    state='running')
    if args.depth_stress_config:
        metadata.update(depth_retained_percent=retained_percent, depth_stress_config_sha256=digest(stress_copy),
                        scenario='persistent_depth_capacity', rounding='floor_per_level_then_compact')
        metadata['source_sha256']['tools/depth_stress.py'] = digest(Path('tools/depth_stress.py'))
    if universe:
        metadata.update(market_universe=universe, universe_config_sha256=digest(universe_copy),
                        contracts_sha256=digest(root / 'contracts.csv'), empty_option_policy='no_quotes_no_fabrication')
        metadata['source_sha256']['tools/market_universe.py'] = digest(Path('tools/market_universe.py'))
    if args.entry_filter:
        metadata['entry_filter_sha256'] = digest(filter_copy)
        with filter_copy.open(encoding='utf-8') as rule_stream:
            metadata['dynamic_entry_exit'] = rule_stream.readline().startswith('day,second,strike,units,')
        for name in ('src/backtest/entry_filter.cpp', 'include/option_arb/backtest/entry_filter.hpp'):
            metadata['source_sha256'][name] = digest(Path(name))
    if args.runtime_config:
        metadata.update(runtime_mode='historical', runtime_config_sha256=digest(effective))
        for name in ('apps/live_main.cpp', 'src/runtime/config.cpp', 'tools/run_historical_market.py', 'tools/historical_reconciliation.py', 'src/application/channels.cpp', 'include/option_arb/application/strategy_config.hpp'):
            metadata['source_sha256'][name] = digest(Path(name))
    metadata_path = args.output / 'run-metadata.json'
    metadata_path.write_text(json.dumps(metadata, ensure_ascii=False, indent=2), encoding='utf8')
    print(f'BACKTEST {start}..{end} files={len(paths)} latency_ms={args.latency_ms} model={args.model} seed={args.seed}', flush=True)
    try:
        subprocess.run(command, check=True, timeout=args.timeout_seconds or (300 if args.week else 1200))
        report(args.output, metadata)
        metadata['state'] = 'completed_and_independently_checked'
    except Exception:
        metadata['state'] = 'failed_or_unverified'
        raise
    finally:
        metadata_path.write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + '\n', encoding='utf8')


if __name__ == '__main__':
    main()
