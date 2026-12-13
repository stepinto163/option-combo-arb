# 文档导航

更新日期：2026-12-13。覆盖docs下全部Markdown/HTML，以及项目README和协作约定；同内容HTML/Markdown合并列出。原始行情、JSON/CSV证据、配置和源码不作为阅读文档逐个列出。

[可搜索的浏览器目录](index.html)

## 常用入口

- [IM2512滚动对边目标与动态开仓对照](reports/2025-IM2512-rolling-opposite-study/report.html)
- [IM2512退出规则三组对照](reports/2025-IM2512-scheduled-exit-study/report.html)
- [2025／2026逐笔开仓经济账单](reports/2025-2026-opening-economics/report.html)
- [2026年20日150万元7/−4价差区间图](reports/2026-05-11-to-06-05-spread-range-1.5m-open7-exit4/report.html)
- [2025全年价差图](reports/2025-full-year-spread-range/report.html)
- [2026年5月11—15日双向价差图](reports/2026-05-11-probability-10ms/price-comparison.html)
- [2026年5月11—15日交易事件图](reports/2026-05-11-probability-10ms/spread-interactive.html)
- [2026年20日150万元7/−4收益报告](reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/report.html)
- [2025全年收益及交易汇总](reports/2025-full-calendar-1.5m-open7-exit4/report.html)
- [IM2512长持仓专题图](reports/2025-IM2512-spread-range/report.html)
- [手动配置、编译与运行](manual-backtest.md)

**时间范围提醒：** 2026旧版价差图是5月11—15日，20日收益报告是5月11—6月5日；旧图不是20日7/−4五档方案的配套全区间图，完整20日图已另列常用入口。2025全年图按五合约分段，不是单合约全年连续曲线。

主HTML可离线打开；全年图的单日全点需要同目录_days。GitHub通常展示HTML源码，请下载后用浏览器打开。历史报告保留旧配置，不代表当前默认值。

## 策略与架构

| 文档入口 | 用途与范围 | 路径/情景 |
| --- | --- | --- |
| 期权组合套利系统架构与源码导读 · [Markdown](architecture.md) | 当前源码结构、行情通知路径、PortfolioEngine、ComboEngine与OrderLedger职责。 | architecture.md |
| 资金、融资成本与增仓方式 · [Markdown](capital-and-sizing.md) | 保证金、权利金、账户权益、借款利息、压力占用和一次开多份。 | capital-and-sizing.md |
| 组合交易状态转换 · [Markdown](design/01-state-machine.md) | 组合从开仓、缺腿补齐到退出、恢复的状态转换。 | design/01-state-machine.md |
| 最小内部接口契约 · [Markdown](design/02-internal-contracts.md) | 行情、订单意图、成交回报和账本的内部接口约定。 | design/02-internal-contracts.md |
| 原型场景验收表 · [Markdown](design/03-acceptance-scenarios.md) | 业务验收场景与阶段覆盖，不等同于全部实盘验证。 | design/03-acceptance-scenarios.md |
| 期权组合套利原型设计草案 · [Markdown](design/README.md) | 设计总入口：阶段计划、核心架构和未定事项。 | design/README.md |
| 期权组合套利 · 策略具体方案 · [Markdown](design/sources/strategy-v0.2.md) | 原始策略方案；后续深度、资金和退出规则变更应结合当前配置说明。 | design/sources/strategy-v0.2.md |
| 高频Level-2行情输入契约 · [Markdown](market-data.md) | Level-2能力、五档深度、250/500ms发布周期及行情门禁。 | market-data.md |
| 前后盘口条件下的概率成交模型 · [Markdown](probability-execution.md) | 前后盘口概率成交、延迟和损失权重；模型尚未实盘校准。 | probability-execution.md |

## 操作与测试说明

