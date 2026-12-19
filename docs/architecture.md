# 期权组合套利系统架构与源码导读

2026-12-19结构更新：源码已按领域、应用、接入、仿真、回测及报告职责组织，原阶段号仅保留在历史数据协议中。当前目录与扩展设计见[运行架构](architecture/runtime-architecture.md)。下文原阶段验收说明保留历史语境，不表示生产接入已经完成。

2026-11-26更新：`QuoteCalculator`默认要求已核实的Level-2来源、会话、完整性和可配置发布周期（用户指定250ms或500ms可选），与100ms三腿配对独立。P1/P3仿真显式选择OfflineSimulation。当前CTP结构不冒充Level-2，真实行情端到端仍待验；详见[行情输入契约](market-data.md)及Q11—Q15覆盖。

本文说明当前源码如何把行情变成交易决定、如何管理三腿成交与数量，以及如何协调多个组合。面向需要理解策略与实现关系的项目维护者，示例全部为离线人工数据。

实现基线：2026-11-24，代码提交 `3242cfb`。本次文档不修改交易行为。当前已实现P0账本、P1单组合和P3账户级仿真；P2真实CTP接入及P4生产低延迟验证尚未完成。

2026-11-25增量：新增独立[P2只读探针](p2-ctp.md)，真实SDK回调经有界MPSC队列到单线程查询审计和盘口转换；不接ComboEngine/PortfolioEngine、不打开交易门禁。以下交易核心路径保持原状，生产边界表已更新。

2026-11-26增量：`PriceMonitor`接收规范化盘口，每秒打印双向价差观察；通过`parity_line_from_costs`复用QuoteCalculator的整数公式，不生成订单或假成交。支持显式6.7.7/6.7.11 SDK构建与备用前置。本轮真实连接在登录前4097，行情→日志链路尚未验收；不把可运行观察器当作实盘策略已启动。

原始规则见[策略v0.2](design/sources/strategy-v0.2.md)，后续目标与待确认政策见[设计计划](design/README.md)。本文描述当前实现，不把目标架构当作已经交付的能力。

## 1. 核心分工

策略核心采用事件驱动方式：每次处理一条行情、成交、订单回报、控制或时间事件，更新事实，再根据当前状态决定动作。

| 模块 | 要回答的问题 | 主要源码 |
| --- | --- | --- |
| QuoteCalculator | 行情能否使用？两个方向的可执行价差是多少？ | [pricing.hpp](../include/option_arb/domain/pricing.hpp)、[pricing.cpp](../src/domain/pricing.cpp) |
| ComboEngine | 这一组三腿处于哪个阶段，下一步应开仓、补腿、等待还是退出？ | [combo_engine.hpp](../include/option_arb/application/combo_engine.hpp)、[combo_engine.cpp](../src/application/combo_engine.cpp) |
| OrderLedger | 哪些成交已经确认？哪些订单仍占数量？还允许报多少？ | [order_ledger.hpp](../include/option_arb/domain/order_ledger.hpp)、[order_ledger.cpp](../src/domain/order_ledger.cpp) |
| PortfolioEngine | 多个候选中选谁？账户资金和交易数量是否允许？ | [portfolio.hpp](../include/option_arb/application/portfolio.hpp)、[portfolio.cpp](../src/application/portfolio.cpp) |
| TradingPort | 如何向通道提交报撤单及核对请求？ | [trading_port.hpp](../include/option_arb/application/trading_port.hpp) |
| TraderReport | 如何向交易员解释输入、决定、成交和最终结果？ | [trader_report.cpp](../src/reporting/trader_report.cpp) |
| VirtualClock | 如何确定性地检查计时器和时间世代？ | [virtual_clock.hpp](../include/option_arb/infrastructure/virtual_clock.hpp)、[virtual_clock.cpp](../src/infrastructure/virtual_clock.cpp) |

### 单组合路径

