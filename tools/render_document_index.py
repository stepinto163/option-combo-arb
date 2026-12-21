"""生成可检索文档导航；只读文档标题/参数，不读取行情或配置凭据。"""
import argparse
import html
import re
from pathlib import Path
from urllib.parse import quote

ROOT = Path(__file__).resolve().parents[1]
DOCS = ROOT / 'docs'
OUTPUTS = {'index.html', 'DOCUMENTS.md'}
# 重要入口人工说明用途与历史边界，其余报告从自己的参数表提取摘要。
NOTES = {
    'reports/2026-05-11-to-15-net-loss-diagnosis/report.html': '五日累计净亏损诊断：阈值1000元、59段、前十拆账；核对真实历史盘口，区分中间价、买卖盘口、费息及旧报价。仅已记录资金快照排名。',
    'investor-reports/system-architecture/架构说明.html': '投资人系统架构图：Linux独立交易核心、多通道、资金风控与远程终端；明确已验与生产待验范围，无外链。',
    'architecture/investor-system-architecture.md': '架构图下载、讲解词与内部实现依据；区分当前能力和托管部署目标。',
    'veighna-terminal.md': 'Windows桌面切换历史/易达公共测试，Linux原生柜台报撤开平、资金核对、SSH断连恢复及命令；私人实盘另验。',
    'reports/2026-05-11-to-15-historical-market-verified/report.html': '统一启动器历史周验收：205文件、38报5撤40成交、18次核对；5归零1未平，关键结果与旧入口一致。',
    'testing/historical-market.md': '历史行情/模拟执行接入统一启动器，配置与独立核验；不替代真实柜台验收。',
    'design/veighna-terminal-assessment.md': 'VeighNa源码fork、桌面定制、Linux核心管理接口、环境配置、资金口径与接入验收计划。',
    'design/strategy-management-gui.md': '外挂Web管理端的架构目标与命令语义，当前实现范围另见使用说明。',
    'management-gui.md': '本机工作台启动、历史回放、组合订单资金、暂停/恢复/撤单/退出与验收边界。',
    'testing/live-broker-reconciliation.md': '独立柜台快照、真实启动证明、自动公共执行命令与3报1撤2成交；CFFEX三腿及生产恢复未验。',
    'investor-reports/2025-drawdown-explanation/2025年极端行情与组合回撤说明.html': '投资人回撤补充：4月7日及10月13日，单组合开仓成本拆账、盘中/日末回撤、真实报价点及模拟退出；单文件内嵌图、无外链。',
    'reports/2025-drawdown-diagnosis/report.html': '两次约16万元回撤：全天期货图、三腿买卖盘/成交价与权益联动图（可缩放隐藏）、估值拆账、退出结果与证据边界。',
    'investor-reports/2025-rolling-opposite/2025年期货期权价差策略回测报告.html': '2025年231日投资人版：四段独立账户，动态开仓/锁定目标，IM2506单份；年化、夏普及116周期，无外链。',
    'reports/2025-IM2506-rolling-single-unit/report.html': 'IM2506仅将最多5份改为1份：42次全部归零，扣费扣息净25,068.10元；原多份停机与单份资金风险、周转对照。',
    'design/rolling-opposite-strategy.md': '滚动对边策略v1：两方向公式、P75历史目标、成本倒推门槛、逐笔锁定和风险边界。',
    'reports/rolling-opposite-cross-period/report.html': '各区间最新结果：IM2506已切换单份重跑净25,068.10元；其余仍为原配置。含资金周转、历史多份入口，不拼接连续账户。',
    'testing/rolling-opposite-study.md': '过去5日对边P75反推开仓门槛，每分钟滚动、逐笔锁定退出；配置、复现及边界。',
    'reports/2025-IM2512-rolling-opposite-study/report.html': '59日四组对照：动态已实现净14,480.21元，含期末浮亏净13,600.21元；22次完整周转，1组未平。含逐笔目标、资金周转及等待时间。',
    'testing/exit-schedule-study.md': 'IM2512三组退出规则、仅放宽每天重置、资金周转口径和运行核验命令。',
    'reports/2025-IM2512-scheduled-exit-study/report.html': '59日三组对照：原固定−4净−791.77元、分时强退净−28,706.20元、仅分时放宽净−4,863.13元；均归零，含资金占用及逐笔事件。',
    'reports/2025-IM2512-relaxed-exit-study/restored/report.html': '仅分时放宽、不定时强退；5周期归零，净−4,863.13元，最长约65日。每天从−0.5重新放宽。',
    'testing/opening-economics.md': '87笔开仓经济账单：持有到期的成本覆盖、资金与事前/事后口径、复现核验。',
    'reports/2025-2026-opening-economics/report.html': 'IM2512的19笔与IM2606的68笔；150万元/3%，逐笔权利金、保证金、到期费息与覆盖能力；不是短线交易剔除回测。',
    'testing/period-spread-analysis.md': '2026年20日150万元7/−4五档图：范围、事件归属、生成与真实数据核验命令。',
    'reports/2026-05-11-to-06-05-spread-range-1.5m-open7-exit4/report.html': '2026-05-11—06-05，20交易日、10个固定K；150万元/3%/五档/0.5ms/开7平−4原68周期事件，含三条价差K线/折线、单日全点与区间统计。',
    'architecture.md': '当前源码结构、行情通知路径、PortfolioEngine、ComboEngine与OrderLedger职责。',
    'manual-backtest.md': '手动修改配置、编译、启动回测、独立核验及生成报告的命令。',
    'capital-and-sizing.md': '保证金、权利金、账户权益、借款利息、压力占用和一次开多份。',
    'probability-execution.md': '前后盘口概率成交、延迟和损失权重；模型尚未实盘校准。',
    'market-data.md': 'Level-2能力、五档深度、250/500ms发布周期及行情门禁。',
    'p2-ctp.md': 'CTP只读接入、配置和连接核验；不代表真实报单链路验收。',
    'backtesting.md': '历史CSV回放、撮合假设与回测结果的适用边界。',
    'coding-guidelines.md': '命名、函数拆分、中文注释与代码审查规范。',
    'design/README.md': '设计总入口：阶段计划、核心架构和未定事项。',
    'design/01-state-machine.md': '组合从开仓、缺腿补齐到退出、恢复的状态转换。',
    'design/02-internal-contracts.md': '行情、订单意图、成交回报和账本的内部接口约定。',
    'design/03-acceptance-scenarios.md': '业务验收场景与阶段覆盖，不等同于全部实盘验证。',
    'design/sources/strategy-v0.2.md': '原始策略方案；后续深度、资金和退出规则变更应结合当前配置说明。',
    'testing/coverage.html': '可筛选测试矩阵，查询场景目的、已有检查和缺口。',
    'testing/year-spread-analysis.md': '全年图范围、固定K/份数、分钟统计、单日全点及生成/验收命令。',
    'testing/spread-range-analysis.md': 'IM2512固定K7400图的分位、等待时间、平稳性与事后变点方法。',
    'testing/entry-filter-study.md': '首5日观察及历史筛选规则、运行命令和对照实验限制。',
    'testing/2025-full-calendar.md': '2025全年243日五合约独立回测；不是连续换月账户。',
    'testing/2025-all-recorded.md': '较早的2025年41日零散数据回测，不是后来完整全年数据。',
    'testing/2025-volatile-periods.md': '2025年高波动行情选段、合约适配及验证方法。',
    'testing/depth-capacity-stress.md': '持续盘口深度缩减为50%/20%的压力测试。',
    'testing/tick-data-evaluation-2026-11-30.md': '原始IM2606/MO2606五档CSV的数据质量评估。',
    'investor-reports/README.md': '三份投资人简版的生成、外发范围与收益口径。',
    'task-memos/INDEX.md': '按任务和日期追溯改动、验证、已知问题及发布状态。',
    'reports/2025-full-year-spread-range/report.html': '2025-01-02—12-31，243日、5合约、40种固定K/份数；三条价差K线/折线、震荡区间、开平仓定位与精确时间提示。',
    'reports/2025-IM2512-spread-range/report.html': '2025-09-16—12-15，固定K7400，重点标注9月18日—10月21日持仓；双向价差、历史分位及事后变点。',
    'reports/2026-05-11-probability-10ms/price-comparison.html': '2026-05-11—05-15；实际期货/合成期货买卖报价及固定方向Line1/Line2。旧版买卖一图，不是20日五档7/−4方案图。',
    'reports/2026-05-11-probability-10ms/spread-interactive.html': '2026-05-11—05-15；按交易周期显示开仓/平仓方向、条件未满足点、报单/模拟成交/撤单。方向随持仓变化。',
    'reports/2025-full-calendar-1.5m-open7-exit4/report.html': '2025全年243日、5段独立账户汇总；150万元/3%/0.5ms/开7平−4，期末未平单列。',
    'reports/2025-full-calendar-1.5m-open7-exit4/loss-attribution.html': '2025各段已平损益、未平损益、费用和利息拆解；到期情景不是已实现利润。',
    'reports/2025-IM2512-entry-filter-study/report.html': '59日三组对照：原规则、仅观察5日、观察加历史筛选；用于比较等待时间和扣息净收益。',
    'reports/2026-05-11-to-06-05-spread-study-1.5m/report.html': '2026-05-11—06-05；六组固定参数、15日训练/5日留出及20日连续运行，7/−4候选最后一周未胜原规则。',
    'reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/report.html': '2026-05-11—06-05；150万元/3%/五档/0.5ms/开7平−4；68周期归零，扣费扣息26,467.76元，含资金与开平明细。',
    'reports/2026-05-11-to-06-05-depth5-1m-rate3/report.html': '2026-05-11—06-05；100万元/3%/五档/10ms，原分时平仓阈值；收益、资金及未平仓明细。',
    'reports/2026-05-11-to-06-05-depth5-1m-rate3-0.5ms/report.html': '2026-05-11—06-05；100万元/3%/五档/0.5ms，与10ms报告对照，保留原分时平仓阈值。',
    'reports/2026-05-11-to-06-05-depth-capacity-stress/report.html': '20日原始深度/50%/20%对照，检验持续低深度对成交、补腿及资金的影响。',
    'reports/2026-05-11-week/report.html': '2026-05-11—05-15早期下一快照撮合报告；已被概率模型替代，仅作历史追溯。',
    '../README.md': '项目总说明、当前阶段和常用运行入口。',
    '../AGENTS.md': '个人项目协作、外部资料边界、记录及发布约定。',
}
QUICK = [
    ('VeighNa终端与远程柜台', 'veighna-terminal.md'),
    ('大额回撤：原因与退出结果', 'reports/2025-drawdown-diagnosis/report.html'),
    ('2025年投资人报告：动态策略', 'investor-reports/2025-rolling-opposite/2025年期货期权价差策略回测报告.html'),
    ('IM2506：单份开仓对照', 'reports/2025-IM2506-rolling-single-unit/report.html'),
    ('滚动对边策略：跨区间验证', 'reports/rolling-opposite-cross-period/report.html'),
    ('滚动对边策略逻辑说明', 'design/rolling-opposite-strategy.md'),
    ('IM2512滚动对边目标与动态开仓对照', 'reports/2025-IM2512-rolling-opposite-study/report.html'),
    ('IM2512退出规则三组对照', 'reports/2025-IM2512-scheduled-exit-study/report.html'),
    ('2025／2026逐笔开仓经济账单', 'reports/2025-2026-opening-economics/report.html'),
    ('2026年20日150万元7/−4价差区间图', 'reports/2026-05-11-to-06-05-spread-range-1.5m-open7-exit4/report.html'),
    ('2025全年价差图', 'reports/2025-full-year-spread-range/report.html'),
    ('2026年5月11—15日双向价差图', 'reports/2026-05-11-probability-10ms/price-comparison.html'),
    ('2026年5月11—15日交易事件图', 'reports/2026-05-11-probability-10ms/spread-interactive.html'),
    ('2026年20日150万元7/−4收益报告', 'reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/report.html'),
    ('2025全年收益及交易汇总', 'reports/2025-full-calendar-1.5m-open7-exit4/report.html'),
    ('IM2512长持仓专题图', 'reports/2025-IM2512-spread-range/report.html'),
    ('手动配置、编译与运行', 'manual-backtest.md'),
]
SCENARIOS = {
    'rolling-opposite-cross-period': '滚动对边跨区间固定参数验证',
    '2025-IM2512-rolling-opposite-study': 'IM2512滚动对边动态开平实验',
    'dynamic': '每分钟更新开仓、逐笔锁定退出',
    '2025-IM2512-scheduled-exit-study': 'IM2512退出规则三组对照与强退组',
    '2025-IM2512-relaxed-exit-study': 'IM2512仅分时放宽、无定时强退',
    '2026-05-11-probability-10ms': '早期10ms概率回放',
    '2026-05-11-week': '早期下一快照回放（已替代）',
    '2026-05-11-capital-1m': '单日100万元资金实验',
    '2026-05-11-capital-validation-4m': '单日400万元资金验证',
    '2026-05-11-to-06-05-capital-1m': '20日100万元早期资金版',
    '2026-05-11-to-06-05-capital-4m': '20日400万元早期资金版',
    '2026-05-11-to-06-05-spread-only-1m': '20日100万元取消定时退出',
    '2026-05-11-to-06-05-spread-only-4m': '20日400万元取消定时退出',
    '2026-05-11-to-06-05-depth5-1m': '100万元五档早期利率情景',
    '2026-05-11-to-06-05-depth5-1m-rate3': '100万元／3%／10ms',
    '2026-05-11-to-06-05-depth5-1m-rate3-0.5ms': '100万元／3%／0.5ms',
    '2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4': '150万元／3%／0.5ms／开7平−4独立报告',
    '2026-05-11-to-06-05-spread-study-1.5m': '150万元参数比较',
    '2026-05-11-to-06-05-depth-capacity-stress': '持续深度压力实验',
    '2025-full-calendar-1.5m-open7-exit4': '全年243日独立合约段',
    '2025-all-recorded-1.5m-open7-exit4': '较早41日数据',
    '2025-volatile-periods-1.5m-open7-exit4': '波动行情选段',
    '2025-IM2512-entry-filter-study': 'IM2512入场筛选实验',
    'baseline': '原规则基线', 'warmup': '仅前5日观察', 'rolling': '前5日观察加历史筛选',
    'validation': '最后5日留出检验', 'full': '20日连续运行',
    'open7_exit4': '开7平−4候选', 'depth50': '深度50%', 'depth20': '深度20%',
    'april': '4月选段', 'september': '9月选段',
}


