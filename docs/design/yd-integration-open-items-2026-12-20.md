# 易达接入现状调研与遗留问题清单（2026-12-20）

> **文档用途**：固化一次会话调研的结果，作为后续「按遗留问题点排期优化」的共同索引。每个问题点有稳定编号 `YD-GAP-NN`，讨论和提交时可直接引用编号。
> **调研日期**：2026-12-20。**代码基线**：`e9816ac`（`main` 与 `workbuddy/option-arb-dev` 同点）。
> **范围**：主仓 `option-combo-arb` 中易达 SDK 的接入现状，以及由此暴露的系统级缺口。终端仓 `option-arb-terminal` 只作为验证链路的环境证据，不在本文展开。
> **方法**：静态核对源码、CMake 开关、配置与随包文档；查阅 `ydClient_1_502_53_98/ydClient/ydAPI_c++/yd_c++_api_programming_guide.pdf`（中文，215 页）。**本次没有改动代码、没有连接真实柜台、没有做性能或延迟测量**。
> **边界**：文中「建议优先级／阶段」是排期输入草案，**不是已确认的生产规则**，需用户拍板；涉及性能试验、绑核、真实交易与托管部署的条目须按 `AGENTS.md` 另行授权。

---

## 1. 一句话结论

当前实现是**易达原生 C++ 扩展接口 `YDExtendedApi` + 上行 TCP + 下行 TCP 回报／TCP 一档行情**这一套，是全包里最保守的组合；`ydCTP` 兼容层、裸协议、UDP 上行、XTCP **均未实现**，其中前两项属于评估文档已明确的有意留白。低延迟协议优化、组合保证金能力、独立五档行情源、多套柜台资金口径，构成后续优化的主体。

## 2. 当前接入路径（已落地的事实）

| 环节 | 证据（文件:行） | 事实 |
| --- | --- | --- |
| 编译 | `CMakeLists.txt:96-115` | 要求 `${OPTION_ARB_YD_ROOT}/include/ydApi.h`，导入 `linux64/yd.so`／`win64/yd.dll`。是**原生 `ydApi.h`**，不是 `ThostFtdc*` |
| 加载 | `src/runtime/yd_session.cpp:130-142` | `SdkLibrary` dlopen → `getYDVersion()` 强校验 `1.502.53.98` → `makeYDExtendedApiFromConfig` → `startExtended(&listener_, &listener_)` |
| 回调 | `src/runtime/yd_session.cpp:27,37-92` | `Listener : YDListener, YDExtendedListener`，共 11 个 `notify*`，只复制数据入有界队列，由核心线程消费 |
| 上行协议 | `src/runtime/yd_session.cpp:303-310`；`apps/yd_public_execution_main.cpp:454-456` | `TradingProtocol=TCP` **硬编码在配置字符串里**；`TradingServerTimeout=10`、`TCPTradingCPUID=-1` |
| 下行 | 同上 | `ConnectTCPMarketData` 按请求开关、`TCPMarketDataTimeout=10`、`TCPMarketDataCPUID=-1`、`ReceiveUDPMarketData=no`、`RecalcMode=off`、`TimerCPUID=-1` |
| 报单 | `include/option_arb/adapters/yd/execution_channel.hpp:12-22`；`src/adapters/yd/execution_channel.cpp:97-103` | `ApiTransport::insert` → `api_.insertOrder(&order, instrument)`，`cancel` → `cancelOrder`。`YD_ODT_Limit`、`YD_CS_Any`、`UserRef` 由 `yd_session.cpp:345` 固定为 718，`OrderRef = ++next_ref_` |
| 行情 | `include/option_arb/adapters/yd/market_channel.hpp:9-15`；`execution_channel.hpp:85` | `api_.subscribe(&instrument)` → `YDMarketData` → `market_book` 只填一档；源码注释「SDK前置行情确为一档；只填一档，不对其声明Level-2能力」 |
| 账户口径 | `src/runtime/yd_session.cpp:71,230-301,358` | `notifyExtendedAccount` 只更新 generation；`YdSnapshotWorker` 主动查 `YDExtendedAccount` 快照，`publish_snapshot` 合并队列事件后交给核心 |

**路径文字版**：