```mermaid
flowchart TD
    Events["P1事件文件"] --> Driver["combo_simulation.cpp"]
    Driver -->|"行情、成交、订单回报、核对、时间"| Combo["ComboEngine"]
    Combo --> Quotes["QuoteCalculator"]
    Combo --> Ledger["OrderLedger"]
    Combo -->|"报单、撤单、核对请求"| Port["TradingPort"]
    Port --> Sim["ScriptedPort 模拟通道"]
    Combo -->|"决策证据"| Report["TraderReport"]
    Driver -->|"输入及状态"| Report
    Sim -->|"提交结果"| Report
```

P1中的ComboEngine拥有自己的账本。P3中的多个ComboEngine使用PortfolioEngine提供的共享账本，报撤单也先经过账户层，再转交外部TradingPort。

### 账户路径

```mermaid
flowchart TD
    Events["P3事件文件"] --> Driver["portfolio_simulation.cpp"]
    Profile["portfolio_profile.cpp 人工配置"] --> Driver
    Driver --> Portfolio["PortfolioEngine"]
    Portfolio --> A["候选A ComboEngine"]
    Portfolio --> B["候选B ComboEngine"]
    A --> Ledger["共享OrderLedger"]
    B --> Ledger
    A -->|"报撤单"| Budget["账户通道转发与预算检查"]
    B -->|"报撤单"| Budget
    Budget --> Port["外部TradingPort的模拟实现"]
```

## 2. 目录、构建和程序

| 路径 | 内容 |
| --- | --- |
| `include/option_arb/` | 公共数据结构、类和接口声明 |
| `src/` | 按职责分层的实现，与include子目录对应 |
| `apps/` | 程序入口和启动装配 |
| `cmake/Testing.cmake` | 测试目标与运行约定 |
| `tests/*_tests.cpp` | 直接检查核心业务及边界行为 |
| `tests/fixtures/` | 可重复运行的人工事件文件 |
| `tests/check_*.py` | 启动真实CLI进程，检查结果、错误输入与确定性 |
| `tests/coverage.json` | 验收场景到测试证据及剩余缺口的映射 |
| `tools/render_test_matrix.py` | 生成并检查[覆盖矩阵](testing/coverage.html) |

[CMakeLists.txt](../CMakeLists.txt)按职责拆分链接目标：

- `option_arb_domain`：价格、合约及订单账本；`option_arb_runtime`：时钟。
- `option_arb_application`：组合与账户引擎；`option_arb_core`保留为聚合目标。
- `option_arb_gateway`与可选`option_arb_ctp`：接入支撑与供应商适配。
- `option_arb_reporting`：报告；`option_arb_replay_support`：脚本仿真。
- `option_arb_csv_replay`：CSV、撮合、资金、策略参数及回测运行器。

| 可执行程序 | 入口及驱动 | 测试范围 |
| --- | --- | --- |
| `option_arb_replay` | [ledger_replay_main.cpp](../apps/ledger_replay_main.cpp) → [ledger_replay.cpp](../src/simulation/ledger_replay.cpp) | P0：直接驱动OrderLedger与VirtualClock，不计算套利信号 |
| `option_arb_sim` | [combo_sim_main.cpp](../apps/combo_sim_main.cpp) → [combo_simulation.cpp](../src/simulation/combo_simulation.cpp) | P1：一个ComboEngine，完整开仓／补腿／退出过程 |
| `option_arb_portfolio` | [portfolio_sim_main.cpp](../apps/portfolio_sim_main.cpp) → [portfolio_simulation.cpp](../src/simulation/portfolio_simulation.cpp) | P3：PortfolioEngine、多候选、资金、跨日与风险管理 |

另有`option_arb_backtest`：`apps/backtest_main.cpp`仅转交参数，`src/backtest/session.cpp`装配历史回测全链路。

这些是C++编译链接后的二进制文件；`.events`是程序读取的文本输入。修改C++源码要重新构建，修改事件文件通常直接重新运行即可。

`combo_simulation.cpp`与`portfolio_simulation.cpp`不互相调用，P1也不经过`ledger_replay.cpp`。它们通过复用核心类保持相同的底层数量规则。

