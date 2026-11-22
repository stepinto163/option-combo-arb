# 最小内部接口契约

本文定义实现前需要稳定的语义边界。字段为设计级类型说明，不是已编译的 C++ 头文件。CTP 首个适配器把供应商字段映射为这些类型；具体 SDK 版本、错误码和回报顺序验证属于接入阶段。

## 模块调用与所有权

```text
适配器产生事件
→ 核心接收并编号
→ OrderLedger 更新事实
→ RiskGate 更新门禁与预占
→ QuoteCalculator 更新受影响组合
→ ComboStrategy 产生组合意图
→ ComboExecutor 产生报撤单动作
→ TradingPort 提交
→ 记录本地提交结果，返回事件循环
```

没有订单变动的行情事件跳过相应账本工作。风险与超时检查不能被大量行情长期推迟。处理事件的顺序、定时事件和配置切换全部记录；不能在核心内直接读取不可回放的系统时间做隐式分支。

核心单线程持有可写状态，适配器只拥有连接和协议映射状态。SDK 回调不得重入核心状态机。接口调用期间到达的回调先缓冲，在本次提交结果入账后进入事件循环。生产者分别拥有固定容量队列；只有确为单生产者时才使用 SPSC，不能把多回调线程塞进未经验证的单生产者队列。

队列满必须有明确事件和计数。订单、成交、恢复结束等关键事件不可静默丢弃；无法保证保留时将账户置为恢复或停止并核对。原型不合并行情事件，否则可能改变两个有效快照的含义。各队列采取有限批量公平轮询，结合独立计时检查防止行情或控制事件饿死。

## 基础类型

| 类型 | 最小内容与约定 |
| --- | --- |
| InstrumentKey | 启动分配的整数索引；映射交易所、原始合约代码、产品、到期日、期权类型和行权价，不用字符串贯穿关键路径 |
| InstrumentSpec | 价格缩放精度、最小价格变动、合约乘数、数量步长、涨跌停有效标志、可交易状态；三腿合约匹配需验证，不能只按代码相似判断 |
| PriceUnits | 有界 int64 固定精度价格；不同合约转换到相同指数点尺度后才做 Line 运算。实际限价必须满足各自 tick；加权均价可用整数分子/数量保留非整 tick，禁止提前舍入改变阈值结果 |
| Quantity | 非负整数手数；有最大值、越界检查；资金使用独立金额尺度与计算规则 |
| ComboId / IntentId | 组合和动作意图标识，跨重启能追溯；每次重报产生新订单号，不冒用旧订单号 |
| ClientOrderId | 在账户、会话身份及持久化序号范围内唯一；不假设它单独就是 CTP 的全局订单身份 |
| VenueOrderKey | 带连接世代和交易所/会话等作用域的外部订单映射，由适配器维护；柜台编号出现前仍可关联本地意图 |
| TradeKey | 外部成交标识及其文档定义作用域；缺少可靠去重键时标为不支持自动恢复，不能简单按价格时间数量去重 |
| EventHeader | schemaVersion、sourceId、connectionEpoch、sourceSequence 可选、coreSequence、receiveMonoNs、exchangeTime 可选、交易日、质量标记 |
| ClockDomain | 单调时钟仅在本进程启动世代内比较；交易所时间、本机单调时间、网卡时间分别注明域与精度。字段单位为 ns 不代表来源精度为 ns |

所有可选字段显式携带有效标志。价格 0、未知时间、空标识不可偷偷替换成“有效默认值”。预留容量、数量乘法和价量求和应检查溢出。

## 行情输入

| 接口 | 最小字段 | 语义 |
| --- | --- | --- |
| BookSnapshot | header、instrument、bidLevels/askLevels 固定数组、实际档数、每档价格/数量有效位、snapshotSequence、行情状态 | 缺少二档不能用一档复制，不能把 SDK 结构体存在五档字段等同实际提供五档 |
| InstrumentStatus | instrument、状态、生效事件 | 停止交易、集合竞价、连续交易等状态按适配能力表达，未知不能冒充连续交易 |
| MarketDataHealth | source、连接状态、缺口、时间戳精度与同步质量 | 连接成功不等于行情已齐备；每腿独立检查最近有效数据 |
| subscribe | 固定合约集合、订阅批次标识 | 订阅受理与首条有效数据是不同事件 |

