# 历史CSV周回测

这是独立于真实CTP的离线回放入口，直接读取用户录制的 IM2606/MO2606 五档CSV。复用现有 QuoteCalculator、PortfolioEngine、ComboEngine 和 OrderLedger，不另写一套开平仓公式；交易端口接独立的模拟柜台，结果明确标注为假设成交。

[2026-05-11—05-15概率模型10ms报告](reports/2026-05-11-probability-10ms/report.html) / [Markdown版](reports/2026-05-11-probability-10ms/report.md) / [概率公式与设计](probability-execution.md) / [数据质量评估](testing/tick-data-evaluation-2026-11-30.md)。实际结果与限制以报告和运行元数据为准。

2026-12-01更正：原[下一快照50ms报告](reports/2026-05-11-week/report.html)的−3860元只是旧撮合情景，不代表低延迟策略的收益结论。旧报告保留供追溯，默认模型已改为前后盘口概率模型。

## 构建与运行

在Ubuntu/WSL的SSH或终端中：

```bash
cd /mnt/d/workspace/personal/option-combo-arb
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Debug
cmake --build build/linux -j 2

python3 tools/backtest_week.py \
  --data-root "data/IM2606 26.5.11-26.6.5/IM2606 26.5.11-26.6.5" \
  --week 2026-05-11 --latency-ms 10 --loss-weight 1 --seed 20261201 \
  --shared-fraction 0.5 --max-bridge-gap-ms 1000 \
  --output build/backtests/my-may11-run
```

输出目录须为空，避免新运行覆盖已有参数/结果。换周只修改 `--week`（周一日期）和输出目录；目前要求录制范围内完整五日，每日41合约，支持5月11日、18日、25日和6月1日所在周。该版本限定IM2606/MO2606数据契约，不是任意期货品种的导入器。

只依赖已有C++构建工具和Python标准库，无需pandas或NumPy。`option_arb_backtest`是编译后的离线二进制；Python负责周选择、输入哈希、运行看门狗、独立成交核对及中文HTML/Markdown报告。每完成一个交易日输出一行进度；300秒子进程超时用于防止失控，不是性能指标。

```bash
# 将传输/撤单延迟假设改为100ms；这不是实测网络延迟。
python3 tools/backtest_week.py \
  --data-root "data/IM2606 26.5.11-26.6.5/IM2606 26.5.11-26.6.5" \
  --week 2026-05-11 --latency-ms 100 \
  --output build/backtests/my-may11-100ms
```

未提供费用时报告只有毛收益，净收益未知。可同时传入 `--future-fee` 和 `--option-fee`，单位为人民币元/手，每次开仓或平仓成交均按该情景收费；这不代表真实期货平今/平昨费率。参数未核实前不把任何情景当实际账户费用。

## 事件和成交语义

```text
每个合约一个流式CSV读取器
  → 合并最早时间标签的全部记录（不读取未来值进行决策）
  → 到达时刻/新盘口驱动概率撮合；已到期撤单先确认
  → on_books批次更新全部候选，再由原PortfolioEngine选优
  → 原ComboEngine开仓/缺腿/撤改/持有/平仓状态机
  → 模拟柜台持仓/在途与核心独立对账
  → 输出逐笔成交、决策原因、周期、每日和期末报告
```

每次只保留各文件当前记录和最近已观察盘口，不一次载入整周。价格精确转换成0.1点整数；数量/价位网格、日期/身份、重复或倒序时间出错即失败，不默默排序、补零或制造深度。原累计成交量不作为自己的成交量。

同时间标签无法恢复真实到达顺序，新增批次入口先更新所有相关盘口再选优；原单条 `on_book` 入口保持不变。批次内所有记录共享离线时间，不宣称具有真实微秒精度。生产Level-2验证没有被放宽：此驱动显式选择 OfflineSimulation，`FeedEvidence`保持未知。

默认撮合假设：报单/撤单10ms延迟，新单首次在到达时刻处理，无需等待500ms后的快照。前盘口决定可用限价和买卖一数量；下一张盘口仅传给模拟柜台，估计流动性存活概率并逐手抽样。不同订单共享同一前盘口数量，允许部分成交；抽样失败也消耗该份数量，同单同盘口不能重复抽样。后续剩余量等新盘口再尝试；撤单确认前仍可能成交。参数、公式、相关性和边界见[模型设计](probability-execution.md)。没有真实队列、市场冲击或已知的500ms内部逐笔路径，概率未校准，不保证是收益上界或下界。直接调用二进制时旧8参数格式仍保留next-quote兼容行为，推荐用上述Python入口显式记录新模型和参数。

策略开/补/平阈值、1:2:2配比、同指数一个组合、两交易日持有与分阶段强退复用现有实现。初始权益100万元、组合固定预算10万元、无真实每日盯市等资金假设，以及开仓5秒/观察2秒/撤单1秒/退出60秒等离线执行参数，集中在 `src/backtest_main.cpp` 的 `policy_for`、`candidates` 中，均不写入生产默认配置。真实价格上下限和费用模型尚未接入。

每天ATM目前来自第一张期货快照最新价，属于明确的代理值；不是已确认的09:30第一笔成交。跨日已有组合保持原合约；账户已归零时按当天代理ATM重建五组候选，不能保留昨日窗口漏掉新行权价。

有限容量账本不淘汰任何未结事实。只有双方核对持仓和在途均归零、没有待处理回报且核心门禁正常时才归档本次离线会话，使用新session继续。日志保留历史全部身份；未平仓、Recovering或未知订单绝不靠重建清除。交易门禁失败时后续数据只被扫描，报告写明停止时刻及剩余头寸，不假装完成全周策略交易。