`portfolio_profile.cpp`提供命名配置`synthetic_p3_v1`：两个模拟指数、10个候选、人工日历、费率和资金参数。它编译在离线驱动中，不是生产默认配置。

## 3. 数据模型：意图、订单、成交与持仓

基础类型定义在[types.hpp](../include/option_arb/domain/types.hpp)。最重要的区别是“目标”“具体委托”“发生的事实”不能混为一谈。

| 类型 | 意义 | 例子 |
| --- | --- | --- |
| LegIntent | 一条腿、一个方向及开平阶段的累计成交目标 | 卖开3手看涨 |
| OrderRequest | 为完成某个意图而发出的一张具体委托 | 以110卖开3手看涨 |
| OrderRecord | 这张委托的状态、提交结果、成交汇总和不确定性 | 已成交2手，余1手撤掉 |
| TradeFill | 一笔独立成交事实 | 原订单又成交1手，价格110 |
| OrderUpdate | 订单状态及其声称的累计成交 | 已撤单，累计成交2手 |
| Exposure | 对一个意图汇总的成交、预占与可追加量 | 已成2、预占0、可追加1 |

### LegIntent与订单的一对多关系

`LegIntent`包含`id`、`combo_id`、`account`、`instrument`、`side`、`open_close`、`target`。它不保存实时累计成交数量。

```text
意图：累计卖开3手看涨
  ├─ 订单A：卖3手，成交2手，余1手撤掉
  └─ 订单B：卖1手，成交1手

意图累计完成：3手
```

两张订单通过`OrderRequest::intent`关联同一个意图。之后买回看涨进行平仓会建立新的买平意图，不改写原卖开意图。

### 累计成交量到底是哪一个字段

```cpp
const auto totals = ledger.exposure(intentId);
// totals.filled：该意图下所有OrderRecord::filled的合计。
// totals.reserved：该意图下所有订单尚未释放的数量预占合计。
// totals.remaining：目标数量减去上述两项。
```

| 字段 | 来源及用途 |
| --- | --- |
| `TradeFill::quantity` | 本次逐笔成交的数量 |
| `OrderRecord::filled` | 该订单通过逐笔成交确认的累计数量 |
| `OrderRecord::reported_fill` | 订单状态回报声称的累计成交数量，用于核对，不再重复增加持仓 |
| `Exposure::filled` | 同一意图所有订单的`filled`合计 |
| `LegIntent::target` | 此意图的累计目标数量 |

实际有符号持仓由ComboEngine依据开／平仓成交计算。意图目标和订单预占都不能当作持仓；买卖合计归零也不能单独证明不存在旧订单风险。

### 身份与去重

`OrderKey`包含账户、会话及订单引用；`TradeKey`包含账户、交易所、交易日、作用域及成交引用。重复成交使用同一个TradeKey，不能重复记仓或计费；只比较一个外部成交编号不足以区分不同作用域。

这些是当前离线规范化标识。真实SDK字符串、会话世代及查询回报的无碰撞映射属于P2工作。

## 4. OrderLedger的数量约束

```text
可追加报单量 = 目标数量 − 已确认成交量 − 尚未释放的订单预占量
```

`OrderLedger::exposure()`计算此结果；如果事实冲突导致结果为负，不把它截成零来掩盖超量。

预占表示订单仍可能成交或证据尚未核清的数量，不是账户保证金。提交前先预占；明确未发送且无冲突可以释放；订单终态、累计成交、逐笔成交对齐且无未知／冲突后才能安全释放终态余量。

### 撤单回报先到的例子

假设目标卖3手看涨，已经确认1手成交：

| 时点 | 已确认成交 | 原单预占 | 可追加 | 门禁及原因 |
| --- | ---: | ---: | ---: | --- |
| 原订单仍在途 | 1 | 2 | 0 | 正常，不能重复使用旧单占用 |
| 撤单回报称累计成交2手，另一笔成交明细未到 | 1 | 2 | 0 | Recovering，证据缺口尚未补齐 |
| 迟到的1手成交到达，原单终态核清 | 2 | 0 | 1 | 仅此缺口导致的门禁可解除 |
| 新订单补卖1手 | 2 | 1 | 0 | 等待新单成交 |
| 新订单成交1手 | 3 | 0 | 0 | 意图目标完成 |