GROUPS = ['策略与架构', '操作与测试说明', '价差交互图', '2026回测与实验', '2025回测与实验', '投资人简版', '工作记录', '项目约定']


def text_head(path):
    # HTML正文含大曲线及Plotly，只读头部提取标题。
    with path.open(encoding='utf-8-sig') as stream:
        return stream.read(12000 if path.suffix == '.md' else 8192)


def title_for(path):
    text = text_head(path)
    pattern = r'^#\s+(.+)$' if path.suffix == '.md' else r'<title[^>]*>(.*?)</title>'
    found = re.search(pattern, text, re.M | re.S if path.suffix == '.html' else re.M)
    return html.unescape(found.group(1).strip()) if found else path.stem


def group_for(relative):
    if relative.startswith('../'):
        return '项目约定'
    if relative.startswith('task-memos/'):
        return '工作记录'
    if relative.startswith('investor-reports/'):
        return '投资人简版'
    if relative.startswith('reports/'):
        if any(word in relative for word in ('spread-range', 'spread-interactive.html', 'price-comparison.html')):
            return '价差交互图'
        return '2025回测与实验' if relative.startswith('reports/2025') else '2026回测与实验'
    if relative.startswith('testing/') or relative in ('manual-backtest.md', 'backtesting.md', 'p2-ctp.md', 'coding-guidelines.md'):
        return '操作与测试说明'
    return '策略与架构'


