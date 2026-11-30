# 历史CSV周回测

这是独立于真实CTP的离线回放入口，直接读取用户录制的 IM2606/MO2606 五档CSV。复用现有 QuoteCalculator、PortfolioEngine、ComboEngine 和 OrderLedger，不另写一套开平仓公式；交易端口接独立的模拟柜台，结果明确标注为假设成交。

[2026-05-11—05-15实际运行报告](reports/2026-05-11-week/report.html) / [Markdown版](reports/2026-05-11-week/report.md) / [数据质量评估](testing/tick-data-evaluation-2026-11-30.md)。实际结果与限制以报告和运行元数据为准。

## 构建与运行

在Ubuntu/WSL的SSH或终端中：

```bash
cd /mnt/d/workspace/personal/option-combo-arb
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Debug
cmake --build build/linux -j 2

python3 tools/backtest_week.py \
  --data-root "data/IM2606 26.5.11-26.6.5/IM2606 26.5.11-26.6.5" \
  --week 2026-05-11 \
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
  → 撤单到期确认、旧订单在新盘口上尝试成交
  → on_books批次更新全部候选，再由原PortfolioEngine选优
  → 原ComboEngine开仓/缺腿/撤改/持有/平仓状态机
  → 模拟柜台持仓/在途与核心独立对账
  → 输出逐笔成交、决策原因、周期、每日和期末报告
```

每次只保留各文件当前记录和最近已观察盘口，不一次载入整周。价格精确转换成0.1点整数；数量/价位网格、日期/身份、重复或倒序时间出错即失败，不默默排序、补零或制造深度。原累计成交量不作为自己的成交量。

同时间标签无法恢复真实到达顺序，新增批次入口先更新所有相关盘口再选优；原单条 `on_book` 入口保持不变。批次内所有记录共享离线时间，不宣称具有真实微秒精度。生产Level-2验证没有被放宽：此驱动显式选择 OfflineSimulation，`FeedEvidence`保持未知。

默认撮合假设：报单/撤单50ms延迟；只在其后的新记录尝试成交，限价必须可成交，数量不得超过真实买卖一。不同订单共享这张盘口的数量，允许部分成交；撤单确认之前仍可成交。不存在真实委托队列、排队优先级、市场冲击或500ms内部逐笔路径，因此这只是可复现的撮合情景，不保证是收益上界或下界。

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
| B02 延迟与限价 | 使用发单前/当时的盘口或越过限价成交 | csv_replay_contracts；周报告逐笔独立检查 |
| B03 数量和部分成交 | 多订单重复消费同一盘口数量 | csv_replay_contracts；周报告按合约/方向/时间汇总后回查源CSV |
| B04 撤单竞态/集合竞价 | 撤单请求即清零、撤单生效后仍成交、收盘阶段当连续交易 | csv_replay_contracts |
| B05 完整开平及收益 | 公式达标就当整组成交、收益乘数错误 | historical_backtest_cli：真实文件格式→1:2:2成交→独立核对，预期毛收益1160元及情景费用36元 |
| B06 未平头寸和跨日 | 文件结束强平、切日丢仓、平今/平昨错误 | historical_backtest_cli：保留期末持仓；第二日14:50强退及CloseYesterday |
| B07 ATM变化 | 已归零后仍用昨日候选窗口 | historical_backtest_cli：次日8500代理ATM可开8300行权价 |
| B08 非法输入 | 重复时刻静默去重或回填 | historical_backtest_cli：源CSV重复时间必须失败 |
| B09 用户实际周数据链路 | 人工夹具通过但实际CSV导入/报告错误 | 本周205文件4,609,652行、34成交逐条回查源价量，独立重建收益/持仓；报告metadata保存输入和二进制哈希 |

上述覆盖是离线历史回放验收，不等于原62条策略矩阵中的真实柜台/Level-2生产验收完成。没有执行真实交易或性能压测。

报告文件：`report.html`、`report.md`、`summary.json`；明细：`fills.csv`、`orders.csv`、`decisions.csv`、`cycles.csv`、`daily.csv`、`positions.csv`、`alerts.csv`。`run-metadata.json`保存参数、输入文件哈希、实际二进制/源码哈希和复核状态。CSV中的session用于跨归档追溯，页面“周期”使用连续显示编号。
