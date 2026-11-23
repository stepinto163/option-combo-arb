# Option Combo Arb

个人期权组合套利项目，独立于 FICC 与 Great Wall。项目目录为 `D:/workspace/personal/option-combo-arb`，拥有独立 Git 仓库，不继承 FICC 的产品发布、命名或公司工作档案流程。

已实现 P0 离线基础：C++20 固定容量订单账本、逐笔成交去重、数量预占和虚拟时间回放。尚未实现套利信号、完整组合状态机或连接 CTP。路线为先完成离线闭环，再用 CTP 验证功能与恢复，最后评估低延迟柜台和托管网络。

- [总体架构与实施计划](docs/design/README.md)
- [组合状态转换](docs/design/01-state-machine.md)
- [最小内部接口](docs/design/02-internal-contracts.md)
- [场景验收表](docs/design/03-acceptance-scenarios.md)
- [原始策略方案](docs/design/sources/strategy-v0.2.md)
- [工作记录](docs/task-memos/INDEX.md)

下一步是 P1 单组合仿真闭环。原验收表 57 个场景中，目前仅有 P0 相关核心检查与离线回放证据，详见[阶段覆盖](docs/design/03-acceptance-scenarios.md#p0实现覆盖2026-11-23)。真实柜台端到端验收、性能测量及 D01—D08 业务决定均未完成。

## Ubuntu 构建与运行

依赖 C++20 编译器、CMake 3.20+；启用测试时另需 Python 3。没有外部 C++ 库，也不使用 `external/` 下的演示源码、运行配置或账户。

```bash
cd /mnt/d/workspace/personal/option-combo-arb
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Debug
cmake --build build/linux -j 2
ctest --test-dir build/linux --output-on-failure
build/linux/option_arb_replay tests/fixtures/cancel_race.events
```

路径适用于当前 Ubuntu WSL2。独立 Ubuntu 服务器使用自己的检出路径，其余命令相同。可用 `-DOPTION_ARB_SANITIZERS=ON` 在独立构建目录启用 ASan/UBSan。测试是小规模功能与容量边界检查，不含性能压测、忙轮询、绑核、联网或发单。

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