def description_for(relative, path):
    if relative in NOTES:
        return NOTES[relative]
    if relative.startswith('task-memos/'):
        return f'{path.stem}工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。'
    if relative.startswith('investor-reports/'):
        return '2026-05-11—06-05投资人简版；包含收益、年化、夏普及开平仓事件。情景见文件名。'
    source = path.with_suffix('.md') if path.suffix == '.html' else path
    if source.exists():
        text = text_head(source)
        selected = []
        for line in text.splitlines():
            if line.startswith('|') and any(key in line for key in ('实际输入', '开仓 / 补腿阈值', '到达延迟', '本金 / 借款金额', '年化基础融资率')):
                fields = [value.strip() for value in line.strip('|').split('|')]
                selected.append('：'.join(fields[:2]))
        if selected:
            return '；'.join(selected) + '。实验/情景以完整目录名区分。'
        paragraphs = [line.strip() for line in text.splitlines() if line.strip() and not line.startswith(('#', '|', '[', '```'))]
        if paragraphs:
            return re.sub(r'\*+', '', paragraphs[0])[:230]
    return '专题说明与证据入口，范围及假设以文档正文为准。'


def collect():
    files = sorted(path for path in DOCS.rglob('*') if path.is_file() and path.suffix in ('.md', '.html') and '_days' not in path.parts and path.relative_to(DOCS).as_posix() not in OUTPUTS)
    files += [ROOT / 'README.md', ROOT / 'AGENTS.md']
    entries = []
    for path in files:
        if path.suffix == '.md' and path.with_suffix('.html') in files:
            continue
        relative = path.relative_to(DOCS).as_posix() if path.is_relative_to(DOCS) else '../' + path.name
        links = [relative]
        if path.suffix == '.html' and path.with_suffix('.md') in files:
            links.append(relative[:-5] + '.md')
        title = title_for(path)
        if relative.startswith('reports/') and path.name in ('report.html', 'report.md'):
            labels = [SCENARIOS.get(part, part) for part in relative.split('/')[1:-1]]
            title += ' · ' + ' / '.join(labels)
        if relative.startswith('investor-reports/') and path.suffix == '.html':
            title += ' · ' + path.stem
        entries.append(dict(title=title, description=description_for(relative, path), group=group_for(relative), links=links))
    return entries