第二行保留2手是保守的数量预算，不是断言撤单后还会再成交2手。不能用不完整信息把这一预算提前拿来补报。

## 5. ComboState、Gate和lock

三者解决不同问题，不能用一个“正在交易”布尔值替代。

| 概念 | 问题 | 当前表达 |
| --- | --- | --- |
| ComboState | 当前业务流程走到哪一步？ | Idle、Opening、RepairingOpen等 |
| Gate | 账本事实及异常是否允许继续申请新订单数量？ | Trading、Recovering、Halted |
| lock | 本轮组合交易是否仍占用资格？ | `ComboEngine::locked()` |

正常状态路径：

```mermaid
stateDiagram-v2
    Idle --> Opening: 开仓条件及检查通过
    Opening --> VerifyingOpen: 三腿目标全部成交
    Opening --> RepairingOpen: 部分成交
    RepairingOpen --> CancelingOpen: 补腿或退出决定
    CancelingOpen --> RepairingOpen: 撤清核量并复核后补报
    RepairingOpen --> VerifyingOpen: 补齐全部目标
    CancelingOpen --> Closing: 撤清后退出实际持仓
    VerifyingOpen --> Holding: 核对通过
    Holding --> Closing: 普通或主动及风险退出
    Closing --> VerifyingFlat: 实际持仓归零
    VerifyingFlat --> Idle: 最终核对通过
```

图只展示主要路径，不穷举零成交撤退、拒单和超时等分支。Recovering是独立门禁，不是ComboState中的一个状态。

`Gate::Trading`在报告中显示为normal，但仍需通过行情、资金、状态及数量检查。Recovering/Halted不表示停止接收回报；仍需要处理新事实，但不能因此盲目补发订单。

门禁可能来自可补齐的成交缺口，也可能来自`recovery_latched_`等锁定异常。不能认为任何错误都会在下一笔成交后自动解除；完整恢复协调尚未实现。

`lock`是业务占用标志，不是线程互斥锁。开仓、缺腿、持有、平仓及等待最终核对期间均保持占用，核对归零后才释放。

| 情况 | Gate | lock |
| --- | --- | --- |
| 空闲且无异常 | Trading | released |
| 持有完整组合 | Trading | held |
| 撤单终态与成交明细不一致 | Recovering | held |
| 本地归零但尚未最终核对 | 可以仍是Trading | held |

资金充足不自动解除组合占用。当前“同一指数只能一组”是业务规则；未来若支持多批加仓，应显式建模每批额度、成本和退出归属，而非删除重复报单保护。

## 6. 行情、价差和执行政策

QuoteCalculator保存三腿Book，检查价格、数量、新鲜度、交易日和时间配对，拒绝旧事件覆盖新行情。三腿时间差检查不能替代新鲜度检查：三条同时过期的报价仍然无效。

快照由三腿更新序号向量标识。允许至少一腿更新、其他腿仍有效时形成新组合观察；不能在循环中反复读取相同向量并算作两个观察。100ms是三腿时间差政策，不是人为等待100ms。

示例采用同行权价K=4000、同到期期权，目标F/C/P=1/3/3，乘数300/100/100，盘口数量充足：

| 方向 | 公式 | 自包含例子 |
| --- | --- | --- |
| 卖合成、买期货 | `Line1 = K + Call bid − Put ask − Future ask` | `4000+110−100−4005=5点` |
| 买合成、卖期货 | `Line2 = Future bid − K − Call ask + Put bid` | `4005−4000−100+100=5点` |

两行是各自独立的报价例子，不是同一盘口同时给出两边5点机会。买入使用ask，卖出使用bid；开仓门槛两边均为5点。持仓方向对应的反向Line用于普通平仓，初始门槛为−0.5点。

