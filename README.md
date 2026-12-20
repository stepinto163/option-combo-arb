# Option Combo Arb

- [投资人系统架构图](docs/investor-reports/system-architecture/架构说明.html) · [讲解说明与图片下载](docs/architecture/investor-system-architecture.md)

- [VeighNa桌面与Linux远程管理](docs/veighna-terminal.md)：委托、成交、持仓、资金及撤平控制；历史/易达公共测试切换、远程报撤开平和资金核对；私人实盘另验。
- [VeighNa源码fork与接入设计](docs/design/veighna-terminal-assessment.md)：保留Linux C++交易核心，上游历史与个人终端分支独立维护。

- [历史市场统一启动、配置与验收](docs/testing/historical-market.md)：历史行情和模拟柜台共用策略及交易路由，支持独立资金与账本核验。
- [策略工作台启动与使用](docs/management-gui.md)：本机Web界面、历史回放、订单/资金/对账，以及暂停、撤单和退出控制；真实柜台按钮仍待验。
- [策略Web管理界面设计](docs/design/strategy-management-gui.md)：功能架构及后续扩展边界。
**文档导航：[可搜索浏览器目录](docs/index.html) · [全部文档及用途说明](docs/DOCUMENTS.md)**

个人公开仓库：[stepinto163/option-combo-arb](https://github.com/stepinto163/option-combo-arb)。保留代码、测试、小型夹具、文档及回测报告；`data/`原始行情、`external/`外部资料/账户配置、`build/`编译和本机产物不上传。克隆后运行历史数据回测需自行在本机准备对应行情及SDK，仓库不包含账户凭据。

个人期权组合套利项目，独立于 FICC 与 Great Wall。项目目录为 `D:/workspace/personal/option-combo-arb`，拥有独立 Git 仓库，不继承 FICC 的产品发布、命名或公司工作档案流程。

已实现订单账本、单组合仿真及账户级仿真：ATM 五档竞争、多指数共享预占、超限减仓、跨交易日核对和平昨退出。接入层已有：CTP 6.7.7 Linux只读连接探针、回调队列与查询完整性检查；CTP真实交易验收和生产账本恢复尚未完成。已新增CTP/易达统一原生交易及行情接口，易达公共测试报撤单、开平成交与归零通过。源码现按完整策略职责组织，早期P0/P1/P3仅作为历史阶段和旧事件协议名称。仿真通过不表示已完成生产验收。

- [总体架构与实施计划](docs/design/README.md)
- [运行架构、品种组合与多通道](docs/architecture/runtime-architecture.md)
- [统一配置与双通道启动命令](docs/runtime-channels.md)：只改配置选择CTP／易达，默认观察模式；公共易达自动执行另有显式测试入口。
- [真实柜台对账与公共环境自动执行](docs/testing/live-broker-reconciliation.md)：统一启动器3报1撤2成交并核对归零，股指三腿因公共环境缺合约仍待验。
- [多品种与CTP／易达双通道实现](docs/design/multi-product-multi-channel.md)
- [易达公共环境报单、撤单、成交验收与运行命令](docs/testing/yd-public-execution.md)
- [当前架构与源码导读](docs/architecture.md)
- [易达SDK接入与风控静态评估](docs/design/yd-sdk-assessment.md)：原生C++接口、五档行情缺口、席位/流控、三腿执行与生产验证边界。
- [易达接入现状调研与遗留问题清单（2026-12-20）](docs/design/yd-integration-open-items-2026-12-20.md)：当前接入路径、`YD-GAP-01`—`YD-GAP-17` 遗留问题点及阶段依赖草案，作为后续优化排期的共同索引。

**WorkBuddy 会话成果物（专属目录 `docs/workbuddy/`，文件统一 `wb-` 前缀，与 Codex/ChatGPT 成果物区分）**

- [WorkBuddy 项目评估与统一待办（2026-12-20）](docs/workbuddy/wb-project-assessment-2026-12-20.md)：交易侧（易达接入/执行链路）与投研侧（回测/报告）两份评估的整合版，含统一 `WB-TODO-01`—`WB-TODO-14` 清单、依赖链、周一易达确认清单与关键假设参数释义。
- [WorkBuddy 成果物目录说明](docs/workbuddy/README.md)：归属、命名约定、分支与工作目录边界、落盘规则。
- [2025／2026逐笔开仓经济账单](docs/testing/opening-economics.md)：150万元、3%借款，87笔持有到期的成本覆盖与资金明细。
- [手动运行：配置、编译、回测与生成报告](docs/manual-backtest.md)
- [持续低深度容量压力：配置、运行与验证边界](docs/testing/depth-capacity-stress.md)
- [2025年波动行情：选样、合约适配与运行](docs/testing/2025-volatile-periods.md)
- [2025年全部已录制行情：四段41日及运行](docs/testing/2025-all-recorded.md)
- [2025全年日历数据：五段243日及运行](docs/testing/2025-full-calendar.md)
- [IM2506单份开仓对照](docs/reports/2025-IM2506-rolling-single-unit/report.html)：当前150万元配置每次最多1份；42次归零、扣费扣息净25,068.10元，保留原多份结果。
- [滚动对边跨区间验证](docs/reports/rolling-opposite-cross-period/report.html)：同参数依次验证2026与2025其余合约段，各段状态与净收益、周转、未平仓。
- [滚动对边目标策略说明](docs/design/rolling-opposite-strategy.md)：方向、历史目标、成本公式、逐笔锁定及跨区间验证口径。
- [IM2512滚动对边目标与动态开仓门槛](docs/testing/rolling-opposite-study.md)：最近5交易日逐分钟更新，单笔平仓目标锁定，支持负门槛反向开仓，不定时强退。
- [IM2512退出规则与资金周转对照](docs/testing/exit-schedule-study.md)：固定−4、分时强退、仅分时放宽三组，150万元/3%，含逐笔开平仓与资金指标。
- [IM2512入场筛选实验：规则、配置与运行](docs/testing/entry-filter-study.md)
- [2026年20日150万元7/−4价差区间图](docs/testing/period-spread-analysis.md)：10个固定行权价，标注原68周期报单/成交/撤单及开平仓。
- [价差K线与开平仓标记](docs/testing/spread-candles.md)：保留分钟极值，缩放细化周期，悬停显示决策精确时间。
- [Line3价差中轴与交易方向](docs/testing/spread-midpoint.md)：同量合成/实际期货中间价差，支持隐藏原两条线独立观察。
- [2025全年双向价差交互图](docs/testing/year-spread-analysis.md)：243日、40种实际交易组合，按合约/行权价/份数切换与事件定位。
- [IM2512双向价差与震荡区间分析](docs/testing/spread-range-analysis.md)：59日固定K7400，开平标记、单日全点、历史分位与事后变点。
- [150万元固定点差比较](docs/reports/2026-05-11-to-06-05-spread-study-1.5m/report.html)：六组训练、最后一周检验与连续20日；7/−4提高周转，但最后一周净收益落后，保留默认策略。
- [7/−4候选独立完整报告](docs/reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/report.html)：150万元、3%年息、0.5ms，68个周期归零，含开平明细与资金账单。
- [编码与中文注释规范](docs/coding-guidelines.md)
- [P2 CTP接入与只读验证命令](docs/p2-ctp.md)
- [高频Level-2行情输入契约与验证范围](docs/market-data.md)
- [IM2606/MO2606历史五档盘口评估与审计命令](docs/testing/tick-data-evaluation-2026-11-30.md)
- [历史CSV周回测：运行命令、撮合假设与实际报告](docs/backtesting.md)
- [资金、融资、压力保证金与一次开多份](docs/capital-and-sizing.md)：100万元默认账户及400万元多份验证报告；分批增仓尚未实现。
- [10ms概率成交模型：前后盘口、损失权重及逐笔证据](docs/probability-execution.md)
- [组合状态转换](docs/design/01-state-machine.md)
- [最小内部接口](docs/design/02-internal-contracts.md)
- [场景验收表](docs/design/03-acceptance-scenarios.md)
- [可筛选测试覆盖矩阵（离线HTML）](docs/testing/coverage.html)
- [原始策略方案](docs/design/sources/strategy-v0.2.md)
- [工作记录](docs/task-memos/INDEX.md)

下一步确认账户环境并验收P2真实只读链路，继续实现报撤单、真实对账恢复，并确认 D01—D08 的生产口径。原验收表 57 个场景的覆盖范围见[阶段覆盖](docs/design/03-acceptance-scenarios.md#p3仿真覆盖2026-11-23)。P1/P3 使用明确标注的仿真政策；真实柜台端到端验收及性能测量均未完成。

2026-11-26热点复查：主/备双通道已连接，独立Windows行情登录成功；Linux探针被行情登录响应request_id=0与1001不匹配阻塞，仍未取得运行价格。行情核心新增默认严格Level-2门禁，核对来源/会话、发布周期、完整性及既有时间规则；生产周期未确认时不放行。P1/P3显式保留离线模拟，不代表真实Level-2。新增Q11—Q15，当前矩阵62条；[行情契约](docs/market-data.md)列明真实数据和端到端未验范围。

## Ubuntu 构建与运行

### 交易员控制台报告

P0/P1/P3的每份事件脚本默认先打印测试目的：`TEST CASE`（名称）、`Why needed`（为什么需要）、`Trading situation`（哪种交易情况）、`Expected`（要验证的结果）。内容直接来自事件文件版本头之后的`# TEST:`、`# WHY:`、`# USE_CASE:`、`# EXPECTED:`注释，新增脚本也按此填写；没有说明的自定义文件显示未指定，不根据文件名猜测。预期是测试目标，不代表已通过；后续事件、断言与退出码才是执行证据。

在Ubuntu SSH会话中查看示例：

```bash
cd /mnt/d/workspace/personal/option-combo-arb
./build/linux/option_arb_sim tests/fixtures/p1/repair_then_exit.events
```

覆盖全局请直接用浏览器打开[测试覆盖矩阵](docs/testing/coverage.html)：按模块、覆盖状态或关键字筛选62条验收场景，展开预期、查看具名测试/脚本及剩余缺口。页面另列10份脚本的目的，来源与控制台完全一致。L1检查存在、L1局部检查、尚未实现分开显示；真实链路完整验收及L3仍未完成，页面不声称最新运行通过率或全组合覆盖率。

维护时先在[验收基线](docs/design/03-acceptance-scenarios.md)新增规则/边界场景，再在`tests/coverage.json`关联证据或写明缺口，然后运行`python3 tools/render_test_matrix.py`更新页面。CTest的`coverage_matrix`检查基线编号是否遗漏、函数是否仍登记执行、脚本是否有关联且目的完整、生成页面是否过期。映射检查只防止登记漂移，不能自动证明业务断言充分；仍需人工复核方向、阶段、成交数量、回报顺序、行情和账户时段的风险组合。最新执行结果看CTest实际日志。

`option_arb_sim`（P1单组合）和`option_arb_portfolio`（P3账户级）默认输出易读的英文交易员报告，也可显式指定`--report`。按行情输入、开仓方向、三腿报单、逐笔成交、持仓/预占、核对与最终结果展示；价格转换为指数点，期货/看涨/看跌明确标记为`FUTURE/CALL/PUT`，持仓正数为多头、负数为空头。时间仅为回放时间，不代表执行延迟。

```powershell
wsl -d Ubuntu -- bash -lc 'cd /mnt/d/workspace/personal/option-combo-arb && ./build/linux/option_arb_sim tests/fixtures/p1/sell_synthetic.events'
```

查看补腿、迟到成交与撤改过程，将文件换成`tests/fixtures/p1/repair_then_exit.events`；查看跨日平昨，运行`./build/linux/option_arb_portfolio tests/fixtures/p3/overnight_exit.events`。

报告中`accepted locally`只表示本地提交接受，不能当成成交；`Reserved`是订单合约数量预占，不是保证金。重复成交明确标记为未重复计入；未知提交、缺失回报、未核对归零及强退未完成均保留`UNFINISHED`。账户级报告额外显示交易日/时刻、资金快照、未反映的本地保证金预占、停开状态和退出截止超限。

开平仓原因直接来自核心执行判断的同一次估值，先于对应报单显示，不从事后盘口猜测：

```text
OPEN CHECK
  Formula: K + Call bid - Put ask - Future ask
  4000 + 110 - 100 - 4005 = 5 points
  Compare: 5 >= 5 -> MET
CLOSE CHECK
  Formula: Future bid - (K + Call ask - Put bid)
  4004 - (4000 + 103.5 - 99) = -0.5 points
  Compare: -0.5 >= -0.5 -> MET
EXIT REASON: reverse spread reached the current exit threshold
```

`NOT MET`明确表示没有达到条件；补腿报告显示观察次数、已用轮数、撤单后重算及完整目标组合口径。价格不足、过期等情况下显示计算不可用，不补零。跨日阈值变化打印旧值和实际新值；人工EXIT、账户STOP、资金超限、开仓/观察超时、拒单/未知提交、补腿失败、定时强退分别记录原因，不误称为价差达标。账户报告代入已用、冻结、本地及新增预占、权益与上限，显示占用比例比较。公式中价格为对应数量的加权价格；需要多档时明确标记，显示小数最多四位，交易比较仍使用精确整数/有理数。

仅在持仓归零、组合解锁、账本正常且全部周期累计买卖量一致时，根据实际唯一成交价格、数量和合约乘数列出分腿及合计毛收益；不把现金流直接当未平仓收益。P1费用为夹具约定单位，报告保留最近周期的原始费用数量，与覆盖全部周期的毛收益分别标明，不擅自相减或声称净利润。真实手续费、融资及CTP链路仍未接入。

原始轨迹逐字节保持兼容，调试或原有日志解析请在文件参数前加`--trace`：

```bash
./build/linux/option_arb_sim --trace tests/fixtures/p1/sell_synthetic.events
./build/linux/option_arb_portfolio --trace tests/fixtures/p3/overnight_exit.events
```

以下旧章节中的`END ...`、`offset=...`等机器字段均指`--trace`模式。P0的`option_arb_replay`默认在原始账本调试输出前增加目的头部；它不是完整策略交易员演示。三个CLI均可用`--trace`跳过说明并保留旧机器轨迹，例如`./build/linux/option_arb_replay --trace tests/fixtures/cancel_race.events`。文本格式化仅编入离线支持库；核心的定长决策证据及默认空回调保持原状，策略阈值、报撤行为和风控判断保持不变。此观察接口并非延迟测量，尚未做生产性能验收。

依赖 C++20 编译器、CMake 3.20+；启用测试时另需 Python 3。没有外部 C++ 库，也不使用 `external/` 下的演示源码、运行配置或账户。

```bash
cd /mnt/d/workspace/personal/option-combo-arb
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Debug
cmake --build build/linux -j 2
ctest --test-dir build/linux --output-on-failure
build/linux/option_arb_replay tests/fixtures/cancel_race.events
build/linux/option_arb_sim tests/fixtures/p1/sell_synthetic.events
build/linux/option_arb_portfolio tests/fixtures/p3/overnight_exit.events
```

路径适用于当前 Ubuntu WSL2。独立 Ubuntu 服务器使用自己的检出路径，其余命令相同。可用 `-DOPTION_ARB_SANITIZERS=ON` 在独立构建目录启用 ASan/UBSan。测试是小规模功能与容量边界检查，不含性能压测、忙轮询、绑核、联网或发单。

## P3 账户级仿真

在 PowerShell 验证当前构建及跨日示例：

```powershell
wsl -d Ubuntu -- bash -lc 'cd /mnt/d/workspace/personal/option-combo-arb && ctest --test-dir build/linux --output-on-failure && ./build/linux/option_arb_portfolio tests/fixtures/p3/overnight_exit.events'
```

预期结束：`END active=0 gate=trading reduce_only=0 final_incomplete=0 submits=6 cancels=0`。平仓动作应有三条 `offset=close_yesterday`，费用从开仓后的16变为32个夹具货币单位；若同日平仓，同一费用夹具的往返合计为53。仅展示已配置费用的计算，不代表实际费率或利润。

| 文件（`tests/fixtures/p3/`） | 完整输入链路与预期 |
| --- | --- |
| `competition_and_risk.events` | 五个行权价选择价差最高的候选3，第二指数选择8；账户90%超限时先平浮盈较高的3，等待新资金快照降至70%再显式恢复；最后人工停开平8。结束无组合锁，`reduce_only=1` 是停开指令保留，不是失败 |
| `overnight_exit.events` | 星期五到下一个列明的交易日，全部候选独立核对后整体切日；第二持有日10:30的-1.0点触发平昨，核对归零解锁 |
| `forced_exit_unavailable.events` | 第二持有日14:50强退，但无新价格；14:55仍保留真实仓位/组合锁，`final_incomplete=1`、`gate=recovering`，不伪造平仓 |

### 账户与候选架构

`PortfolioEngine` 同线程管理一个共享 `OrderLedger`，最多3个指数、每指数5个候选，账户同时最多2个组合。候选在启动时创建，各自复用 P1 的报价与组合状态机。身份加入候选命名空间，同一账户会话的本地订单号不会碰撞；未知订单或账本冲突阻止整个账户继续新报单。独立 P1 驱动仍使用原身份和行为，回放摘要保持一致。

ATM 使用时段开始后首次观察到的有效期货成交价，以配置的100点间距四舍五入（半点向上），一天冻结一次；不能从盘口中点推测第一笔成交。只选择 ATM±200、±100、0 范围内已配置且报价有效的行权价。一个指数只允许一个组合锁；候选按当前可执行 Line 比较，同分优先较低行权价，再按登记顺序。跨指数预算竞争按指数登记顺序处理。真实接入必须验证09:30首笔数据的覆盖范围，不能把本模式的“首次观察”当作无缺口行情证明。

在资金不足、行情无效、交易时段外、接近当日停止开仓时间、缺少ATM或已有组合锁时不启动。账户级报撤预算与 P1 每轮预算同时生效；一批报单先检查共享发送预算，不能每个候选独立消费同一份额度。1:3:3 与 1:2:2 由合约乘数校验，后者有独立功能测试；演示配置使用两个人工指数的1:3:3，不是实际合约清单。

### 资金快照与减仓

仿真金额统一为分，以下是显式测试口径，尚未确认为生产 D06：

```text
占用 = margin_used + frozen_open + 未被该快照覆盖的本地组合预占
超限 = 占用 × 10000 > equity × utilization_limit_bps
```

`margin_used` 和 `frozen_open` 不得重复包含同一金额。每次组合预占都有候选/周期身份；快照中的 `reflected_cycles` 明确哪些预占已进入上面两项，避免重复计入，也不能在资金回报尚未覆盖时提前释放。预占仅在实际归零并独立核对、组合锁解除后释放。恰好80%允许，超过80%停开；评估新组合时把其预占一并计入。

超限先取消未完成开仓，再在完整持有的组合中按可平盘口估算浮盈，从高到低选择一个退出。估值使用多仓买一/空仓卖一、实际逐笔开仓成本及合约乘数，换算到共同货币尺度，不扣手续费；缺量、陈旧或不配对行情不当作零浮盈，不猜选。第一组合归零后，必须等更新的资金快照确认仍超限，才处理下一组合。风险降下来也需显式 `RESUME`，不能被普通报价自动解除停开。

### 跨日与退出时段

交易日计数按配置日历索引，不按自然日相减。离线配置列出2026-11-20、2026-11-23、2026-11-24，用于验证周末不增加持有日；这不是已核验的真实交易所日历。切日前所有候选必须为 Idle/Holding，四类核对完整，cycle/revision/持仓一致且无在途/未知单；先全部预检再统一应用。缺腿、退出在途、未核对、未知订单或第三持有日均不允许直接跨日续作。

切日后清空行情、ATM与资金快照，保留成交账本、组合锁、持仓与累计费用；跨日重复成交依完整 TradeKey 去重。持仓转为平昨，另一个指数当天新开仓仍平今，测试覆盖同账户两种开平标志及不同费率。**同一合约同时混有策略外今昨仓、部分组合跨日及重启恢复仍禁用**，不自动接管外部头寸。

| 持有阶段 | 配置的退出线 |
| --- | --- |
| 第一天 | -0.5点 |
| 第二交易日至10:30前 | -0.5点 |
| 10:30起 | -1.0点 |
| 13:30起 | -1.5点 |
| 14:30起 | -2.0点 |
| 14:50起 | 请求退出，不等待价差 |
| 14:55仍有锁/仓位/在途 | 明确退出未完成，恢复门禁及告警 |

虚拟时间可独立推进，没有新 tick 也会触发强退。退出仍要求有效价格、足量盘口和真实回报，不保证14:55必然成交。第一天不会提前套用第二天的放宽阈值。

### P3 仿真输入

首行必须显式写 `P3_SIM 1 synthetic_p3_v1`。该命名配置只编入离线驱动，定义在 `src/simulation/portfolio_profile.cpp`，输出列明选用的配置及候选；核心仍接收显式 `PortfolioPolicy` / `CandidateConfig`，不存在生产默认参数或真实账户。候选编号1—5属人工指数1，6—10属指数2；各组行权价3800至4200，scale=10。此 CLI 仅接受命名人工配置，任意真实配置导入与柜台能力映射留待 P2。

每行格式为 `<交易日> <当地时刻秒数> <单调纳秒> <操作> ...`，日期与单调时间不能隐式跨域比较。秒数如09:30=34200、14:50=53400。注释以整行 `#` 开始，布尔值为0或1。行情/成交全部由脚本提供；核对证据不从核心自动复制。

| 操作 | 字段 |
| --- | --- |
| `BOOK` | instrument sequence exchangeNs resolutionNs bidPrice bidQty askPrice askQty（CLI一档；核心仍支持P1五档类型） |
| `TRADE` | underlying firstObservedFuturePrice |
| `FUNDS` | sequence equity marginUsed frozenOpen complete reflectedCount [candidate cycle]… |
| `FILL` | candidate localOrderRef tradeRef quantity price |
| `UPDATE` | candidate localOrderRef `working/canceled/filled/rejected` cumulativeFill |
| `VERIFY` | candidate cycle revision ordersComplete tradesComplete positionsComplete fundsComplete signedF signedC signedP activeOrders unknownOrders |
| `ROLL_PROOF` | candidate nextTradingDay 后接上述 cycle/revision 与核对字段；每个候选均要提供 |
| `ROLL` | feeVersion；行首交易日为新日，全部证据通过才切换 |
| `ADVANCE` / `STOP` / `RESUME` | 无额外字段 |
| `NEXT_SUBMIT` | `local/not_sent/unknown`，显式覆盖下一次模拟提交结果 |
| `EXPECT` | candidate state gate locked signedF signedC signedP fees |
| `EXPECT_ACCOUNT` | activeCombos reduceOnly unreflectedMargin finalIncomplete |
| `EXPECT_ACTIONS` | submitCalls cancelCalls |
| `EXPECT_ATM` | underlying price |

切日核对、估算保证金和每手费用均是已标识的仿真假设。P3 的生产完成条件尚不满足：仍需确认 D01—D08、真正的资金/冻结/权利金口径、费率/日历/到期限制、SDK字段语义、非原子查询和持久恢复。没有真实CTP或低延迟验收结果。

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