| 文档入口 | 用途与范围 | 路径/情景 |
| --- | --- | --- |
| 历史CSV周回测 · [Markdown](backtesting.md) | 历史CSV回放、撮合假设与回测结果的适用边界。 | backtesting.md |
| 编码与注释规范 · [Markdown](coding-guidelines.md) | 命名、函数拆分、中文注释与代码审查规范。 | coding-guidelines.md |
| 策略修改、编译、启动与报告操作手册 · [Markdown](manual-backtest.md) | 手动修改配置、编译、启动回测、独立核验及生成报告的命令。 | manual-backtest.md |
| P2：CTP接入首个增量 · [Markdown](p2-ctp.md) | CTP只读接入、配置和连接核验；不代表真实报单链路验收。 | p2-ctp.md |
| 2025年全部已录制行情回测 · [Markdown](testing/2025-all-recorded.md) | 较早的2025年41日零散数据回测，不是后来完整全年数据。 | testing/2025-all-recorded.md |
| 2025全年日历数据回测 · [Markdown](testing/2025-full-calendar.md) | 2025全年243日五合约独立回测；不是连续换月账户。 | testing/2025-full-calendar.md |
| 2025年波动行情回测 · [Markdown](testing/2025-volatile-periods.md) | 2025年高波动行情选段、合约适配及验证方法。 | testing/2025-volatile-periods.md |
| 期权组合套利 · 测试覆盖矩阵 · [HTML](testing/coverage.html) | 可筛选测试矩阵，查询场景目的、已有检查和缺口。 | testing/coverage.html |
| 持续低深度容量压力 · [Markdown](testing/depth-capacity-stress.md) | 持续盘口深度缩减为50%/20%的压力测试。 | testing/depth-capacity-stress.md |
| IM2512 入场筛选对照实验 · [Markdown](testing/entry-filter-study.md) | 首5日观察及历史筛选规则、运行命令和对照实验限制。 | testing/entry-filter-study.md |
| IM2512退出规则与资金周转对照 · [Markdown](testing/exit-schedule-study.md) | IM2512三组退出规则、仅放宽每天重置、资金周转口径和运行核验命令。 | testing/exit-schedule-study.md |
| 两段回测的开仓经济账单 · [Markdown](testing/opening-economics.md) | 87笔开仓经济账单：持有到期的成本覆盖、资金与事前/事后口径、复现核验。 | testing/opening-economics.md |
| 2026年20日150万元7/−4价差区间图 · [Markdown](testing/period-spread-analysis.md) | 2026年20日150万元7/−4五档图：范围、事件归属、生成与真实数据核验命令。 | testing/period-spread-analysis.md |
| IM2512滚动对边目标实验 · [Markdown](testing/rolling-opposite-study.md) | 过去5日对边P75反推开仓门槛，每分钟滚动、逐笔锁定退出；配置、复现及边界。 | testing/rolling-opposite-study.md |
| 价差K线与开平仓标记 · [Markdown](testing/spread-candles.md) | 两份原观察图默认改为价差K线，仍可从图头切回“中位数折线”： | testing/spread-candles.md |
| Line3价差中轴与交易方向 · [Markdown](testing/spread-midpoint.md) | 两份观察图已在原入口增加Line3： | testing/spread-midpoint.md |
| 固定执行价的双向价差与震荡区间分析 · [Markdown](testing/spread-range-analysis.md) | IM2512固定K7400图的分位、等待时间、平稳性与事后变点方法。 | testing/spread-range-analysis.md |
| IM2606 / MO2606 历史盘口数据评估 · [Markdown](testing/tick-data-evaluation-2026-11-30.md) | 原始IM2606/MO2606五档CSV的数据质量评估。 | testing/tick-data-evaluation-2026-11-30.md |
| 2025全年双向价差交互图 · [Markdown](testing/year-spread-analysis.md) | 全年图范围、固定K/份数、分钟统计、单日全点及生成/验收命令。 | testing/year-spread-analysis.md |

## 价差交互图

| 文档入口 | 用途与范围 | 路径/情景 |
| --- | --- | --- |
| 2025全年双向价差区间分析 · 2025-full-year-spread-range · [HTML](reports/2025-full-year-spread-range/report.html) | 2025-01-02—12-31，243日、5合约、40种固定K/份数；三条价差K线/折线、震荡区间、开平仓定位与精确时间提示。 | reports/2025-full-year-spread-range/report.html |
| IM价差区间分析 · 2025-IM2512-spread-range · [HTML](reports/2025-IM2512-spread-range/report.html) | 2025-09-16—12-15，固定K7400，重点标注9月18日—10月21日持仓；双向价差、历史分位及事后变点。 | reports/2025-IM2512-spread-range/report.html |
| 实际期货与合成期货 · 双向价差 · [HTML](reports/2026-05-11-probability-10ms/price-comparison.html) | 2026-05-11—05-15；实际期货/合成期货买卖报价及固定方向Line1/Line2。旧版买卖一图，不是20日五档7/−4方案图。 | reports/2026-05-11-probability-10ms/price-comparison.html |
| 套利价差 · 逐点查看器 · [HTML](reports/2026-05-11-probability-10ms/spread-interactive.html) | 2026-05-11—05-15；按交易周期显示开仓/平仓方向、条件未满足点、报单/模拟成交/撤单。方向随持仓变化。 | reports/2026-05-11-probability-10ms/spread-interactive.html |
| 2026-05-11—2026-06-05 双向价差区间分析 · 2026-05-11-to-06-05-spread-range-1.5m-open7-exit4 · [HTML](reports/2026-05-11-to-06-05-spread-range-1.5m-open7-exit4/report.html) | 2026-05-11—06-05，20交易日、10个固定K；150万元/3%/五档/0.5ms/开7平−4原68周期事件，含三条价差K线/折线、单日全点与区间统计。 | reports/2026-05-11-to-06-05-spread-range-1.5m-open7-exit4/report.html |

## 2026回测与实验