def markdown(entries):
    lines = ['# 文档导航', '', '更新日期：2026-12-13。覆盖docs下全部Markdown/HTML，以及项目README和协作约定；同内容HTML/Markdown合并列出。原始行情、JSON/CSV证据、配置和源码不作为阅读文档逐个列出。', '', '[可搜索的浏览器目录](index.html)', '', '## 常用入口', '']
    lines += [f'- [{title}]({quote(path, safe="/.-")})' for title, path in QUICK]
    lines += ['', '**时间范围提醒：** 2026旧版价差图是5月11—15日，20日收益报告是5月11—6月5日；旧图不是20日7/−4五档方案的配套全区间图，完整20日图已另列常用入口。2025全年图按五合约分段，不是单合约全年连续曲线。', '', '主HTML可离线打开；全年图的单日全点需要同目录_days。GitHub通常展示HTML源码，请下载后用浏览器打开。历史报告保留旧配置，不代表当前默认值。', '']
    for group in GROUPS:
        lines += ['## ' + group, '', '| 文档入口 | 用途与范围 | 路径/情景 |', '| --- | --- | --- |']
        for item in entries:
            if item['group'] != group:
                continue
            links = ' / '.join(f'[{"HTML" if path.endswith(".html") else "Markdown"}]({quote(path, safe="/.-")})' for path in item['links'])
            values = [item['title'] + ' · ' + links, item['description'], '<br>'.join(item['links'])]
            lines.append('| ' + ' | '.join(value.replace('|', '\\|').replace('\n', ' ') for value in values) + ' |')
        lines.append('')
    lines += ['## 维护', '', '新增或移动文档后，在项目根目录运行`python tools/render_document_index.py`；运行`python tools/render_document_index.py --check`检查导航是否过期、是否遗漏文档。重要入口说明在生成器中维护，其他报告从自身标题及参数表提取。', '']
    return '\n'.join(lines)