价格采用整数尺度，例如scale=10时107.8保存为1078；加权价差通过RationalLine的分子／分母比较，显示舍入不参与交易判断。

当前核心盘口最多5档，quote_depth统一可见与可交易档数。ConfiguredDepth模式按前N档计算目标量的成本，并以所需最后一档生成限价；TopOfBookOnly兼容模式同时限制估值为一档。离线柜台逐档记录成交和数量消耗；真实CTP报单链路尚未验收。参数及启动入口见[手动运行手册](manual-backtest.md)。

缺腿时按两个不同有效快照观察3点门槛。补腿决定之后仍须撤旧、核量、重算最新盘口。3点采用完整目标组合当前盘口口径，报单数量则来自真实剩余量；它不是已成交仓位的实际收益。

阈值、超时、追单次数和预算由ExecutionPolicy提供。仿真政策不等于D01—D08已经获准用于生产。

## 7. TradingPort与事件边界

TradingPort是进程内C++接口。`submit`、`cancel`返回的是请求提交结果；`verify`提出核对需求；`decision`、`transition`、`alert`提供结构化解释及状态通知。

| SubmitResult | 意义 | 不能推导的结论 |
| --- | --- | --- |
| AcceptedLocally | 本地接受请求 | 不能认定交易所受理或成交 |
| NotSent | 明确未发送 | 不能忽略同批之前已经发送的其他腿 |
| OutcomeUnknown | 是否成功未知 | 不能按失败直接重发 |

`send_orders()`先检查预算并整批预占，再逐腿调用通道，不等待第一腿成交。中途失败或未知会停止调用后续腿，并处理已提交部分；三腿不是原子事务。

当前ScriptedPort／SimulationPort只提供模拟提交结果和记录动作。成交、订单回报、核对证据由事件文件单独注入，不会因为触价自动撮合成交。

同步调用期间禁止重入核心。未来SDK回调必须由适配器交接为后续事件；当前已有重入防护，但真实SDK缓冲队列及溢出处理链路尚未实现。

SimulatedVerification有订单、成交、持仓、资金四类完整标记，以及cycle、账本revision等身份信息。真实柜台的跨表查询并非原子操作，不能直接把这些仿真标记当成生产查询完成证明。

## 8. PortfolioEngine的实际账户规则

### 候选选择与锁

当前容量最多3个指数、每指数5个候选。演示配置使用两个指数、共10个候选。账户同时活跃组合上限配置为2，构造校验也拒绝大于2；同一指数任一候选locked，就跳过该指数所有新开仓候选。

活跃数量按locked计数，包括开仓中、持有、平仓和等待核对，不只统计完整持仓。

交易时段内首次观察到的有效期货成交确定当日ATM，按步长取整，半步向上；当天冻结。只评估已配置的ATM附近五档，不自动发现合约。当前步长为100点。

在每次选择时，同一指数比较当前已有效的报价，两方向均检查，选择价差最大的合格候选；同分优先较低行权价。不会等待未来报价到齐，也不会因后来更好的价差自动换仓。跨指数按登记顺序检查，并非全账户全局价差排序。

### 资金与减仓

```text
预计占用 = 已用保证金 + 开仓冻结
         + 尚未反映在资金快照中的本地预占 + 新候选预占
预计占用 / 权益 > 80%：超限
```

账户金额采用分。当前候选预占来自人工配置，不是实际保证金算法。`reflected_cycles`以候选／周期身份说明某笔本地预占已包含在资金快照中，防止漏计或重复计入；组合解锁后清除其本地预占。

资金无效或过期会禁止新开，并对未完成开仓撤回许可。真实有效快照确认超限后锁定reduce_only；可进行完整持仓比较时，按当前可平盘口估算的毛浮盈数值从大到小选一组退出。缺少有效估值则不按零猜选；所有组合亏损时也仍按数值排序。

有组合处于非Holding的活跃过程时，不继续选择另一组做这类减仓。处理后必须获得更新的资金快照，才能决定下一组；资金恢复也不自动清除reduce_only，需要显式RESUME并通过条件检查。

