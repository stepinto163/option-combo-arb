"""串行运行原始、50%、20%容量压力并生成对照报告；不属于性能负载测试。"""
import argparse
import csv
import html
import json
import os
import signal
import subprocess
import sys
from collections import Counter
from pathlib import Path

from evaluate_spread_parameters import collect_result, digest, read_json, write_json
from depth_stress import load_depth_stress

REPO = Path(__file__).resolve().parents[1]
CASES = (('baseline', 100), ('depth50', 50), ('depth20', 20))


def execute(command):
    """独立进程组加超时看门狗；超时终止整个回测组，不遗留引擎子进程。"""
    if os.name != 'posix':
        raise ValueError('请在Ubuntu运行容量压力入口，以启用进程组看门狗')
    process = subprocess.Popen(command, cwd=REPO, start_new_session=True)
    try:
        return_code = process.wait(timeout=1500)
    except BaseException:
        os.killpg(process.pid, signal.SIGKILL)
        process.wait()
        raise
    if return_code:
        raise subprocess.CalledProcessError(return_code, command)


def run_case(args, name, percent):
    """每场景从空账户开始，使用一致价格、参数和种子；禁止复用未经核验的残留结果。"""
    folder = args.output / name
    command = [sys.executable, str(REPO / 'tools/backtest_week.py'), '--data-root', str(args.data_root),
               '--start', args.start, '--end', args.end, '--binary', str(args.binary),
               '--strategy-config', str(REPO / 'configs/strategy-candidate-open7-exit4.cfg'),
               '--capital-config', str(REPO / 'configs/capital-borrowed-1.5m.cfg'),
               '--backtest-config', str(REPO / 'configs/backtest-0.5ms.cfg'), '--exit-mode', 'spread-only',
               '--seed', '20261201', '--output', str(folder)]
    if percent != 100:
        config = REPO / f'configs/stress-depth-{percent}.cfg'
        if load_depth_stress(config) != percent:
            raise ValueError(f'矩阵场景名称与压力配置不一致：{config}')
        command += ['--depth-stress-config', str(config)]
    print(f'START {name} retained={percent}% {args.start}..{args.end}', flush=True)
    execute(command)
    return collect_capacity_result(folder, name, percent)


def collect_capacity_result(folder, name, percent):
    """补齐按决策/实际重报统计；旧repair_rounds含正常撤后核对，不代表真实补单。"""
    result = collect_result(folder, name, 'capacity_stress')
    capital = read_json(folder / 'capital-summary.json')
    with (folder / 'cycles.csv').open(encoding='utf8', newline='') as stream:
        cycles = list(csv.DictReader(stream))
    with (folder / 'orders.csv').open(encoding='utf8', newline='') as stream:
        opening_orders = Counter(row['session'] for row in csv.DictReader(stream)
                                 if row['action'] == 'submit' and row['offset'] == '0')
    with (folder / 'decisions.csv').open(encoding='utf8', newline='') as stream:
        repair_checks = {row['session'] for row in csv.DictReader(stream) if row['kind'] in ('2', '3')}
    result.update(retained_percent=percent, minimum_available_yuan=capital['minimum_available_cents'] / 100,
                  maximum_utilization=capital['maximum_utilization'],
                  maximum_stress_utilization=capital['maximum_stress_utilization'],
                  margin_call_frames=capital['margin_call_frames'], ending_stale=capital['ending_stale'],
                  repair_check_cycles=len(repair_checks),
                  repair_cycles=sum(count > 3 for count in opening_orders.values()),
                  incomplete_openings=sum(row['reached_holding'] != '1' for row in cycles),
                  cycles=len(cycles))
    for path in folder.iterdir():
        if path.suffix == '.csv' or path.name == 'performance-metrics.json':
            result['evidence_sha256'][path.name] = digest(path)
    write_json(folder / 'capacity-result.json', result)
    return result