核心保存所用三腿 snapshotSequence 向量、exchangeTime 与接收时刻，拒绝单腿倒退和已知缺口。时间差检查与本地新鲜度检查分别执行；100ms 规则不能补偿一组同时过期的盘口。行情快照构造按 D03 实施，三腿到达不假定原子同步。

## 策略输出与执行价格

| 类型 | 最小字段 |
| --- | --- |
| OpenComboIntent | comboId、intentId、方向、三腿 instrument/side/targetQuantity、quoteVector、lineValue、configVersion、有效截止时间 |
| ExitComboIntent | comboId、intentId、触发原因、退出优先级、configVersion；数量由实际持仓账本生成 |
| ExecutionPolicy | 明确的限价选取方式、允许价格边界、TimeInForce/成交条件、补腿和退出超时、重试上限；缺必需值则对应路径禁用 |
| RiskReservation | 组合槽位、订单槽位、分腿数量、资金冻结估算、发送预算、预占标识与状态 |

Line 是信号指标，不是自动可发送的限价。执行器必须用确定的 ExecutionPolicy 为每条腿生成合法限价，再核对该价格及目标量下是否满足开仓约束。最新有效行情在提交前失效则整体不启动；一旦已发送部分订单则走失败/缺腿状态机，不把已发订单当作可撤销的本地计划。

## 交易端口

| 操作 | 输入 | 同步返回 | 后续事件 |
| --- | --- | --- | --- |
| submitOrder | OrderRequest | SubmitResult | OrderUpdate、TradeFill、RejectEvent |
| cancelOrder | CancelRequest | SubmitResult | CancelResult、OrderUpdate、TradeFill |
| requestReconciliation | QueryRequest | SubmitResult | SnapshotRow、QueryCompleted 或 QueryFailed |
| capabilities | 已连接并识别的端点 | GatewayCapabilities | 变化时 CapabilityChanged，重新检查运行条件 |

OrderRequest 至少包括 commandId、clientOrderId、comboId、intentId、instrument、side、openClose、hedgeFlag、limitPrice、quantity、timeInForce、成交条件、policyVersion。买卖方向与开平分开；今昨仓拆分由执行器和能力声明共同决定，不能默认“卖出就是平仓”。

CancelRequest 包括独立 commandId、原 clientOrderId/已知 VenueOrderKey；未知外部键不代表一定不可撤，但必须依据该 SDK 支持的本地身份撤单方式。撤单返回成功只是请求受理，不代表原单终结。

SubmitResult 只有三类：

- ACCEPTED_LOCALLY：本地接口接受了请求，仍可能被柜台或交易所拒绝，不承诺已出网卡。
- NOT_SENT：适配器有可靠依据证明这次请求没有提交；保留原因，允许释放本次未发送的预占。
- OUTCOME_UNKNOWN：可能已提交但结果不明；继续占用，禁止盲目重发，进入恢复。

明确记录本地流控、队列满、断线、业务拒绝和不支持等分类。只有在所选 SDK 文档保证未发送时，才把对应返回码映射成 NOT_SENT。通道隐藏排队必须在能力声明中说明。

## 回报与账本契约

| 事件 | 核心字段 | 核心处理 |
| --- | --- | --- |
| OrderUpdate | 两类订单身份、acceptedStage、orderState、originalQuantity、reportedCumulativeFill、terminalUnfilled 可选、原始状态码 | 更新订单生命周期与核对证据，不直接再增加持仓 |
| TradeFill | TradeKey、订单身份、instrument、side、openClose、quantity、price、交易日、成交时间 | 按唯一键幂等入账，更新组合实际持仓和成本 |
| RejectEvent | 关联命令/订单、拒绝层次、明确未生效标志、原始错误码及中文分类说明 | 对拒绝订单释放已证明无效部分；组合其余腿继续核对 |
| CancelResult | 撤单命令、原订单、结果与原因 | 撤单失败不等于旧单已撤；“已成交/无可撤数量”触发核对 |
| ConnectionChanged | 行情/交易通道、世代、状态、恢复能力 | 新世代阻止旧连接信息错误关联新订单；迟到成交保留并按身份核对 |
| TimerEvent | timerId、comboId 可选、deadline、配置版本、启动世代 | 对超时动作确定性推进；撤销/重置的旧计时事件不能作用于新轮次 |