### 时间与跨日

账户时间同时携带交易日、日内秒数和单调时间。持有日按显式交易日历计数，不按自然日相减。

当前示例：第一持有日普通平仓线−0.5；第二持有日10:30／13:30／14:30分别改为−1／−1.5／−2，14:50请求强退，14:55仍有锁则标记退出未完成。没有有效价格或无法成交时保留实际敞口，不能伪造平仓。

切日必须全部候选先核对通过，再整体应用。当前仅允许Idle／Holding续作，未核清订单、部分组合跨日和续到第三持有日被阻止。切日清空行情、ATM和资金快照，保留持仓与成交事实，已有持仓使用平昨语义。

两日强退和单指数一组是当前实现的策略限制，不是套利恒等式要求。近期讨论的“完整组合允许持有至到期”“资金充分时多批加仓”尚未实现或作为正式政策替换，不能只修改一个阈值便宣称支持。

## 9. 用补腿场景贯通模块

输入：[repair_then_exit.events](../tests/fixtures/p1/repair_then_exit.events)。K=4000、同到期，目标多1期货／空3看涨／多3看跌。

| 回放时刻 | 输入与核心处理 | 结果 |
| --- | --- | --- |
| 1ms | Driver送入三腿BOOK，QuoteCalculator计算5点，ComboEngine检查并让账本整批预占 | 连续提交3张开仓订单，持仓仍为零 |
| 2ms | FILL确认期货1手、看涨1手，先更新账本再推进状态 | 持仓+1/−1/0，进入RepairingOpen |
| 3ms | 新看涨行情使Line1=2.8 | 第一次有效观察未达3点，等待 |
| 4ms | 新行情使Line1=3 | 请求撤看涨／看跌旧单，保留占用 |
| 5ms | 看涨撤单终态称累计成交2手，但逐笔只有1手 | Recovering，禁止盲目补报 |
| 6ms | 迟到看涨成交1手到达，终态对齐，价差复核仍为3 | 只补卖1手看涨、补买3手看跌 |
| 7ms | 补单成交 | 持仓+1/−3/+3，进入VerifyingOpen |
| 8ms | 脚本VERIFY通过 | Holding，组合锁仍保留 |
| 9ms | 脚本主动EXIT | 不等普通价差，按实际仓位发平仓单 |
| 10ms | 三腿平仓成交 | 本地归零，进入VerifyingFlat |
| 11ms | 最终VERIFY通过 | Idle，解锁 |

`FILL REPORT #2`的编号是订单号，不是唯一成交编号，同一订单可有多笔不同成交。报告中的毫秒是回放时间，不是实测执行时延。此例最终毛盈亏−500来自实际人工成交与乘数；退出由EXIT触发，不表示普通平仓价差达标或测试失败。

## 10. 回放、测试、报告与可观测性

`ledger_replay.cpp`直接将INTENT／ORDER／FILL／UPDATE等P0事件送入账本，输出逐步快照，用于隔离数量和乱序问题。P0的RECOVER是要求进入恢复状态，不是完成恢复。它尚不能直接读取真实CTP原始日志。

P1/P3驱动由核心自行产生报撤单动作，脚本只注入环境事件与模拟提交结果。EXPECT检查实际结果，不手工设置持仓或状态来通过断言。

TraderReport消费结构化Decision和事件，打印同次估值的公式、参数、门槛及退出原因，不从事后盘口反推决定。默认模式有脚本目的和可读报告，`--trace`保留机器轨迹；P0默认只在账本轨迹之前增加目的说明。

VirtualClock用于P0计时器回放。P1/P3在事件入口及advance中按注入的单调时间检查各阶段期限，不要求真实sleep。无行情时仍可通过时间事件触发退出或超时。

覆盖矩阵是证据与缺口地图，不是通过率；测试函数数量也不等于业务场景已穷尽。当前测试入口包括3套C++核心检查、4套CLI检查和1套矩阵一致性检查。最新执行结果应从实际CTest日志读取，不能由本文推定通过。