| 文档入口 | 用途与范围 | 路径/情景 |
| --- | --- | --- |
| IM2606/MO2606 周回测：2026-05-11—2026-05-15 · 单日100万元资金实验 · [HTML](reports/2026-05-11-capital-1m/report.html) / [Markdown](reports/2026-05-11-capital-1m/report.md) | 实际输入：205 文件 / 4,609,652 行 / 5 日；到达延迟 / 损失权重 / 随机种子：10ms / 1.0 / 20261201；本金 / 借款金额：¥1,000,000.00 / ¥1,000,000.00；年化基础融资率 / 加点：1.3231% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-capital-1m/report.html<br>reports/2026-05-11-capital-1m/report.md |
| IM2606/MO2606 周回测：2026-05-11—2026-05-15 · 单日400万元资金验证 · [HTML](reports/2026-05-11-capital-validation-4m/report.html) / [Markdown](reports/2026-05-11-capital-validation-4m/report.md) | 实际输入：205 文件 / 4,609,652 行 / 5 日；到达延迟 / 损失权重 / 随机种子：10ms / 1.0 / 20261201；本金 / 借款金额：¥4,000,000.00 / ¥4,000,000.00；年化基础融资率 / 加点：1.3231% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-capital-validation-4m/report.html<br>reports/2026-05-11-capital-validation-4m/report.md |
| IM2606/MO2606 周回测：2026-05-11—2026-05-15 · 早期10ms概率回放 · [HTML](reports/2026-05-11-probability-10ms/report.html) / [Markdown](reports/2026-05-11-probability-10ms/report.md) | 实际输入：205 文件 / 4,609,652 行 / 5 日；到达延迟 / 损失权重 / 随机种子：10ms / 1.0 / 20261201。实验/情景以完整目录名区分。 | reports/2026-05-11-probability-10ms/report.html<br>reports/2026-05-11-probability-10ms/report.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 20日100万元早期资金版 · [HTML](reports/2026-05-11-to-06-05-capital-1m/report.html) / [Markdown](reports/2026-05-11-to-06-05-capital-1m/report.md) | 实际输入：820 文件 / 19,625,500 行 / 20 日；到达延迟 / 损失权重 / 随机种子：10ms / 1.0 / 20261201；本金 / 借款金额：¥1,000,000.00 / ¥1,000,000.00；年化基础融资率 / 加点：1.3231% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-capital-1m/report.html<br>reports/2026-05-11-to-06-05-capital-1m/report.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 20日400万元早期资金版 · [HTML](reports/2026-05-11-to-06-05-capital-4m/report.html) / [Markdown](reports/2026-05-11-to-06-05-capital-4m/report.md) | 实际输入：820 文件 / 19,625,500 行 / 20 日；到达延迟 / 损失权重 / 随机种子：10ms / 1.0 / 20261201；本金 / 借款金额：¥4,000,000.00 / ¥4,000,000.00；年化基础融资率 / 加点：1.3231% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-capital-4m/report.html<br>reports/2026-05-11-to-06-05-capital-4m/report.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 持续深度压力实验 / 原规则基线 · [HTML](reports/2026-05-11-to-06-05-depth-capacity-stress/baseline/report.html) / [Markdown](reports/2026-05-11-to-06-05-depth-capacity-stress/baseline/report.md) | 实际输入：820 文件 / 19,625,500 行 / 20 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-depth-capacity-stress/baseline/report.html<br>reports/2026-05-11-to-06-05-depth-capacity-stress/baseline/report.md |
| 容量压力情景（保留20%深度）—IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 持续深度压力实验 / 深度20% · [HTML](reports/2026-05-11-to-06-05-depth-capacity-stress/depth20/report.html) / [Markdown](reports/2026-05-11-to-06-05-depth-capacity-stress/depth20/report.md) | 实际输入：820 文件 / 19,625,500 行 / 20 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-depth-capacity-stress/depth20/report.html<br>reports/2026-05-11-to-06-05-depth-capacity-stress/depth20/report.md |
| 容量压力情景（保留50%深度）—IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 持续深度压力实验 / 深度50% · [HTML](reports/2026-05-11-to-06-05-depth-capacity-stress/depth50/report.html) / [Markdown](reports/2026-05-11-to-06-05-depth-capacity-stress/depth50/report.md) | 实际输入：820 文件 / 19,625,500 行 / 20 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-depth-capacity-stress/depth50/report.html<br>reports/2026-05-11-to-06-05-depth-capacity-stress/depth50/report.md |
| 持续低深度容量压力：2026-05-11—2026-06-05 · 持续深度压力实验 · [HTML](reports/2026-05-11-to-06-05-depth-capacity-stress/report.html) / [Markdown](reports/2026-05-11-to-06-05-depth-capacity-stress/report.md) | 20日原始深度/50%/20%对照，检验持续低深度对成交、补腿及资金的影响。 | reports/2026-05-11-to-06-05-depth-capacity-stress/report.html<br>reports/2026-05-11-to-06-05-depth-capacity-stress/report.md |
| 7/−4候选参数独立报告 · [Markdown](reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/README.md) | 这是2026-05-11至06-05连续20个交易日的独立完整报告，与此前100万元报告采用同一报告模板，包含账户/保证金、收益率/年化/夏普、逐周期开平仓和逐腿成交等明细。 | reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/README.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 150万元／3%／0.5ms／开7平−4独立报告 · [HTML](reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/report.html) / [Markdown](reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/report.md) | 2026-05-11—06-05；150万元/3%/五档/0.5ms/开7平−4；68周期归零，扣费扣息26,467.76元，含资金与开平明细。 | reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/report.html<br>reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/report.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 100万元五档早期利率情景 · [HTML](reports/2026-05-11-to-06-05-depth5-1m/report.html) / [Markdown](reports/2026-05-11-to-06-05-depth5-1m/report.md) | 实际输入：820 文件 / 19,625,500 行 / 20 日；开仓 / 补腿阈值（点）：5.0 / 3.0；到达延迟 / 损失权重 / 随机种子：10ms / 1.0 / 20261201；本金 / 借款金额：¥1,000,000.00 / ¥1,000,000.00；年化基础融资率 / 加点：1.3231% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-depth5-1m/report.html<br>reports/2026-05-11-to-06-05-depth5-1m/report.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 100万元／3%／10ms · [HTML](reports/2026-05-11-to-06-05-depth5-1m-rate3/report.html) / [Markdown](reports/2026-05-11-to-06-05-depth5-1m-rate3/report.md) | 2026-05-11—06-05；100万元/3%/五档/10ms，原分时平仓阈值；收益、资金及未平仓明细。 | reports/2026-05-11-to-06-05-depth5-1m-rate3/report.html<br>reports/2026-05-11-to-06-05-depth5-1m-rate3/report.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 100万元／3%／0.5ms · [HTML](reports/2026-05-11-to-06-05-depth5-1m-rate3-0.5ms/report.html) / [Markdown](reports/2026-05-11-to-06-05-depth5-1m-rate3-0.5ms/report.md) | 2026-05-11—06-05；100万元/3%/五档/0.5ms，与10ms报告对照，保留原分时平仓阈值。 | reports/2026-05-11-to-06-05-depth5-1m-rate3-0.5ms/report.html<br>reports/2026-05-11-to-06-05-depth5-1m-rate3-0.5ms/report.md |
| 10ms与0.5ms延迟对照 · [Markdown](reports/2026-05-11-to-06-05-latency-comparison.md) | 区间：2026-05-11至06-05，820个文件、19,625,500行、20交易日。100万元全部借入、年利率3%、五档、权重1、种子20261201；取消定时退出，保留分时价差及资金风险退出。两份输入哈希与上述策略参数逐项一致。 | reports/2026-05-11-to-06-05-latency-comparison.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 20日100万元取消定时退出 · [HTML](reports/2026-05-11-to-06-05-spread-only-1m/report.html) / [Markdown](reports/2026-05-11-to-06-05-spread-only-1m/report.md) | 实际输入：820 文件 / 19,625,500 行 / 20 日；到达延迟 / 损失权重 / 随机种子：10ms / 1.0 / 20261201；本金 / 借款金额：¥1,000,000.00 / ¥1,000,000.00；年化基础融资率 / 加点：1.3231% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-spread-only-1m/report.html<br>reports/2026-05-11-to-06-05-spread-only-1m/report.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 20日400万元取消定时退出 · [HTML](reports/2026-05-11-to-06-05-spread-only-4m/report.html) / [Markdown](reports/2026-05-11-to-06-05-spread-only-4m/report.md) | 实际输入：820 文件 / 19,625,500 行 / 20 日；到达延迟 / 损失权重 / 随机种子：10ms / 1.0 / 20261201；本金 / 借款金额：¥4,000,000.00 / ¥4,000,000.00；年化基础融资率 / 加点：1.3231% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-spread-only-4m/report.html<br>reports/2026-05-11-to-06-05-spread-only-4m/report.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 150万元参数比较 / 20日连续运行 / 原规则基线 · [HTML](reports/2026-05-11-to-06-05-spread-study-1.5m/full/baseline/report.html) / [Markdown](reports/2026-05-11-to-06-05-spread-study-1.5m/full/baseline/report.md) | 实际输入：820 文件 / 19,625,500 行 / 20 日；开仓 / 补腿阈值（点）：5.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-spread-study-1.5m/full/baseline/report.html<br>reports/2026-05-11-to-06-05-spread-study-1.5m/full/baseline/report.md |
| IM2606/MO2606 区间回测：2026-05-11—2026-06-05 · 150万元参数比较 / 20日连续运行 / 开7平−4候选 · [HTML](reports/2026-05-11-to-06-05-spread-study-1.5m/full/open7_exit4/report.html) / [Markdown](reports/2026-05-11-to-06-05-spread-study-1.5m/full/open7_exit4/report.md) | 实际输入：820 文件 / 19,625,500 行 / 20 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-spread-study-1.5m/full/open7_exit4/report.html<br>reports/2026-05-11-to-06-05-spread-study-1.5m/full/open7_exit4/report.md |
| 150万元固定点差比较 · 150万元参数比较 · [HTML](reports/2026-05-11-to-06-05-spread-study-1.5m/report.html) / [Markdown](reports/2026-05-11-to-06-05-spread-study-1.5m/report.md) | 2026-05-11—06-05；六组固定参数、15日训练/5日留出及20日连续运行，7/−4候选最后一周未胜原规则。 | reports/2026-05-11-to-06-05-spread-study-1.5m/report.html<br>reports/2026-05-11-to-06-05-spread-study-1.5m/report.md |
| IM2606/MO2606 区间回测：2026-06-01—2026-06-05 · 150万元参数比较 / 最后5日留出检验 / 原规则基线 · [HTML](reports/2026-05-11-to-06-05-spread-study-1.5m/validation/baseline/report.html) / [Markdown](reports/2026-05-11-to-06-05-spread-study-1.5m/validation/baseline/report.md) | 实际输入：205 文件 / 4,811,066 行 / 5 日；开仓 / 补腿阈值（点）：5.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-spread-study-1.5m/validation/baseline/report.html<br>reports/2026-05-11-to-06-05-spread-study-1.5m/validation/baseline/report.md |
| IM2606/MO2606 区间回测：2026-06-01—2026-06-05 · 150万元参数比较 / 最后5日留出检验 / 开7平−4候选 · [HTML](reports/2026-05-11-to-06-05-spread-study-1.5m/validation/open7_exit4/report.html) / [Markdown](reports/2026-05-11-to-06-05-spread-study-1.5m/validation/open7_exit4/report.md) | 实际输入：205 文件 / 4,811,066 行 / 5 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2026-05-11-to-06-05-spread-study-1.5m/validation/open7_exit4/report.html<br>reports/2026-05-11-to-06-05-spread-study-1.5m/validation/open7_exit4/report.md |
| IM2606/MO2606 周回测：2026-05-11—2026-05-15 · 早期下一快照回放（已替代） · [HTML](reports/2026-05-11-week/report.html) / [Markdown](reports/2026-05-11-week/report.md) | 2026-05-11—05-15早期下一快照撮合报告；已被概率模型替代，仅作历史追溯。 | reports/2026-05-11-week/report.html<br>reports/2026-05-11-week/report.md |