订单状态包括 PendingSubmit、Working、PartFilled、Filled、Canceled、Rejected、Unknown；CancelPending 作为独立请求状态，不能覆盖仍可成交的 Working/PartFilled。已受理层次可能为本地、柜台或交易所；适配器没有证据时保持 Unknown，不能推断交易所已接收。

同一成交随实时回报和查询重复出现必须具有相同 TradeKey。TradeFill 先于 OrderUpdate 到达时，按已登记本地请求或外部身份暂挂关联；无法归属则恢复，不丢成交。去重容量达到上限时停止新开并处理容量，不能删除仍可能重放的标识后继续交易。

## 对账与能力声明

QueryRequest 包括 queryId、connectionEpoch、交易日、类别和账户范围。SnapshotRow 有 queryId、类别、来源身份；QueryCompleted 明确本轮是否完整，QueryFailed 包括错误与重试边界。Orders、Trades、Positions、Funds 是分别完成的查询，不合成为虚假的原子快照。

Position 行必须表达合约、方向、投保标志、今昨数量、已冻结可平量及可用的归属信息；Funds 保存来源和时刻。金额与持仓快照用于核对与风险判断，不把账户全部持仓直接归给当前组合。无查询范围覆盖的历史必须另有可核实记录，不能从空结果认定历史无成交。

GatewayCapabilities 至少声明：支持品种与订单条件、开平语义、行情深度及时间精度、发送线程/内部排队模型、流控错误行为、断线恢复/查询覆盖范围、交易身份作用域、硬件时间戳是否可用。对于未识别能力，默认禁止依赖它的路径，不能假设有全局序号、原子三腿或精确网络发送时间。

CTP 适配阶段需要逐项核对合约/交易日、会话与订单引用、交易所订单号、成交去重键、回报恢复选项、查询完结、平今平昨、限价和成交条件。按实际 SDK 建映射表及契约测试，不把生产代码写成不同柜台字段名的无损转换器。

## 记录恢复与性能测量

事件记录至少包含 coreSequence、归属身份、盘口版本、输入、门禁变化、状态变化、发单意图、提交结果及配置版本；回放采用虚拟时间与可控适配器重放同一事件序列，输出应有确定的动作摘要。

会话身份与组合映射须在启用交易前持久化。逐事件异步记录可能在进程崩溃时丢尾部；恢复必须从柜台重建并核对，不能声称日志异步写就实现零丢失。若业务要求每笔发单前同步落盘，应单独评估其延迟预算，不能把它排除在性能统计之外。日志容量或记录完整性失效按门禁处理，停止新开，保留明确的恢复路径。

| 时间点 | 定义 |
| --- | --- |
| t0 | 适配器行情回调入口或原始接收入口；标明接入模式 |
| t1 | 事件进入核心，可区分排队等待 |
| t2 | 决策、风险检查和预占完成 |
| t3a/b/c | 三腿分别开始调用报单接口 |
| t4a/b/c | 三腿接口分别返回，含 SubmitResult |
| txa/b/c | 网卡实际发送时间，仅在能可靠关联报文且可获取时提供 |
| tack / tfill | 柜台/交易所接受回报与实际成交回报，分开统计 |

内部响应统计至少同时给出 t2−t0 与第三腿调用 t3c−t0；接口返回和物理发出是不同边界。三腿调用间隔 t3c−t3a 不能冒充网卡发送间隔 txc−txa。跨时钟域测量先校准并说明误差；断线、拒单、积压和未触发事件的统计口径单独列出。只对触发下单的样本报告决策延迟时必须明确，避免用大量无交易快路径稀释结果。

可扩展部分为策略模块、接入适配器、配置与观测消费者；核心第一版不引入动态脚本、通用事件总线或跨进程 RPC。后续优化必须保留本契约和[场景验收](03-acceptance-scenarios.md)。