```
交易所前置 ──(一档前置行情)──> ydServer ──TCP行情──> Listener.notifyMarketData
                                                      └─> 有界队列 ─> yd::MarketAdapter ─> Book(一档)
策略核心 ─> ExecutionRouter ─> yd::ExecutionAdapter ─> ApiTransport.insertOrder ──TCP──> ydServer
回报/成交/账户 ──TCP回报──> Listener.notify* ─> 有界队列 ─> 核心线程 ─> OrderLedger / 快照
```

**明确不是哪几套**（避免后续重复确认）：

- 不是 `ydCTP`：`docs/design/yd-sdk-assessment.md:9` 写死「不以 ydCTP 作为生产目标，不先做裸协议优化」；`docs/runtime-channels.md:61`「不把易达提供的CTP兼容库当原生CTP验收」。CTP 侧用的是真 CTP 6.7.7 原生 SDK，是另一条可选通道。
- 不是裸协议、不是 UDP 上行、不是 XTCP：评估文档第 48-50 行只把它们列为「生产可评估」的后续项，代码里无对应实现。
- `tools/yd_public_readonly_probe.cpp` 用 `makeYDApiFromConfig`（基础 `YDApi`），是**独立只读探针**，不是主链路。

## 3. 已验证到哪一步（本文的证据基线）

| 项 | 结果 | 出处／时间 |
| --- | --- | --- |
| Windows／MSVC 公共测试 | `118.190.175.212:41600`，cu2701 单手，**3 报单、1 撤单、2 独立成交、账本归零、退出码 0**；无队列丢失、无断线、销毁完成 | `docs/testing/yd-public-execution.md:15`，12-19 |
| Linux／WSL 构建 | `cmake --build build --parallel 4` 退出 0，**31 个 target 全 Built、0 重编译、无 error／warning**；`Debug`、`OPTION_ARB_YD=ON`、`OPTION_ARB_CTP_EXECUTION=ON`，cmake 4.2.3 / g++ 15.2.0 | 12-20 本会话实测 |
| 回归测试 | `ctest --output-on-failure --parallel 4` → **32/32 通过**，5.88s | 12-20 本会话实测 |
| 运行链路 | 管理服务 8789、SSH 回环 2223、Windows 转发 8790 均 LISTENING；桌面终端窗口已起；历史回测 `20261220-104333-e7215c1c` 完整跑完 5 日（38 报单／40 成交／权益 1,502,813.58） | 12-20 本会话实测 |
| 公共测试合约限制 | 公共环境无 IF/IO、IH/HO、IM/MO，**股指三腿真实验收仍受阻** | `docs/testing/live-broker-reconciliation.md` 及 `docs/task-memos/INDEX.md` |

⚠️ 上述均为公共测试环境／历史回放／本机构建证据，**不能替代真实柜台端到端验收**，也不能作为延迟达标结论（AGENTS.md：回放/模拟不能替代真实通道端到端结果；性能试验须明确授权）。

## 4. 遗留问题点清单（排期主体）

编号稳定，便于后续引用。优先级列是**建议、待确认**：P0 = 口径/正确性前置，P1 = 功能闭环，P2 = 能力/性能优化。

### A. 协议与执行链路