def webpage(entries):
    esc = html.escape
    quick = ''.join(f'<a href="{quote(path, safe="/.-")}">{esc(title)}</a>' for title, path in QUICK)
    sections = []
    for group in GROUPS:
        cards = []
        for item in entries:
            if item['group'] != group:
                continue
            links = ' · '.join(f'<a href="{quote(path, safe="/.-")}">{"打开HTML" if path.endswith(".html") else "阅读Markdown"}</a>' for path in item['links'])
            cards.append(f'<article><h3>{esc(item["title"])}</h3><p>{esc(item["description"])}</p><div>{links}</div><details><summary>路径 / 实验情景</summary><p class="path">{esc(" / ".join(item["links"]))}</p></details><span class="searchpath" hidden>{esc(" ".join(item["links"]))}</span></article>')
        sections.append(f'<section data-group="{esc(group)}"><h2>{esc(group)}</h2><div class="grid">{"".join(cards)}</div></section>')
    template = ROOT / 'tools/document_index_template.html'
    return template.read_text(encoding='utf8').replace('__QUICK__', quick).replace('__COUNT__', str(len(entries))).replace('__OPTIONS__', ''.join(f'<option>{esc(group)}</option>' for group in GROUPS)).replace('__SECTIONS__', '\n'.join(sections))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    entries = collect()
    outputs = {'DOCUMENTS.md': markdown(entries), 'index.html': webpage(entries)}
    for name, content in outputs.items():
        path = DOCS / name
        if args.check:
            if not path.exists() or path.read_text(encoding='utf8') != content:
                raise SystemExit(f'文档目录已过期：{name}')
        else:
            path.write_text(content, encoding='utf8')
    print(f'OK entries={len(entries)} linked_documents={sum(len(item["links"]) for item in entries)}')


if __name__ == '__main__':
    main()