## 11. 性能边界与生产接入

当前设计为低延迟保留了以下条件：进程内类型接口、交易状态由一个核心线程修改、账本固定容量、整数价格、结构化决策证据与文本报告分离。

但不应把它描述成已经优化完成的生产低延迟系统：

- OrderLedger检查构造线程归属，读取和修改都必须在所属线程；这不要求整个进程只有一个线程。
- 当前意图／订单／成交／计时器容量分别为64／128／1024／64。达到边界会显式拒绝或触发门禁；不能直接用于无限期生产运行，也不能靠淘汰成交身份破坏去重。
- 账本多处采用线性扫描；候选和报告初始化存在动态分配，离线驱动会解析文本并同步输出。固定数组不等于已证明微秒时延。
- 生产线程队列、记录持久化、绑核、忙轮询、网卡加速和实际柜台尾延迟尚未交付验证。

OrderLedger头文件仍有“仅用于离线P0”的早期注释。实际已由P1/P3复用；应理解为当前没有生产启动对账能力，不能认为它只是不会复用的一次性测试类。本次架构说明不改动该源码注释。

创建空白账本不会查询真实账户。未来生产启动必须先禁止新交易，再加载必要记录、合并柜台查询与实时回报、核对归属和完整性，满足条件后才开放。不同类别查询的非原子性、未知提交、重启后身份及记录耐久性需要专门协调。

| 后续能力 | 当前状态 |
| --- | --- |
| CTP SDK字段、报撤单与错误语义映射 | 6.7.7只读SPI、合约/盘口转换和查询审计已实现；报撤单及账本映射未实现，真实接入未验 |
| 回调排队、背压和关键事件不丢失 | 探针使用两条256槽MPSC队列，溢出使本轮失效；持久记录及生产线程性能未验 |
| 启动／断线／崩溃恢复、真实跨表查询合并 | 未实现完整协调 |
| 真实账户资金、费用、合约及日历来源 | 策略核心仍用人工仿真输入；只读探针可查询合约和账户行，未接入真实风险预算/费用/日历 |
| 到期结算、同指数多批加仓 | 当前不支持上述讨论模式 |
| 替换低延迟通道 | 已有内部接口边界，仍需能力声明与语义等价验收 |

生产接入不是简单替换ScriptedPort就完成。可继续复用计算、状态机和账本，但必须补足这些边界，并用真实链路验收。性能试验独立授权，不由功能测试结果外推。

## 12. 阅读顺序与运行示例

建议依次阅读：

1. `types.hpp`：意图、订单、成交、门禁与数量。
2. `pricing.hpp`／`pricing.cpp`：行情质量和价差。
3. `combo_engine.hpp`：状态、策略参数及事件入口。
4. `combo_engine.cpp`：`on_book`、`on_fill`、`drive`、`send_orders`。
5. `order_ledger.cpp`：`fill`、`update`、`reserved`、`exposure`。
6. `combo_simulation.cpp`和补腿事件文件：输入如何驱动核心。
7. `portfolio.cpp`：`select_candidates`、`manage_risk`、`apply_schedule`、`roll_day`。
8. `portfolio_simulation.cpp`／`portfolio_profile.cpp`：账户仿真驱动与配置。

在当前WSL Ubuntu中运行；其他Linux检出位置需替换cd路径：

```bash
cd /mnt/d/workspace/personal/option-combo-arb

# P0：撤单终态与迟到成交的账本回放
./build/linux/option_arb_replay tests/fixtures/cancel_race.events

# P1：缺腿补齐后由脚本主动退出
./build/linux/option_arb_sim tests/fixtures/p1/repair_then_exit.events

# P3：候选竞争与账户风险减仓
./build/linux/option_arb_portfolio tests/fixtures/p3/competition_and_risk.events

# 已配置构建目录的自动检查
ctest --test-dir build/linux --output-on-failure
```

完整构建方法见[项目入口](../README.md)。这些命令均为离线仿真，不登录账户、不真实下单。