| 编号 | 问题点 | 影响 | 建议改动点 | 前置条件／风险 | 建议 |
| --- | --- | --- | --- | --- | --- |
| YD-GAP-01 | `TradingProtocol=TCP` 硬编码在 `sdk_config()` 字符串，INI 无协议选项；UDP／XTCP 均无实现 | 无法在不改代码的前提下评估低延迟上行；实际生效协议也无法观测 | 把协议、超时、CPUID 提升为配置项；增加「实际生效协议」日志；UDP 分支单独处理 | 手册：UDP 在调用线程发送、无独立发单线程需自行绑核；回报仍走 TCP，**没有回报时不能认定未发出、不能换新编号重发**；UDP 未开放时 `insertOrder` 可能直接返回 false；XTCP 未开启会降级 TCP | P2 |
| YD-GAP-02 | `ydCTP` 兼容层、裸协议未实现 | 无 | **已决策不做**，无需排期；仅保留结论避免重复讨论 | 评估文档已明确「不以 ydCTP 作为生产目标，不先做裸协议优化」 | — |
| YD-GAP-03 | 席位与性能参数未优化：`YD_CS_Any`（`execution_channel.cpp:97,122`）、CPUID 全 -1、`TCPMarketDataTimeout=10`（select 模式）、无指定席位／优选／绑核 | 无法评估或利用席位优选、堵单与同前置压制效应；性能上限未知 | 配置化 `ConnectionSelectionType`／CPUID／超时；席位优选结果上报与指定席位按手册验证 | **绑核与性能试验须明确授权**；柜台是否开放专属席位需经纪商确认 | P2 |
| YD-GAP-04 | `Listener` 未订阅 `notifyMissingOrder`；无撤单超时重撤策略 | 超时未知单只能在主席柜台人工核对；撤单失败回报按 SDK 说明不可作为策略依赖 | 增加 `notifyMissingOrder` 回调与人工核对告警；自建超时重撤状态机 | 手册明确「撤单失败回报不可作为策略依赖」「超时未知单由 `notifyMissingOrder` 通知，只有经纪商管理员能撤」。现有 `live_trading.cpp:203`、`combo_engine.cpp:236` 已正确做到「结果不明禁止重发」，**不要改成自动重发** | P1 |
| YD-GAP-05 | 未使用 `OrderRef` 单调性／`YDOrderGroupID`／`insertMultiOrders`（最多 16 张）／`checkAndInsertOrder` 中的 OrderRef 覆写处理 | 报单组与批量能力未评估；若将来用 `checkAndInsertOrder`，它「会自行生成并覆盖 OrderRef」 | 若引入批量或本地检查，先按 `docs/design/yd-sdk-assessment.md:35,52` 建立实际编号映射 | 批量不保证原子成交、不保证性能更优；柜台逐张独立处理 | P2 |

### B. 风控与资金口径

| 编号 | 问题点 | 影响 | 建议改动点 | 前置条件／风险 | 建议 |
| --- | --- | --- | --- | --- | --- |
| YD-GAP-06 | 只用普通 `insertOrder`，未用 `checkAndInsertOrder`；`RecalcMode=off`，API 不重算保证金／持仓盈亏 | **柜台侧事前风控是唯一验资点**；本地无预检，拒单只能在回报后处理 | 先做「本地预检 + 柜台拒单处理」的双层设计，再决定是否启用 `checkAndInsertOrder`／`RecalcMode=auto|subscribeOnly` | 评估文档第 35、39 行：本地检查通过仍可能被柜台拒绝（刷新时点、其他连接、柜台独有规则）；`checkAndInsertOrder` 覆盖 OrderRef；`auto` 模式自动订阅但不推 `notifyMarketData`，需自行再订阅 | P1 |
| YD-GAP-07 | 账户口径靠 `YdSnapshotWorker` 主动快照 + generation 比对，非柜台同源实时账本 | 高资金利用率下可能出现「API 显示够、柜台因资金不足拒单」；`Available` 不含持仓亏损，需用 `usable()`／`canUse()` 口径 | 对齐 `YDExtendedAccount::usable()`；建立拒单与柜台日志核对流程；把 `notifyUpdateMarginRate` 纳入调保链路 | 手册 4.2 / 4.9：查拒单要经纪商拉柜台日志，日志里的 `Available` 要再扣 `PositionProfit` 亏损部分 | P1 |
| YD-GAP-08 | 多套柜台／`MaxMoneyUsage` 资金切割／固定扣减／`EnvID`／管理席位，均未纳入策略侧配置或核对 | 若账户实际开在多套柜台，验资口径和调拨方式可能整体错位 | 部署前向经纪商确认四项（见 §6）；策略侧记录账户所在柜台与席位类型 | 手册 4.1：经纪商若已拆资金，`MaxMoneyUsage` 必须保持 100%；同交易所多套管理席位柜台的动态权益是同一份数据的两份视图，**不能相加** | P1 |

### C. 组合业务能力