期末不会为了平滑收益而强制平仓。周五仍持有的第一日组合应保留，报告分开列已实现收益和未平数量；需更多交易日行情才能评价这笔交易的最终结果。当前周入口从空白离线账户开始，不支持将已有期末持仓文件直接导入下一次独立运行；若要续跑，需实现状态恢复或从原起点扩展连续日期范围，不能把下周从零开始当续接。

## 验证入口与覆盖

```bash
ctest --test-dir build/linux --output-on-failure
# 仅检查新适配器和从文件到结果的链路
ctest --test-dir build/linux -R 'csv_replay_contracts|historical_backtest_cli' --output-on-failure
```

| 检查 | 要防止的问题 | 证据 |
| --- | --- | --- |
| B01 同标签批次选优 | 先读取的候选抢走机会 | csv_replay_contracts：较差候选先放入批次，仍选后到的较优候选 |
| B02 延迟与限价 | 强制等待下一张500ms盘口、提前成交或越过限价 | csv_replay_contracts；historical_backtest_cli验证+10ms成交；周报告独立复核 |
| B03 数量和部分成交 | 多订单重复消费同一盘口数量 | csv_replay_contracts；周报告按合约/方向/时间汇总后回查源CSV |
| B04 撤单竞态/集合竞价 | 撤单请求即清零、撤单生效后仍成交、收盘阶段当连续交易 | csv_replay_contracts |
| B05 完整开平及收益 | 公式达标就当整组成交、收益乘数错误 | historical_backtest_cli：真实文件格式→1:2:2成交→独立核对，预期毛收益1160元及情景费用36元 |
| B06 未平头寸和跨日 | 文件结束强平、切日丢仓、平今/平昨错误 | historical_backtest_cli：保留期末持仓；第二日14:50强退及CloseYesterday |
| B07 ATM变化 | 已归零后仍用昨日候选窗口 | historical_backtest_cli：次日8500代理ATM可开8300行权价 |
| B08 非法输入 | 重复时刻静默去重或回填 | historical_backtest_cli：源CSV重复时间必须失败 |
| B09 用户实际周数据链路 | 人工夹具通过但实际CSV导入/报告错误 | 本周205文件4,609,652行；新版报告逐笔回查两端源盘口、独立重建概率/成交/收益/持仓，metadata保存输入和二进制哈希 |
| B10 概率与相关因素 | 延迟/损失权重方向错误、三腿完全独立、不可重现 | csv_replay_contracts：端点/单调性/部分成交/共享随机数；CLI相同种子文件一致 |
| B11 未来盘口隔离 | 用未来行情做入场决策 | historical_backtest_cli：只改下一张盘口，此前首批三条委托不变 |
| B12 证据真实性 | 日志自证、重复消耗、概率或随机数被篡改 | 独立源CSV复核；CLI篡改概率/随机数/数量预算均被拒绝 |

上述覆盖是离线历史回放验收，不等于原62条策略矩阵中的真实柜台/Level-2生产验收完成。没有执行真实交易或性能压测。

报告文件：`report.html`、`report.md`、`summary.json`；明细：`fills.csv`、`orders.csv`、`probabilities.csv`、`decisions.csv`、`cycles.csv`、`daily.csv`、`positions.csv`、`alerts.csv`。`run-metadata.json`保存参数、输入文件哈希、实际二进制/源码哈希和复核状态。CSV中的session用于跨归档追溯，页面“周期”使用连续显示编号。

报告“开仓与平仓事件”按周期关联原始决策、委托与成交，展示触发公式及阈值、定时/价差退出原因、各腿报单和成交时间、撤单请求及重报、归零核对，以及各合约开平数量/成交均价/剩余净头寸/已实现毛收益。定时强退不会被写成价差达标，仍持有的周期不生成平仓事件。撤单只展示日志确有的请求，不伪造确认时间；同毫秒内按决策、委托、成交分类展示，不宣称恢复完整回调先后顺序。

## 价差与交易事件图

最新10ms报告附四个周期的PNG和可放大SVG。蓝线为开仓方向价差，紫线为反向平仓价差，虚线为各自阈值；事件轴共用时间坐标，橙三角=报单、绿空心圆=模拟成交、红叉=撤单请求。毫秒级局部图用于区分相隔10ms的事件，未平周期不会生成退出标记。原始快照只向后配对，100ms最大差、1秒新鲜度、买卖一1:2:2可用量及100点单腿价差检查；无效点/午休/隔夜断线，不恢复未录制的500ms内部路径，不代表完整策略入场门禁。

绘图为可选步骤，需要Matplotlib，不增加C++核心或普通回测入口依赖。本机已在忽略目录 `build/chart-venv` 安装Matplotlib 3.11.2，使用Windows微软雅黑；其他机器需自行准备Matplotlib及可用中文字体。PowerShell中生成当前报告图：

```powershell
build/chart-venv/Scripts/python.exe tools/plot_backtest.py docs/reports/2026-05-11-probability-10ms
```

随后在Ubuntu终端复核原始源数据并更新报告嵌图：

```bash
python3 tools/refresh_backtest_report.py docs/reports/2026-05-11-probability-10ms
```

工具读取报告metadata中的原始CSV路径及SHA256；Windows绘图支持本数据的`/mnt/d/`映射。缺失数据或哈希改变即失败。刷新只重算核验并生成图文报告，不重跑交易核心；图表来源/图片哈希保存在chart-metadata.json，日志改变后必须重画，不能把旧图挂到新结果上。