def comparison_rows(results):
    """同时保留浮动损益、停止和未平状态，不把交易变少误报为风险更小。"""
    rows = [('| 项目 | 原始深度 | 保留50% | 保留20% |'), '| --- | ---: | ---: | ---: |']
    fields = [('发起周期', 'cycles', 'd'), ('已归零周期', 'closed', 'd'),
              ('进入补齐检查的周期', 'repair_check_cycles', 'd'),
              ('实际开仓补单/重报周期', 'repair_cycles', 'd'), ('未完成完整建仓的周期', 'incomplete_openings', 'd'),
              ('期末活跃组合', 'active', 'd'),
              ('已实现毛收益（元）', 'gross_yuan', ',.2f'),
              ('已发生手续费（元）', 'fees_yuan', ',.2f'),
              ('全额借款利息（元）', 'interest_yuan', ',.2f'),
              ('扣费扣息已实现净损益（元）', 'net_realized_yuan', ',.2f'),
              ('期末浮动损益（元）', 'unrealized_yuan', ',.2f'), ('含浮动损益净收益（元）', 'net_equity_yuan', ',.2f'),
              ('记录快照最大回撤（元）', 'max_recorded_drawdown_yuan', ',.2f'),
              ('最低可用资金（元）', 'minimum_available_yuan', ',.2f'),
              ('最高实际资金占用', 'maximum_utilization', '.2%'),
              ('最高假设压力占用', 'maximum_stress_utilization', '.2%'),
              ('资金风险退出触发次数', 'risk_exits', 'd'), ('资金不足快照数', 'margin_call_frames', 'd')]
    for title, key, formatting in fields:
        rows.append('| ' + title + ' | ' + ' | '.join(format(row[key], formatting) for row in results) + ' |')
    rows.append('| 执行提前停止 | ' + ' | '.join('是' if row['stopped'] else '否' for row in results) + ' |')
    rows.append('| 期末估值不可执行或陈旧 | ' + ' | '.join('是' if row['ending_stale'] else '否' for row in results) + ' |')
    return rows


def validate_comparison(output):
    """避免运行期间配置或原始数据变化，使三个情景失去可比性。"""
    reference = None
    keys = ('start', 'end', 'seed', 'capital_policy', 'strategy_policy', 'backtest_policy',
            'model', 'shared_fraction', 'max_bridge_gap_ms', 'exit_mode', 'binary_sha256', 'source_sha256')
    for name, percent in CASES:
        metadata = read_json(output / name / 'run-metadata.json')
        if metadata['state'] != 'completed_and_independently_checked' or metadata.get('depth_retained_percent', 100) != percent:
            raise ValueError(f'情景未验证或压力比例错误：{name}')
        signature = {key: metadata[key] for key in keys}
        # 压力转换核验模块只在启用压力时额外登记；其余源码必须一致。
        signature['source_sha256'] = {key: value for key, value in signature['source_sha256'].items()
                                      if key != 'tools/depth_stress.py'}
        signature['inputs'] = [(item['day'], item['instrument'], item['sha256']) for item in metadata['inputs']]
        if reference is not None and signature != reference:
            raise ValueError(f'场景的行情、策略、资金、撮合参数或引擎版本不同：{name}')
        reference = signature
        receipt = read_json(output / name / 'capacity-result.json')
        for filename, expected in receipt['evidence_sha256'].items():
            if digest(output / name / filename) != expected:
                raise ValueError(f'已核验情景证据被修改：{name}/{filename}')


