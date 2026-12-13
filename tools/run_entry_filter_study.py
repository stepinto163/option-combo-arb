"""串行运行原规则、观察期和历史筛选三组真实季度回测，保留全部资金和未平仓。"""
import argparse
import base64
import gzip
import csv
import html
import json
import os
from pathlib import Path
import signal
import subprocess
import sys

from backtest_volatile_periods import archive_capital_evidence
from evaluate_spread_parameters import collect_result, digest, read_json, write_json

NAMES = {'baseline': '原规则', 'warmup': '仅5日观察', 'rolling': '5日观察＋历史筛选'}
EVIDENCE = ('orders.csv', 'fills.csv', 'cycles.csv', 'positions.csv', 'daily.csv',
            'capital.csv', 'capital-positions.csv', 'capital-summary.json', 'engine-summary.json',
            'probabilities.csv', 'decisions.csv', 'alerts.csv', 'opening-budgets.csv', 'inputs.csv')


def records(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def run_case(args, name, metadata):
    """独立子进程组看门狗；不并行跑行情，失败不会生成完成状态。"""
    root = Path(metadata['inputs'][0]['path']).parent.parent.parent
    folder = args.output / name
    command = [sys.executable, 'tools/backtest_week.py', '--data-root', str(root),
               '--contract-expiry', '2025-12-19', '--start', metadata['start'], '--end', metadata['end'],
               '--binary', str(args.binary), '--strategy-config', str(args.baseline / 'strategy-config.cfg'),
               '--capital-config', str(args.baseline / 'capital-config.cfg'),
               '--backtest-config', str(args.baseline / 'backtest-config.cfg'), '--exit-mode', 'spread-only',
               '--seed', str(metadata['seed']), '--timeout-seconds', '7200', '--output', str(folder)]
    if name != 'baseline':
        command += ['--entry-filter', str(args.output / f'{name}-filter.csv')]
    print(f'START {name}', flush=True)
    with (args.output / f'{name}-run.log').open('w', encoding='utf8') as log:
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            code = process.wait(timeout=7500)
        except BaseException:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()
            raise
    if code:
        raise RuntimeError(f'{name}失败，查看对应run.log；未当作通过')
    result = collect_result(folder, name, 'retrospective_historical_entry_filter')
    result['gate_audit'] = verify_entries(folder)
    capital = read_json(folder / 'capital-summary.json')
    result.update(minimum_available_yuan=capital['minimum_available_cents'] / 100,
                  margin_call_frames=capital['margin_call_frames'])
    print(f"COMPLETE {name} cycles={result['closed']} net={result['net_equity_yuan']:.2f} active={result['active']}", flush=True)
    return result


def verify_entries(folder):
    """独立检查每笔真实模拟开仓的日期、方向、行权价及门槛，退出仍由核心核验。"""
    table = folder / 'entry-filter.csv'
    cycles = records(folder / 'cycles.csv')
    if not table.exists():
        return dict(mode='baseline', cycles=len(cycles))
    rows = records(table)
    assert all(int(row['history_through']) < int(row['day']) for row in rows)
    rules = {(row['day'], row['strike'], row['direction']): row for row in rows}
    for cycle in cycles:
        direction = '0' if cycle['direction'] == 'sell_synthetic' else '1'
        row = rules[cycle['open_day'], cycle['strike'], direction]
        assert row['allowed'] == '1', cycle
        assert float(cycle['entry_line']) + 1e-6 >= float(row['min_open_points']), (row, cycle)
    return dict(mode='historical_table', cycles=len(cycles), rules=len(rows), passed=True)


def archive_execution_sources(output, plan):
    """保存实际运行源码字节；运行期间被改写的文件必须拒绝，不能冒充原版本。"""
    root = Path(__file__).resolve().parents[1]
    sources = {}
    for name in NAMES:
        metadata = read_json(output / name / 'run-metadata.json')
        sources.update(metadata['source_sha256'])
    sources.update({'tools/' + name: value for name, value in plan['source_sha256'].items()})
    sources['tools/run_entry_filter_study.py'] = plan['runner_sha256']
    snapshot = {}
    for name, expected in sources.items():
        path = Path(name) if Path(name).is_absolute() else root / name
        if digest(path) != expected:
            raise ValueError(f'运行来源文件在实验中被改写：{name}')
        snapshot[path.relative_to(root).as_posix()] = dict(sha256=expected, base64=base64.b64encode(path.read_bytes()).decode())
    payload = json.dumps(snapshot, ensure_ascii=False).encode()
    (output / 'execution-source-snapshot.json.gz').write_bytes(gzip.compress(payload, mtime=0))


def display_stat(value, pattern):
    """避免浮点尾差在已归零账户显示成−0.00，原始核算数值不改。"""
    if value is None:
        return '无已平样本'
    if isinstance(value, float) and abs(value) < .005:
        value = 0.0
    return format(value, pattern)


def describe_rules(settings):
    """报告直接读取冻结参数，修改配置后不能继续显示旧的5日/3日文案。"""
    recent = settings['recent_days']
    earlier = settings['window_days'] - recent
    return ['', f"筛选：前{settings['warmup_days']}个交易日不新开；每天仅使用前{settings['window_days']}个已结束交易日。每个方向每日有效分钟至少{settings['minimum_valid_minutes_per_day']}个。",
            '', f"同一行权价分别计算开仓P{settings['entry_quantile'] * 100:g}、反向价差P{settings['exit_quantile'] * 100:g}；最近{recent}日中心与较早{earlier}日的差不得超过较早中心P90−P10（最低{settings['minimum_center_band_points']:g}点）。",
            '', f"等待检查：每天09:35后的首个开{settings['open_points']:g}信号作起点；至少{settings['minimum_matured_origins']}个完整观察{settings['wait_natural_days']:g}自然日的起点，其中至少{settings['minimum_hit_fraction']:.0%}达到平仓{settings['exit_points']:g}。未观察完者单列，即使已经成功也不提前入样；起点可能重叠，不是独立概率估计。",
            '', f"价格门槛取固定开仓底线、历史开仓分位数、费息安全空间三者最大值。安全空间按一份1:2:2估计往返手续费、整笔借款{settings['wait_natural_days']:g}日利息及{settings['safety_yuan']:g}元缓冲计算；参考退出取固定平仓目标与历史反向分位数中较低者。同价估计费用，不保证实际成交和持仓成本。已有仓位退出规则不变。"]


def validate_plan(plan, metadata):
    """历史信号统计必须匹配本次执行阈值，拒绝只改研究文件却沿用旧策略。"""
    settings = plan['settings']
    policy = metadata['strategy_policy']
    exits = ('exit_threshold_points', 'exit_1030_points', 'exit_1330_points', 'exit_1430_points')
    if settings['open_points'] != policy['open_threshold_points'] or any(policy[key] != settings['exit_points'] for key in exits):
        raise ValueError('研究开平阈值与实际策略不一致；请同步配置并重新生成规则')


def describe_first_entries(output, labels):
    """例子取自本次实际周期，重新运行不同配置时不能保留旧的日期和价格。"""
    lines = ['', '观察期跳过某笔交易，不等于提前识别出它的持仓风险。各组首个完整组合如下：']
    for name, label in labels.items():
        completed = [row for row in records(output / name / 'cycles.csv') if row['reached_holding'] == '1']
        if completed:
            row = completed[0]
            closed = f"{row['close_day']} {row['close_time']}平仓" if row['flat_verified'] == '1' else '期末未归零'
            lines += ['', f"{label}：{row['open_day']} {row['open_time']}，K={row['strike']}，开仓价差{row['entry_line']}；{closed}。"]
        else:
            lines += ['', f'{label}：没有完整建仓。']
    return lines


def render(output, results):
    """比较收益与资金效率，全部持仓事件保留；不把少交易或低回撤直接称为改善。"""
    settings = read_json(output / 'experiment-plan.json')['settings']
    labels = dict(baseline='原规则', warmup=f"仅{settings['warmup_days']}日观察", rolling=f"{settings['warmup_days']}日观察＋历史筛选")
    metadata = read_json(output / 'baseline/run-metadata.json')
    strategy, capital = metadata['strategy_policy'], metadata['capital_policy']
    fields = [('已归零周期', 'closed', 'd'), ('其中当日归零（含撤回）', 'same_day_closed', 'd'),
              ('已实现毛损益（元）', 'gross_yuan', ',.2f'), ('手续费（元）', 'fees_yuan', ',.2f'),
              ('全账户融资利息（元）', 'interest_yuan', ',.2f'),
              ('扣费扣息净损益，不含浮动（元）', 'net_realized_yuan', ',.2f'),
              ('期末浮动损益（元）', 'unrealized_yuan', ',.2f'), ('含浮动净损益（元）', 'net_equity_yuan', ',.2f'),
              ('期末未平组合', 'active', 'd'), ('最长归零周期（小时）', 'max_closed_hours', ',.2f'),
              ('归零周期时长中位数（含撤回，小时）', 'median_closed_hours', ',.2f'),
              ('记录快照最大回撤（元）', 'max_recorded_drawdown_yuan', ',.2f'),
              ('最低可用资金（元）', 'minimum_available_yuan', ',.2f'), ('资金风险退出', 'risk_exits', 'd')]
    lines = ['# IM2512 入场筛选对照', '', f"{metadata['start']}—{metadata['end']}，{len({row['day'] for row in metadata['inputs']})}交易日；账户{capital['initial_cents'] / 1000000:g}万元，借款{capital['borrowed_cents'] / 1000000:g}万元，年息{capital['annual_rate']:.1%}，{metadata['quote_depth']}档，{metadata['latency_ms']}ms，种子{metadata['seed']}。", '',
             f"三组均回放完整区间，观察期和空仓期照计整笔贷款利息。开{strategy['open_threshold_points']:g}/补{strategy['repair_threshold_points']:g}/平{strategy['exit_threshold_points']:g}不变，无第二日定时退出，保留资金和异常退出。", '',
             '| 指标 | ' + ' | '.join(labels.values()) + ' |', '| --- | ---: | ---: | ---: |']
    for label, key, pattern in fields:
        lines.append('| ' + label + ' | ' + ' | '.join(display_stat(row[key], pattern) for row in results) + ' |')
    completed = [sum(row['reached_holding'] == '1' and row['flat_verified'] == '1' for row in records(output / result['name'] / 'cycles.csv')) for result in results]
    lines.append('| 完整建仓后平仓次数 | ' + ' | '.join(map(str, completed)) + ' |')
    improvement = results[2]['net_equity_yuan'] - results[0]['net_equity_yuan']
    lines += ['', f"历史筛选相对原规则的账户净结果变化：{improvement:+,.2f}元。原规则最长持仓{results[0]['max_closed_hours'] / 24:.2f}自然日；筛选组的最长持仓和未平仓见上表。单笔质量、持仓期限和全账户净收益须分别评估。",
              '', '归零周期包含未成交撤回；完整建仓后平仓单列。所有未平仓及浮动损益保留，最大回撤是记录快照估值，不保证按当时盘口可实际清算。']
    lines += describe_rules(settings)
    lines += describe_first_entries(output, labels)
    lines += ['', '这是一轮已经观察过IM2512行情后的固定假设检验，未按本轮收益调参，不属于未见样本验证。撮合概率未实盘校准，仅一枚随机种子；不宣称找到最优参数或已验证未来季度收益。',
              '', '## 开平仓事件', '', '| 组别 | 周期 | 开仓日期时刻 | K / 方向 / 份数 | 开仓价差 | 平仓日期时刻 | 退出原因 | 毛损益 | 手续费 | 归零 |',
              '| --- | ---: | --- | --- | ---: | --- | --- | ---: | ---: | --- |']
    for result in results:
        name = result['name']
        for cycle in records(output / name / 'cycles.csv'):
            direction = '卖合成＋买期货' if cycle['direction'] == 'sell_synthetic' else '买合成＋卖期货'
            reason = {'spread': '反向价差达标', 'opening_timeout': '开仓超时撤回'}.get(cycle['exit_reason'], cycle['exit_reason'])
            state = '已归零' if cycle['flat_verified'] == '1' else '未归零'
            lines.append(f"| {labels[name]} | {cycle['session']} | {cycle['open_day']} {cycle['open_time']} | {cycle['strike']} / {direction} / {cycle['units']} | {cycle['entry_line']} | {cycle['close_day']} {cycle['close_time']} | {reason} | {int(cycle['realized_gross_cents']) / 100:.2f} | {int(cycle['fee_cents']) / 100:.2f} | {state} |")
    (output / 'report.md').write_text('\n'.join(lines) + '\n', encoding='utf8')
    write_html_report(output, lines, labels)


def write_html_report(output, lines, labels):
    """同一份Markdown内容生成离线页面，展示来源与执行来源分开记录。"""
    blocks, table = [], False
    for line in lines:
        if line.startswith('| ---'):
            continue
        if line.startswith('|'):
            if not table:
                blocks.append('<div class="scroll"><table>')
                table = True
            blocks.append('<tr>' + ''.join('<td>' + html.escape(cell.strip()) + '</td>' for cell in line.strip('|').split('|')) + '</tr>')
        else:
            if table:
                blocks.append('</table></div>')
                table = False
            tag = 'h1' if line.startswith('# ') else 'h2' if line.startswith('## ') else 'p'
            blocks.append(f'<{tag}>' + html.escape(line.lstrip('# ')) + f'</{tag}>')
    if table:
        blocks.append('</table></div>')
    blocks.append('<p>' + ' · '.join(f'<a href="{name}/report.html">{label}完整报告</a>' for name, label in labels.items()) + '</p>')
    style = 'body{max-width:1280px;margin:32px auto;padding:0 20px;font:17px/1.7 system-ui;color:#14283e}.scroll{overflow:auto}table{border-collapse:collapse;width:100%}td{padding:10px;border-bottom:1px solid #ccd4dd;white-space:nowrap;text-align:right}td:first-child{text-align:left}tr:first-child{background:#14283e;color:white}'
    (output / 'report.html').write_text('<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>IM2512入场筛选对照</title><style>' + style + '</style>' + ''.join(blocks) + '</html>', encoding='utf8')
    write_json(output / 'report-render-provenance.json', dict(source_sha256=digest(Path(__file__)),
               comparison_sha256=digest(output / 'comparison.json'), report_sha256=digest(output / 'report.html'),
               execution_source_snapshot_sha256=digest(output / 'execution-source-snapshot.json.gz')))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--binary', type=Path, default=Path('build/linux-release/option_arb_backtest'))
    args = parser.parse_args()
    if os.name != 'posix':
        parser.error('请在Ubuntu运行，以启用独立进程组看门狗')
    args.binary = args.binary.resolve()
    plan = read_json(args.output / 'experiment-plan.json')
    if plan['state'] != 'prepared':
        parser.error('筛选表未完成或已运行；请使用新输出目录')
    for name, expected in plan['rules_sha256'].items():
        if digest(args.output / name) != expected:
            raise ValueError('冻结规则哈希不符')
    metadata = read_json(args.baseline / 'run-metadata.json')
    if digest(args.baseline / 'run-metadata.json') != plan['baseline_sha256']:
        raise ValueError('规则生成时的基线与运行基线不同')
    validate_plan(plan, metadata)
    plan.update(state='running_backtests', binary_sha256=digest(args.binary),
                runner_sha256=digest(Path(__file__)))
    write_json(args.output / 'execution-plan.json', plan)
    results = []
    try:
        for name in NAMES:
            results.append(run_case(args, name, metadata))
            write_json(args.output / 'comparison.json', results)
            if name == 'baseline':
                checks = {file: digest(args.output / name / file) == digest(args.baseline / file) for file in EVIDENCE}
                write_json(args.output / 'baseline-compatibility.json', checks)
                if not all(checks.values()):
                    raise ValueError('关闭筛选后原始交易/资金结果发生变化')
        archive_execution_sources(args.output, plan)
        render(args.output, results)
        archive_capital_evidence(args.output, threshold_bytes=1_000_000)
        plan['state'] = 'completed_and_independently_checked'
    except BaseException:
        plan['state'] = 'failed_or_unverified'
        raise
    finally:
        write_json(args.output / 'execution-plan.json', plan)


if __name__ == '__main__':
    main()