| 编号 | 问题点 | 影响 | 建议改动点 | 前置条件／风险 | 建议 |
| --- | --- | --- | --- | --- | --- |
| YD-GAP-09 | 三腿是三笔普通限价单；全仓零使用 `insertCombPositionOrder`／`autoCreateCombPosition`／`getCombPositionMarginSaved`／`canUseCombPositionDef` | 未利用易达柜台侧的组合持仓与组合保证金优惠（大边、SPBM/RCAMS 等）；组合持仓/解组能力留白 | 先按柜台/交易所确认可用组合类型，再评估「策略侧组合规格 ↔ `YDCombPositionDef`」映射 | 评估文档第 69 行明确「组合持仓管理接口不能被当成三腿原子套利单」；`autoCreateCombPosition` 仅 DCE/GFEX；组合优惠会改 `Margin`/`ExecMargin` 进而改可用资金 | P1 |
| YD-GAP-10 | 未用 `YD_YOF_*` 高级 OrderFlag（组合、合并行权、备兑、标的冻结、做市商报价 `insertQuote` 等）；`combo_spec()` 只在策略侧构造组合规格 | 期权全链路能力未评估 | 按策略实际需要的业务逐项评估，不为覆盖而覆盖 | 属业务扩展，需先明确策略范围 | P2 |

### D. 行情能力

| 编号 | 问题点 | 影响 | 建议改动点 | 前置条件／风险 | 建议 |
| --- | --- | --- | --- | --- | --- |
| YD-GAP-11 | 易达下行只有一档前置行情，源码已明确不声明 Level-2 能力；**独立中金所 IM/MO 五档行情源未接入** | 卡住套利信号源；`docs/market-data.md` 的高频 Level-2 输入契约与五档门禁无真实数据源 | 按评估文档第 58-61 行目标结构接独立五档源 → 行情适配器 → 单写者核心；易达一档只留作保证金/盈亏与备用 | 手册 3.1.3.3 / 8.1 明确「均不是高速行情」「请联系经纪商接收组播行情」；8.2 组播服务仅 SHFE/INE 二代，**不覆盖中金所** | P0（前置） |
| YD-GAP-12 | 两套行情的时戳口径未分开处理：易达 `YDMarketData::TimeStamp` 是交易所切片毫秒，本地用 `getYDNanoTimestamp` | 混用会产生错误的延迟/顺序判断 | 适配器层分别标注时戳语义，核心内统一到一种口径 | 与 YD-GAP-11 同批做 | P1 |

### E. 文档与验证口径

| 编号 | 问题点 | 影响 | 建议改动点 | 前置条件／风险 | 建议 |
| --- | --- | --- | --- | --- | --- |
| YD-GAP-13 | 口径滞后：`docs/testing/yd-public-execution.md:48`「本轮WSL启动超时，尚未验证Linux构建和运行」；`docs/runtime-channels.md:80`「本轮未实际完成Linux构建/运行验收」、`:133`「Linux平台…尚未验收」 | 与实际状态（Linux 编译 31 target、ctest 32/32、管理服务+终端跑通）冲突，会误导后续排期 | 更新为 12-20 实际结果，并保留历史状态说明（不改历史证据，只补时间线） | 纯文档，风险低 | P0 |
| YD-GAP-14 | `docs/design/yd-sdk-assessment.md`（12-16）的「下一步先做独立只读原生连接探针」已完成，待确认事项（UDP/XTCP 是否开放、席位、五档来源）未回写状态 | 静态评估与实施状态脱节 | 补一节「实施状态回写」，或由本文作为后续索引 | 纯文档 | P0 |
| YD-GAP-15 | 只读探针用基础 `YDApi`，主线用 `YDExtendedApi`，接口不同 | 探针结果不能直接代表主链路能力 | 文档中明确区分；必要时补一个基于扩展接口的只读核对 | 纯文档/小改动 | P1 |

### F. 运维与部署