## 2025回测与实验

| 文档入口 | 用途与范围 | 路径/情景 |
| --- | --- | --- |
| 开仓经济账单 · 150万元 / 年息3% · 2025-2026-opening-economics · [HTML](reports/2025-2026-opening-economics/report.html) / [Markdown](reports/2025-2026-opening-economics/report.md) | IM2512的19笔与IM2606的68笔；150万元/3%，逐笔权利金、保证金、到期费息与覆盖能力；不是短线交易剔除回测。 | reports/2025-2026-opening-economics/report.html<br>reports/2025-2026-opening-economics/report.md |
| IM2506/MO2506 区间回测：2025-04-01—2025-04-15 · 较早41日数据 / 20250401-20250415 · [HTML](reports/2025-all-recorded-1.5m-open7-exit4/20250401-20250415/report.html) / [Markdown](reports/2025-all-recorded-1.5m-open7-exit4/20250401-20250415/report.md) | 实际输入：530 文件 / 6,595,324 行 / 10 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-all-recorded-1.5m-open7-exit4/20250401-20250415/report.html<br>reports/2025-all-recorded-1.5m-open7-exit4/20250401-20250415/report.md |
| IM2509/MO2509 区间回测：2025-06-23—2025-07-07 · 较早41日数据 / 20250623-20250707 · [HTML](reports/2025-all-recorded-1.5m-open7-exit4/20250623-20250707/report.html) / [Markdown](reports/2025-all-recorded-1.5m-open7-exit4/20250623-20250707/report.md) | 实际输入：451 文件 / 5,993,899 行 / 11 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-all-recorded-1.5m-open7-exit4/20250623-20250707/report.html<br>reports/2025-all-recorded-1.5m-open7-exit4/20250623-20250707/report.md |
| IM2509/MO2509 区间回测：2025-08-25—2025-09-08 · 较早41日数据 / 20250825-20250908 · [HTML](reports/2025-all-recorded-1.5m-open7-exit4/20250825-20250908/report.html) / [Markdown](reports/2025-all-recorded-1.5m-open7-exit4/20250825-20250908/report.md) | 实际输入：451 文件 / 10,549,482 行 / 11 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-all-recorded-1.5m-open7-exit4/20250825-20250908/report.html<br>reports/2025-all-recorded-1.5m-open7-exit4/20250825-20250908/report.md |
| IM2512/MO2512 区间回测：2025-09-29—2025-10-17 · 较早41日数据 / 20250929-20251017 · [HTML](reports/2025-all-recorded-1.5m-open7-exit4/20250929-20251017/report.html) / [Markdown](reports/2025-all-recorded-1.5m-open7-exit4/20250929-20251017/report.md) | 实际输入：369 文件 / 5,454,332 行 / 9 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-all-recorded-1.5m-open7-exit4/20250929-20251017/report.html<br>reports/2025-all-recorded-1.5m-open7-exit4/20250929-20251017/report.md |
| 2025年全部已录制行情回测 · 较早41日数据 · [HTML](reports/2025-all-recorded-1.5m-open7-exit4/report.html) / [Markdown](reports/2025-all-recorded-1.5m-open7-exit4/report.md) | 覆盖4段、41个交易日，已读取28,593,037行行情。数据并非2025全年；区间之间缺少行情，各段独立以150万元空账户启动，段内连续持仓。 | reports/2025-all-recorded-1.5m-open7-exit4/report.html<br>reports/2025-all-recorded-1.5m-open7-exit4/report.md |
| IM2503/MO2503 区间回测：2025-01-02—2025-03-19 · 全年243日独立合约段 / IM2503 · [HTML](reports/2025-full-calendar-1.5m-open7-exit4/IM2503/report.html) / [Markdown](reports/2025-full-calendar-1.5m-open7-exit4/IM2503/report.md) | 实际输入：2989 文件 / 44,205,355 行 / 49 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-full-calendar-1.5m-open7-exit4/IM2503/report.html<br>reports/2025-full-calendar-1.5m-open7-exit4/IM2503/report.md |
| IM2506/MO2506 区间回测：2025-03-20—2025-06-18 · 全年243日独立合约段 / IM2506 · [HTML](reports/2025-full-calendar-1.5m-open7-exit4/IM2506/report.html) / [Markdown](reports/2025-full-calendar-1.5m-open7-exit4/IM2506/report.md) | 实际输入：3660 文件 / 49,841,899 行 / 60 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-full-calendar-1.5m-open7-exit4/IM2506/report.html<br>reports/2025-full-calendar-1.5m-open7-exit4/IM2506/report.md |
| IM2509/MO2509 区间回测：2025-06-19—2025-09-15 · 全年243日独立合约段 / IM2509 · [HTML](reports/2025-full-calendar-1.5m-open7-exit4/IM2509/report.html) / [Markdown](reports/2025-full-calendar-1.5m-open7-exit4/IM2509/report.md) | 实际输入：3843 文件 / 54,618,703 行 / 63 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201。实验/情景以完整目录名区分。 | reports/2025-full-calendar-1.5m-open7-exit4/IM2509/report.html<br>reports/2025-full-calendar-1.5m-open7-exit4/IM2509/report.md |
| IM2512/MO2512 区间回测：2025-09-16—2025-12-15 · 全年243日独立合约段 / IM2512 · [HTML](reports/2025-full-calendar-1.5m-open7-exit4/IM2512/report.html) / [Markdown](reports/2025-full-calendar-1.5m-open7-exit4/IM2512/report.md) | 实际输入：3599 文件 / 52,228,158 行 / 59 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-full-calendar-1.5m-open7-exit4/IM2512/report.html<br>reports/2025-full-calendar-1.5m-open7-exit4/IM2512/report.md |
| IM2603/MO2603 区间回测：2025-12-16—2025-12-31 · 全年243日独立合约段 / IM2603 · [HTML](reports/2025-full-calendar-1.5m-open7-exit4/IM2603/report.html) / [Markdown](reports/2025-full-calendar-1.5m-open7-exit4/IM2603/report.md) | 实际输入：732 文件 / 6,084,425 行 / 12 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-full-calendar-1.5m-open7-exit4/IM2603/report.html<br>reports/2025-full-calendar-1.5m-open7-exit4/IM2603/report.md |
| 损益来源与到期条件测算 · [HTML](reports/2025-full-calendar-1.5m-open7-exit4/loss-attribution.html) | 2025各段已平损益、未平损益、费用和利息拆解；到期情景不是已实现利润。 | reports/2025-full-calendar-1.5m-open7-exit4/loss-attribution.html |
| 2025年全部已录制行情回测 · 全年243日独立合约段 · [HTML](reports/2025-full-calendar-1.5m-open7-exit4/report.html) / [Markdown](reports/2025-full-calendar-1.5m-open7-exit4/report.md) | 2025全年243日、5段独立账户汇总；150万元/3%/0.5ms/开7平−4，期末未平单列。 | reports/2025-full-calendar-1.5m-open7-exit4/report.html<br>reports/2025-full-calendar-1.5m-open7-exit4/report.md |
| IM2512/MO2512 区间回测：2025-09-16—2025-12-15 · IM2512入场筛选实验 / 原规则基线 · [HTML](reports/2025-IM2512-entry-filter-study/baseline/report.html) / [Markdown](reports/2025-IM2512-entry-filter-study/baseline/report.md) | 实际输入：3599 文件 / 52,228,158 行 / 59 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-IM2512-entry-filter-study/baseline/report.html<br>reports/2025-IM2512-entry-filter-study/baseline/report.md |
| IM2512入场筛选对照 · IM2512入场筛选实验 · [HTML](reports/2025-IM2512-entry-filter-study/report.html) / [Markdown](reports/2025-IM2512-entry-filter-study/report.md) | 59日三组对照：原规则、仅观察5日、观察加历史筛选；用于比较等待时间和扣息净收益。 | reports/2025-IM2512-entry-filter-study/report.html<br>reports/2025-IM2512-entry-filter-study/report.md |
| IM2512/MO2512 区间回测：2025-09-16—2025-12-15 · IM2512入场筛选实验 / 前5日观察加历史筛选 · [HTML](reports/2025-IM2512-entry-filter-study/rolling/report.html) / [Markdown](reports/2025-IM2512-entry-filter-study/rolling/report.md) | 实际输入：3599 文件 / 52,228,158 行 / 59 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-IM2512-entry-filter-study/rolling/report.html<br>reports/2025-IM2512-entry-filter-study/rolling/report.md |
| IM2512/MO2512 区间回测：2025-09-16—2025-12-15 · IM2512入场筛选实验 / 仅前5日观察 · [HTML](reports/2025-IM2512-entry-filter-study/warmup/report.html) / [Markdown](reports/2025-IM2512-entry-filter-study/warmup/report.md) | 实际输入：3599 文件 / 52,228,158 行 / 59 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-IM2512-entry-filter-study/warmup/report.html<br>reports/2025-IM2512-entry-filter-study/warmup/report.md |
| IM2512/MO2512 区间回测：2025-09-16—2025-12-15 · IM2512仅分时放宽、无定时强退 / restored · [HTML](reports/2025-IM2512-relaxed-exit-study/restored/report.html) / [Markdown](reports/2025-IM2512-relaxed-exit-study/restored/report.md) | 仅分时放宽、不定时强退；5周期归零，净−4,863.13元，最长约65日。每天从−0.5重新放宽。 | reports/2025-IM2512-relaxed-exit-study/restored/report.html<br>reports/2025-IM2512-relaxed-exit-study/restored/report.md |
| IM2512/MO2512 区间回测：2025-09-16—2025-12-15 · IM2512滚动对边动态开平实验 / 原规则基线 · [HTML](reports/2025-IM2512-rolling-opposite-study/baseline/report.html) / [Markdown](reports/2025-IM2512-rolling-opposite-study/baseline/report.md) | 实际输入：3599 文件 / 52,228,158 行 / 59 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-IM2512-rolling-opposite-study/baseline/report.html<br>reports/2025-IM2512-rolling-opposite-study/baseline/report.md |
| IM2512/MO2512 区间回测：2025-09-16—2025-12-15 · IM2512滚动对边动态开平实验 / 每分钟更新开仓、逐笔锁定退出 · [HTML](reports/2025-IM2512-rolling-opposite-study/dynamic/report.html) / [Markdown](reports/2025-IM2512-rolling-opposite-study/dynamic/report.md) | 实际输入：3599 文件 / 52,228,158 行 / 59 日；开仓 / 补腿阈值（点）：按历史对边及费息逐分钟更新 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-IM2512-rolling-opposite-study/dynamic/report.html<br>reports/2025-IM2512-rolling-opposite-study/dynamic/report.md |
| IM2512动态对边开仓实验 · IM2512滚动对边动态开平实验 · [HTML](reports/2025-IM2512-rolling-opposite-study/report.html) / [Markdown](reports/2025-IM2512-rolling-opposite-study/report.md) | 59日四组对照：动态已实现净14,480.21元，含期末浮亏净13,600.21元；22次完整周转，1组未平。含逐笔目标、资金周转及等待时间。 | reports/2025-IM2512-rolling-opposite-study/report.html<br>reports/2025-IM2512-rolling-opposite-study/report.md |
| IM2512退出规则对照 · IM2512退出规则三组对照与强退组 · [HTML](reports/2025-IM2512-scheduled-exit-study/report.html) / [Markdown](reports/2025-IM2512-scheduled-exit-study/report.md) | 59日三组对照：原固定−4净−791.77元、分时强退净−28,706.20元、仅分时放宽净−4,863.13元；均归零，含资金占用及逐笔事件。 | reports/2025-IM2512-scheduled-exit-study/report.html<br>reports/2025-IM2512-scheduled-exit-study/report.md |
| IM2512/MO2512 区间回测：2025-09-16—2025-12-15 · IM2512退出规则三组对照与强退组 / restored · [HTML](reports/2025-IM2512-scheduled-exit-study/restored/report.html) / [Markdown](reports/2025-IM2512-scheduled-exit-study/restored/report.md) | 实际输入：3599 文件 / 52,228,158 行 / 59 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-IM2512-scheduled-exit-study/restored/report.html<br>reports/2025-IM2512-scheduled-exit-study/restored/report.md |
| IM2506/MO2506 区间回测：2025-04-01—2025-04-11 · 波动行情选段 / 4月选段 · [HTML](reports/2025-volatile-periods-1.5m-open7-exit4/april/report.html) / [Markdown](reports/2025-volatile-periods-1.5m-open7-exit4/april/report.md) | 实际输入：424 文件 / 5,329,629 行 / 8 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-volatile-periods-1.5m-open7-exit4/april/report.html<br>reports/2025-volatile-periods-1.5m-open7-exit4/april/report.md |
| 2025年波动行情回测 · 波动行情选段 · [HTML](reports/2025-volatile-periods-1.5m-open7-exit4/report.html) / [Markdown](reports/2025-volatile-periods-1.5m-open7-exit4/report.md) | 固定150万元全部借入、3%年息、开7/补3/平−4、五档、0.5ms、权重1、种子20261201；无人工缩量。 | reports/2025-volatile-periods-1.5m-open7-exit4/report.html<br>reports/2025-volatile-periods-1.5m-open7-exit4/report.md |
| IM2509/MO2509 区间回测：2025-09-01—2025-09-05 · 波动行情选段 / 9月选段 · [HTML](reports/2025-volatile-periods-1.5m-open7-exit4/september/report.html) / [Markdown](reports/2025-volatile-periods-1.5m-open7-exit4/september/report.md) | 实际输入：205 文件 / 4,833,976 行 / 5 日；开仓 / 补腿阈值（点）：7.0 / 3.0；到达延迟 / 损失权重 / 随机种子：0.5ms / 1.0 / 20261201；本金 / 借款金额：¥1,500,000.00 / ¥1,500,000.00；年化基础融资率 / 加点：3.0000% / 0.0bp。实验/情景以完整目录名区分。 | reports/2025-volatile-periods-1.5m-open7-exit4/september/report.html<br>reports/2025-volatile-periods-1.5m-open7-exit4/september/report.md |