def render_report(args, results):
    """简洁离线HTML与机器可读结果共同保存，所有数字来自已核验的真实输入回放。"""
    validate_comparison(args.output)
    title = f'持续低深度容量压力：{args.start}—{args.end}'
    notes = [
        '150万元全部借入，年息3%；开仓7、平仓−4；前五档；0.5ms，损失权重1，种子20261201。',
        '缩量在CSV适配器内进行，原始行情文件不变；前后盘口一致缩量，不额外叠加概率惩罚。',
        '每档手数向下取整，实际保留比例可能低于名义比例；零档移除，不补充原数据之外的第六档。',
        '零档移除会改变最佳可执行价格、加权价差和开平机会；缩量并非只影响成交手数。',
        '三场景分别从空账户开始；本轮测试持续低容量，不代表持仓后突然撤单、保证金上调或价格跳变已通过。',
        '空侧原价格仅作指示估值并标记不可执行；净值不是立即清算可得现金。回撤按已记录快照统计。',
        '前后盘口概率模型尚未实盘校准，固定种子只提供可复现情景；不同场景不会保证每笔订单使用相同抽样。',
        '最高假设压力占用仍来自既有±10%价格、时间价值×1.5、保证金参数×1.3估算，不是本轮实际注入的价格冲击。',
    ]
    rows = comparison_rows(results)
    markdown = [f'# {title}', '', *notes, '', *rows, '', '## 逐笔证据', '']
    markdown += [f'- [{name}：报告、开平事件及账户账单]({name}/report.html)' for name, _ in CASES]
    (args.output / 'report.md').write_text('\n'.join(markdown) + '\n', encoding='utf8')
    table = []
    for index, row in enumerate(rows):
        if index == 1:
            continue
        tag = 'th' if index == 0 else 'td'
        table.append('<tr>' + ''.join(f'<{tag}>{html.escape(cell.strip())}</{tag}>' for cell in row.strip('|').split('|')) + '</tr>')
    content = f'<h1>{html.escape(title)}</h1>'
    content += '<p>' + html.escape(notes[0]) + '</p><div class="table"><table>' + ''.join(table) + '</table></div>'
    content += '<ul>' + ''.join(f'<li>{html.escape(note)}</li>' for note in notes[1:]) + '</ul>'
    content += '<h2>开平事件与分场景报告</h2>' + ''.join(f'<p><a href="{name}/report.html">{name}：保留{percent}%深度</a></p>' for name, percent in CASES)
    page = '<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">'
    page += '<title>' + html.escape(title) + '</title><style>body{font:17px/1.7 system-ui;color:#14283e;background:#f5f7fa;max-width:1150px;margin:32px auto;padding:0 20px}.table{overflow:auto}table{border-collapse:collapse;width:100%;background:white}th,td{padding:10px 16px;border-bottom:1px solid #c5cdd5;text-align:right;white-space:nowrap}th:first-child,td:first-child{text-align:left}th{background:#14283e;color:white}li{margin:10px 0}a{color:#174d85}</style>' + content + '</html>'
    (args.output / 'report.html').write_text(page, encoding='utf8')
    write_json(args.output / 'comparison.json', results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data-root', type=Path)
    parser.add_argument('--refresh', action='store_true', help='只刷新已完成三场景的汇总，不重跑策略')
    parser.add_argument('--start', default='2026-05-11')
    parser.add_argument('--end', default='2026-06-05')
    parser.add_argument('--binary', type=Path, default=REPO / 'build/linux/option_arb_backtest')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    args.output = args.output.resolve()
    if args.refresh:
        plan = read_json(args.output / 'study.json')
        if plan['state'] != 'completed_and_independently_checked':
            parser.error('仅允许刷新已完成并核验的三场景报告')
        validate_comparison(args.output)
        args.start, args.end = plan['start'], plan['end']
        results = [collect_capacity_result(args.output / name, name, percent) for name, percent in CASES]
        render_report(args, results)
        print(f'REPORT {args.output / "report.html"}', flush=True)
        return
    if args.data_root is None:
        parser.error('运行压力回放必须指定--data-root')
    for key in ('data_root', 'binary'):
        setattr(args, key, getattr(args, key).resolve())
    if args.output.exists() and any(args.output.iterdir()):
        parser.error('输出目录必须为空；失败结果保留，不覆盖或静默跳过')
    args.output.mkdir(parents=True, exist_ok=True)
    plan = dict(state='running', start=args.start, end=args.end, cases=CASES,
                binary_sha256=digest(args.binary), completed=[])
    write_json(args.output / 'study.json', plan)
    try:
        results = []
        for name, percent in CASES:
            results.append(run_case(args, name, percent))
            plan['completed'].append(name)
            write_json(args.output / 'study.json', plan)
        render_report(args, results)
        plan['state'] = 'completed_and_independently_checked'
    except BaseException:
        plan['state'] = 'failed_or_unverified'
        raise
    finally:
        write_json(args.output / 'study.json', plan)


if __name__ == '__main__':
    main()