| 编号 | 问题点 | 影响 | 建议改动点 | 前置条件／风险 | 建议 |
| --- | --- | --- | --- | --- | --- |
| YD-GAP-16 | `getYDVersion()` 强校验 `1.502.53.98`（`yd_session.cpp:133`） | SDK 升级／ABI 变更会被硬拒绝 | 升级时按 `docs/runtime-channels.md:90` 单独适配验证，不作为普通通道切换 | 手册四段式版本 `a` 段不同即协议不兼容 | P2 |
| YD-GAP-17 | 真实环境验收缺口：公共测试无 IF/IO、IH/HO、IM/MO；CTP 与易达混合链路、自动策略发单、生产恢复、持仓迁移均未验收 | 不能声称生产可用 | 在明确授权的测试账户上按 `docs/design/yd-sdk-assessment.md:85` 的顺序推进只读 → 报撤单/部分成交/重连恢复 → 低负载延迟测量 | **真实交易与性能试验须明确授权**；不得把本地接口接受当成交易所受理或成交 | P1（外部条件） |

## 5. 建议阶段与依赖（排期草案，待确认）

```
阶段 0  口径对齐（纯文档，立即可做）
        YD-GAP-13 → YD-GAP-14 → YD-GAP-15
        ↓
阶段 1  状态与风控闭环（正确性前置，不依赖新行情源）
        YD-GAP-04（超时未知单/重撤） → YD-GAP-06/07（本地预检与可用资金口径）
        YD-GAP-08（向经纪商确认部署口径，可并行）
        ↓
阶段 2  行情能力（策略信号源前置）
        YD-GAP-11 → YD-GAP-12
        ⚠ 依赖外部：中金所五档行情由谁提供、接口协议、时戳定义、IM/MO 授权范围
        ↓
阶段 3  组合业务能力
        YD-GAP-09 → YD-GAP-10
        ⚠ 依赖：柜台/交易所可用组合类型、组合保证金模型、是否影响资金口径
        ↓
阶段 4  协议与性能优化（须明确授权）
        YD-GAP-01 → YD-GAP-03 → YD-GAP-05 → YD-GAP-16
        ⚠ 依赖：经纪商是否开放 UDP/XTCP、专属席位、绑核授权、低负载延迟测量授权
        ↓
阶段 5  真实环境端到端
        YD-GAP-17
```

依赖要点：**YD-GAP-11 是 YD-GAP-09 的实际前置**（无五档源时组合套利信号本身不成立）；**YD-GAP-06/07/08 应在任何协议性能优化之前完成**，否则低延迟只会更快地触发未知资金状态；**阶段 4、5 全部须用户明确授权**。

## 6. 待确认事项（用户／经纪商）

1. UDP／XTCP 是否开放；账户实际是公共席位还是专属席位；报单与撤单限额、共享范围和触限行为（`yd-sdk-assessment.md:80`）。
2. 中金所 IM/MO 五档行情由谁提供、接口与协议、发布周期、时戳定义与授权范围（`yd-sdk-assessment.md:81`）。
3. 账户开在**哪几套柜台**（`EnvID` + 交易所标志）、经纪商**有没有拆资金**、各套 `MaxMoneyUsage`、柜台是否**管理席位**。
4. 可用组合持仓类型与保证金模型（大边、SPBM/RCAMS）、`autoCreateCombPosition` 支持范围。
5. 生产/测试环境是否提供 IF/IO、IH/HO、IM/MO 合约，以及真实交易与低负载延迟测量的授权边界。

## 7. 本次未做的事（边界）

- 未改动任何代码、配置或构建开关；未连接真实柜台、未开启易达公共测试模式、未做性能/延迟测量。
- 未修改 `codex/*` 分支，未强推，未改全局 Git 身份。
- 本文结论基于静态核对与既有验收记录；若柜台版本、经纪商配置或 SDK 版本变化，需重新核对 §2 的证据链。

## 8. 相关文档

- [易达 SDK 1.502.53.98 静态接入评估](yd-sdk-assessment.md)（2026-12-16，选型结论与待确认事项）
- [统一配置与双通道启动](../runtime-channels.md)、[多品种与多通道接入实现](multi-product-multi-channel.md)
- [易达公共环境报单、撤单、成交验收](../testing/yd-public-execution.md)、[公共环境只读验证](../testing/yd-public-readonly.md)
- [真实柜台对账与公共环境自动执行](../testing/live-broker-reconciliation.md)、[VeighNa 终端与远程管理](../veighna-terminal.md)
- [高频 Level-2 行情输入契约](../market-data.md)、[文档总目录](../DOCUMENTS.md)、[工作记录索引](../task-memos/INDEX.md)