## 投资人简版

| 文档入口 | 用途与范围 | 路径/情景 |
| --- | --- | --- |
| 中证1000期货期权套利回测报告｜100万元 · 10ms · 01_100万元_10ms · [HTML](investor-reports/2026-05-11-to-06-05/01_100%E4%B8%87%E5%85%83_10ms.html) | 2026-05-11—06-05投资人简版；包含收益、年化、夏普及开平仓事件。情景见文件名。 | investor-reports/2026-05-11-to-06-05/01_100万元_10ms.html |
| 中证1000期货期权套利回测报告｜100万元 · 0.5ms · 02_100万元_0.5ms · [HTML](investor-reports/2026-05-11-to-06-05/02_100%E4%B8%87%E5%85%83_0.5ms.html) | 2026-05-11—06-05投资人简版；包含收益、年化、夏普及开平仓事件。情景见文件名。 | investor-reports/2026-05-11-to-06-05/02_100万元_0.5ms.html |
| 中证1000期货期权套利回测报告｜150万元 · 0.5ms · 7/−4阈值 · 03_150万元_0.5ms_开7平负4 · [HTML](investor-reports/2026-05-11-to-06-05/03_150%E4%B8%87%E5%85%83_0.5ms_%E5%BC%807%E5%B9%B3%E8%B4%9F4.html) | 2026-05-11—06-05投资人简版；包含收益、年化、夏普及开平仓事件。情景见文件名。 | investor-reports/2026-05-11-to-06-05/03_150万元_0.5ms_开7平负4.html |
| 投资人简版报告维护 · [Markdown](investor-reports/README.md) | 三份投资人简版的生成、外发范围与收益口径。 | investor-reports/README.md |

