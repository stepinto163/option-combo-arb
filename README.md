# Option Combo Arb

个人期权组合套利项目，独立于 FICC 与 Great Wall。项目目录为 `D:/workspace/personal/option-combo-arb`，拥有独立 Git 仓库，不继承 FICC 的产品发布、命名或公司工作档案流程。

已实现 P0 离线账本与 P1 单组合仿真：C++20 定点报价、两个套利方向、连续三腿提交、缺腿撤改、实际持仓退出和显式仿真对账。尚未连接 CTP。路线为先完成离线闭环，再用 CTP 验证功能与恢复，最后评估低延迟柜台和托管网络。

- [总体架构与实施计划](docs/design/README.md)
- [组合状态转换](docs/design/01-state-machine.md)
- [最小内部接口](docs/design/02-internal-contracts.md)
- [场景验收表](docs/design/03-acceptance-scenarios.md)
- [原始策略方案](docs/design/sources/strategy-v0.2.md)
- [工作记录](docs/task-memos/INDEX.md)

下一步是 P2 CTP 功能接入。原验收表 57 个场景的覆盖范围见[阶段覆盖](docs/design/03-acceptance-scenarios.md#p1实现覆盖2026-11-23)。P1 使用明确标注的仿真政策；真实柜台端到端验收、性能测量及 D01—D08 的生产业务决定均未完成。

## Ubuntu 构建与运行

依赖 C++20 编译器、CMake 3.20+；启用测试时另需 Python 3。没有外部 C++ 库，也不使用 `external/` 下的演示源码、运行配置或账户。

```bash
cd /mnt/d/workspace/personal/option-combo-arb
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Debug
cmake --build build/linux -j 2
ctest --test-dir build/linux --output-on-failure
build/linux/option_arb_replay tests/fixtures/cancel_race.events
build/linux/option_arb_sim tests/fixtures/p1/sell_synthetic.events
```

路径适用于当前 Ubuntu WSL2。独立 Ubuntu 服务器使用自己的检出路径，其余命令相同。可用 `-DOPTION_ARB_SANITIZERS=ON` 在独立构建目录启用 ASan/UBSan。测试是小规模功能与容量边界检查，不含性能压测、忙轮询、绑核、联网或发单。

## P1 单组合仿真

在 PowerShell 验证当前已构建结果（命令末尾不加反斜线）：

```powershell
wsl -d Ubuntu -- bash -lc 'cd /mnt/d/workspace/personal/option-combo-arb && ctest --test-dir build/linux --output-on-failure && ./build/linux/option_arb_sim tests/fixtures/p1/sell_synthetic.events'
```

正常示例最后为 `END state=idle gate=trading locked=0 submits=6 cancels=0`：三笔开仓、三笔平今、显式核对归零后解除组合锁。输出包含策略状态、三腿实际有符号持仓、开/平仓预占、费用、事件编号、配置版本和所用盘口序号。`SUBMIT` 是模拟端口调用，绝不代表真实下单。期货/看涨/看跌按 F/C/P 顺序输出；正持仓为多、负持仓为空。

| 可运行文件（均在 `tests/fixtures/p1/`） | 检查路径 |
| --- | --- |
| `sell_synthetic.events` | Line1 开仓、Line2=-0.5 触发退出、显式对账归零 |
| `buy_synthetic.events` | Line2 开仓、Line1=-0.5 触发反向退出 |
| `repair_then_exit.events` | F1/C1/P0 缺腿、2.8/3.0 两个快照、终态先到形成成交缺口、补齐真实剩余量后完成开平仓 |
| `partial_exit.events` | 已平 F/C 部分、连续行情只撤一次、迟到成交及重复回报、按最新价格只重报 C1/P3 |
| `unknown_submission.events` | C 提交未知，P 不调用；保留未知占用，到期仍锁定恢复，不伪造交易完成 |

全部行情、成交和核对资料均为人工夹具。模拟端口默认仅返回本地接受，不自动生成订单受理、成交或对账；`FILL` 和 `VERIFY` 必须显式提供。两个完整方向示例费用均为 53 个夹具货币单位，单独累计，不是实际手续费或利润测算。脚本未退出或处于恢复也是合法结果，由 `EXPECT` 明确断言。

### 模块与执行边界

- `QuoteCalculator`：固定五档盘口，检查价格/tick/数量/买卖倒挂/最大价差/交易状态/时效/时间戳精度及三腿交换时间差；合约需同标的同到期、C/P 同行权价且乘数配比一致。整数价量保留有理数 Line，避免均价提前取整。
- `ComboEngine`：单线程驱动 Idle → Opening/RepairingOpen/CancelingOpen → VerifyingOpen → Holding → Closing → VerifyingFlat；状态核对与账户门禁独立。三腿订单先整体预占，再在同一事件连续调用端口，任一提交失败停止后续腿，保留已提交和未知部分。
- `TradingPort`：小型进程内报单/撤单接口及状态、核对请求通知。同步调用不得回调重入核心；P1 会拒绝重入，真实 SDK 事件排队在 P2 实现。异常按可能已发送处理，不自动重发。
- `SimulatedVerification`：独立提供订单/成交/持仓/资金四类完整标志、带符号持仓、在途数量、未知标记及 cycle/revision。资料缺失不完成核对，差异进入恢复，陈旧请求结果不覆盖新事实。真实 CTP 非原子查询的协调与恢复清除逻辑仍属 P2。

P1 只处理当前模拟交易日新开的今仓，用逐笔开仓减逐笔平仓获得本组合真实数量，平仓显式使用 `CloseToday`；跨交易日事件进入恢复，不自动转昨仓。未实现完整账户资金/保证金模型，`RISK 1/0` 是夹具注入的风控许可/停开信号，不是实际保证金率计算。`RISK 0` 撤开仓单并退出已知仓位，之后恢复许可也不撤销本次退出意图。

### 明确的仿真假设

配置必须含 `simulation_only top_only` 和版本号，缺失即拒绝启动。P1 不提供生产模式或隐式生产默认值。

| 决定 | P1 的显式仿真假设 | 生产状态 |
| --- | --- | --- |
| D01 | 逐档计算信号，但仅一档足量时执行；不自动报最深档 | 多档限价政策待定 |
| D02 | 补腿 3 点按完整目标组合的当前 Line 计算；真实剩余量决定报单量 | 口径待确认 |
| D03 | 三腿序号向量去重，至少一腿更新；同时检查本地新鲜度、交换时间差和来源时间精度 | 真实来源精度与阈值待验证 |
| D04 | 夹具初次开仓/观察/撤单/退出/核对期限为 1s/0.5s/0.2s/2s/0.3s；补腿最多2轮、平仓最多3轮；每轮组合报/撤预算各30 | 全部数值仅供功能测试 |
| D05 | 退出一旦触发即保持；部分平仓后新相关 tick 撤改；零成交是否同样撤改必须以布尔参数明确选择；新报仍需有效价格和足量 | 生产退出、滑点政策待定 |
| D06—D08 | 风控许可、当日范围及显式脚本对账；完整资金、跨日、耐久日志不伪造 | 待后续实现与决定 |

执行价格保持在合约配置上下限内。没有可用价格、预算耗尽、撤单/对账超时或平仓遭拒时，保留持仓和组合锁并输出告警，不称已退出。当前历史表仍有 P0 固定容量上限，达到上限停下，不能无限循环运行。

### P1 输入格式 v1

首行为 `P1 1`，以下配置各一次，三条 CONTRACT 按 leg=0/1/2 定义 F/C/P。配置结束写 `RUN`。所有数量/价格/时间均为整数，价格须共用同一 scale，输出的 Line 是该价格单位下的分子/分母（例如 scale=10 时 `150/3` 表示 5 点）。

| 配置 | 字段顺序 |
| --- | --- |
| `COMBO` | tradingDay clockEpoch account session targetF targetC targetP |
| `CONTRACT` | leg instrument `future/call/put` underlying expiry scale tick multiplier quantityStep strike lowerLimit upperLimit |
| `QUOTES` | freshnessNs maxExchangeSkewNs maxTimestampResolutionNs maxSpread |
| `POLICY` | `simulation_only top_only` version openThreshold repairThreshold exitThreshold openingTimeout observationTimeout cancelTimeout exitTimeout verificationTimeout maxRepairs maxCloseRounds submitBudget cancelBudget repriceZeroFill |
| `FEES` | openF openC openP closeF closeC closeP（每手的夹具费用） |

运行事件为 `<单调纳秒> <操作> <字段>`。所有 bool 必须写 0 或 1，支持空行与整行 `#` 注释。`BOOK` 的接收时间来自行首、交易日/时钟域来自配置，仅是明确的模拟数据构造，不是实盘缺失字段补造。到期先于同时间输入处理，不等待新行情。

| 操作 | 字段顺序 |
| --- | --- |
| `BOOK` | leg sequence exchangeNs resolutionNs continuous bidCount [bidPrice bidQty]… askCount [askPrice askQty]… |
| `FILL` | orderRef tradeRef quantity price；其他身份从已登记模拟请求关联 |
| `UPDATE` | orderRef state cumulativeFill terminalUnfilled（未知写-1；state 与 P0 相同） |
| `VERIFY` | cycle ledgerRevision ordersComplete tradesComplete positionsComplete fundsComplete signedF signedC signedP activeOrders unknownOrders |
| `NEXT_SUBMIT` / `NEXT_CANCEL` | `local/not_sent/unknown`；覆盖下一次相应端口调用结果，可预排多条 |
| `CANCEL_FAIL` | orderRef |
| `RISK` | allowOpen（0/1） |
| `EXIT` / `ADVANCE` | 无附加字段 |
| `EXPECT` | state gate locked signedF signedC signedP fees |
| `EXPECT_ACTIONS` | submitCalls cancelCalls |

读取错误、配置非法、断言失败或结束仍有未消费的预排提交结果时进程返回非零；业务冲突/恢复本身写入轨迹，由夹具决定预期。轨迹不是生产事件日志，未实现崩溃零丢失。L1 离线文件到策略、端口、回报、核对的完整链路可重复验证；不能替代 CTP 实际订阅、报撤单、成交和查询的 L2 验收。

## P0 模块与约束

| 模块 | 当前职责 |
| --- | --- |
| `types.hpp` | 定点价格、数量、买卖/开平、账户会话订单身份、带作用域的成交身份、事件头与合约规格基础类型 |
| `OrderLedger` | 构造线程唯一读写；意图目标预算、订单预占、逐笔事实、累计量核对、冲突门禁 |
| `VirtualClock` | 显式进程时钟世代、单调时间、有限容量计时器、重置代数及旧代失效 |
| `option_arb_replay` | 读事件文件，调用账本，输出输入/结果/状态；解析、格式化与文件 IO 只用于离线驱动 |

一次订单预占不代表已发送；`local` 只表示本地接受，保持待提交状态，不能推断交易所受理。`not_sent` 只用于有可靠证据证明未提交；`unknown` 保留原单占用并锁定恢复门禁。撤单申请不释放数量，状态累计成交也不增加逐笔成交量。

可补数量为 `目标 - 唯一逐笔成交 - 仍可能成交的预占`。撤单终态累计量大于已收到的逐笔量时，暂时保留原剩余数量，缺口补齐才释放。终态之后的旧状态不能复活订单；矛盾的迟到成交仍记入实际量，超量以负可补量显式暴露。相反方向的同账户同合约有效在途单禁止同时预占。

固定容量为 64 个腿意图、128 个订单、1024 个成交身份、64 个计时器标识。历史身份不自动淘汰；满容量返回明确结果并停止或恢复。数量上界 1,000,000、正价格单位上界 1,000,000,000；编译期校验价量求和不会溢出。这些是 P0 容量和数值边界，不是生产风控参数。价格尺度、tick、乘数、合约匹配与平仓可用量检查尚待 P1/P2。

P0 意图累计量不是完整账户持仓账本，不实现今昨仓扣减、资金/保证金、完整三腿锁及退出优先级。未知归属或字段不匹配的有效成交保留原事实、置为 `halted`，不自动归属或平仓。重复成交键而载荷不同视为冲突，只保留首份账本事实，冲突输入保留在回放轨迹，等待后续人工/对账处理。

离线空账本初始为 `trading`。仅纯粹的累计/逐笔缺口可以在补齐后自行解除；提交不明、撤单失败、定时器超时、身份冲突等锁定 `recovering`，没有强行恢复交易的 API。生产启动必须另建完整对账门禁，不能复用离线启动作为已对账证明。查询协调、崩溃持久化、SDK 回调交接及重新归属都未实现，不能把当前回放当实盘恢复程序。

## 回放文件格式 v1

首个有效行为 `P0 1`，其余行为 `<单调纳秒> <操作> <字段...>`。支持空行及整行 `#` 注释，拒绝未知操作、多余字段、整数越界、时间倒退。语法错误或 `EXPECT` 失败返回非零退出码并给出行号；业务拒绝/冲突是合法事件，写入 `result`，不以进程失败替代门禁处理。

| 操作 | 字段（按顺序） |
| --- | --- |
| `INTENT` | intentId comboId account instrument `buy/sell` `open/close_today/close_yesterday` target |
| `ORDER` | account session orderRef intentId limitPrice quantity |
| `SUBMIT` | account session orderRef `local/not_sent/unknown` |
| `UPDATE` | account session orderRef `pending/working/partial/filled/canceled/rejected/unknown` originalQuantity cumulativeFill terminalUnfilled（未知写 `-1`） |
| `FILL` | account exchange tradingDay tradeScope tradeRef orderAccount orderSession orderRef instrument side openClose quantity price |
| `CANCEL` / `CANCEL_FAIL` | account session orderRef |
| `TIMER` | timerId generation clockEpoch deadlineNs |
| `DISARM` | timerId generation clockEpoch |
| `ADVANCE` / `RECOVER` | 无附加字段 |
| `EXPECT` | intentId expectedFilled expectedReserved expectedRemaining `trading/recovering/halted` |

输入标识均为离线规范化整数索引。未来适配器必须无碰撞地映射供应商原始身份，不可截断字符串或只用哈希。成交作用域不能随连接重建而变化；同一成交的实时回报与查询必须使用同一完整键。

运行时钟世代固定为 1；计时器在推进到输入时刻时先按截止时间、timerId 顺序触发，再处理该输入。相同截止时刻的撤销晚于到期。重置必须增加 generation，旧代撤销不能影响新代。所有到期动作当前仅请求恢复，不自动补单或撤单；即使无行情也可用 `ADVANCE` 驱动。

每个事件输出顺序号、虚拟时间、原输入、结果、门禁及订单事实/意图预算；相同有效文件产生逐字节一致的轨迹。CLI 测试比较两次实际进程输出并打印 SHA256。轨迹是离线诊断文件，不具备生产逐单落盘或崩溃零丢失保证。核心当前使用固定数组线性查找，未作延迟承诺；后续可在契约测试保护下替换索引结构。