## 工作记录

| 文档入口 | 用途与范围 | 路径/情景 |
| --- | --- | --- |
| 2026年11月22日工作备忘 · [Markdown](task-memos/2026-11-22.md) | 2026-11-22工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-11-22.md |
| 2026年11月23日工作备忘 · [Markdown](task-memos/2026-11-23.md) | 2026-11-23工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-11-23.md |
| 2026年11月24日工作记录 · [Markdown](task-memos/2026-11-24.md) | 2026-11-24工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-11-24.md |
| 2026年11月25日工作记录 · [Markdown](task-memos/2026-11-25.md) | 2026-11-25工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-11-25.md |
| 2026年11月26日工作记录 · [Markdown](task-memos/2026-11-26.md) | 2026-11-26工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-11-26.md |
| 2026年11月30日工作记录 · [Markdown](task-memos/2026-11-30.md) | 2026-11-30工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-11-30.md |
| 2026年12月1日工作记录 · [Markdown](task-memos/2026-12-01.md) | 2026-12-01工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-12-01.md |
| 2026年12月3日：资金模型与一次开多份 · [Markdown](task-memos/2026-12-03.md) | 2026-12-03工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-12-03.md |
| 2026年12月5日：创建个人GitHub仓库 · [Markdown](task-memos/2026-12-05.md) | 2026-12-05工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-12-05.md |
| 2026年12月6日：图表明确开仓方向 · [Markdown](task-memos/2026-12-06.md) | 2026-12-06工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-12-06.md |
| 2026年12月9日工作备忘 · [Markdown](task-memos/2026-12-09.md) | 2026-12-09工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-12-09.md |
| 2026年12月11日工作备忘 · [Markdown](task-memos/2026-12-11.md) | 2026-12-11工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-12-11.md |
| 2026年12月13日 · [Markdown](task-memos/2026-12-13.md) | 2026-12-13工作备忘：改动原因、实际验证、失败/待办及提交回执；不是当前策略参数表。 | task-memos/2026-12-13.md |
| 个人期权策略工作记录 · [Markdown](task-memos/INDEX.md) | 按任务和日期追溯改动、验证、已知问题及发布状态。 | task-memos/INDEX.md |

## 项目约定

| 文档入口 | 用途与范围 | 路径/情景 |
| --- | --- | --- |
| Option Combo Arb · [Markdown](../README.md) | 项目总说明、当前阶段和常用运行入口。 | ../README.md |
| 个人期权策略项目协作约定 · [Markdown](../AGENTS.md) | 个人项目协作、外部资料边界、记录及发布约定。 | ../AGENTS.md |

## 维护

新增或移动文档后，在项目根目录运行`python tools/render_document_index.py`；运行`python tools/render_document_index.py --check`检查导航是否过期、是否遗漏文档。重要入口说明在生成器中维护，其他报告从自身标题及参数表提取。
