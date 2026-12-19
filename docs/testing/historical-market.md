# 历史回放市场与统一启动器

更新：2026-12-19。历史CSV被实现为行情通道，模拟柜台实现统一交易接口。运行入口为 `option_arb_live --config ...`，不是启动器再调用另一份回测策略程序。

## 共享与隔离

```text
统一INI → 历史运行装配 → PortfolioEngine → ComboEngine / OrderLedger
                         ↑ 已到时盘口          ↓ 标准报单/撤单
                   Historical Feed     ExecutionRouter
                         ↓ 下一张盘口          ↓
                       Historical Market → Order / Fill 回报
                              ↓ 独立成交、持仓、资金 → 对账
```

- `Feed`实现MarketDataChannel，按虚拟时间发布订阅合约的盘口；CSV和下一张盘口只由模拟市场读取，下一张盘口仅供条件概率撮合，不能进入策略信号。
- `Market`实现ExecutionChannel，接收和CTP／易达相同的OutboundOrder／OrderKey，输出统一ExecutionEvent。提交后先是本地接受；经过配置延迟才发生柜台受理、撮合或撤单确认。
- 单调虚拟时钟合并行情、委托到达、撤单到达和策略定时事件。0.5ms到达不需要等下一张500ms行情；前后盘口概率模型保持原假设。固定种子用于复现，未经过实盘成交校准。
- 原 `option_arb_backtest` 与统一入口调用同一个历史运行函数、PortfolioEngine、策略配置解析及资金模型，保留旧命令兼容。历史接口边界不仿造易达私有SDK，而是与易达适配器实现同一组内部契约。
- 模拟柜台依据成交独立维护持仓和成本；策略账本依据回报更新。启动、持仓核对、归零核对和EOF逐笔比较，不直接复制策略仓位生成柜台证明。
- 历史证明仍显式为SimulatedVerification，不能拿来通过真实账户的BrokerVerification门禁。期末有持仓可以对账一致，不能写成全部归零。

## 配置

入口：[replay-market.example.ini](../../configs/replay-market.example.ini)。所有相对路径基于INI所在目录。

| 位置 | 用途 |
| --- | --- |
| runtime.mode / market_channel / execution_channel | historical / historical / simulated，历史与真实通道禁止混搭 |
| replay.data_root / from / through | 原始行情根目录及起止交易日，YYYYMMDD |
| replay.output | 每次使用新目录，拒绝覆盖已有交易日志或失败运行标记 |
| replay.universe | 可选IM/MO合约配置；非默认IM2606数据须明确提供，报告工具核对数据清单 |
| replay.wall_timeout_seconds | 外部看门狗墙上时间上限，默认900秒；不改变策略虚拟时钟 |
| strategy.config | 与旧回测同一个7项策略配置文件，点差单位为指数点 |
| strategy.exit_mode | spread-only关闭定时强退，保留价差与资金风险退出 |
| strategy.entry_filter | 可选既有滚动规则表；开仓时锁定退出目标，新仓继续更新；规则表仍须由历史统计工具事先生成 |
| account.config | 本金、借款、3%融资利率、保证金、手续费及最大份数等既有资金配置 |
| simulation.latency_us | 微秒，示例500即0.5ms；范围1—5,000,000 |
| simulation.loss_weight / shared_fraction | 损失权重0—100、共同因素比例0—1 |
| simulation.seed / max_gap_ms | 固定种子；两端盘口最大跨度，默认1000ms |
| simulation.depth_retained_percent | 五档逐档可见容量保留百分比1—100；策略与撮合使用同一缩量盘口 |

当前示例沿用150万元全部借入、年利率3%、最多1份、五档、开7／平−4、0.5ms。用于确认改接市场不会改变既有结果，不是重新优化参数。本次没有开启滚动规则表；该接口继续复用原有已测试实现。

## 手动运行

在个人项目根目录执行。以下Linux命令是现有CMake的使用方式，本轮实际验证在Windows/MSVC进行，未冒称Linux运行通过。

```bash
cmake -S . -B build/historical -DCMAKE_BUILD_TYPE=Debug -DOPTION_ARB_LIVE=ON
cmake --build build/historical -j2
ctest --test-dir build/historical --output-on-failure
./build/historical/option_arb_live --config configs/replay-market.example.ini --check-config
python3 tools/run_historical_market.py --config configs/replay-market.example.ini --binary build/historical/option_arb_live
```

Windows已有双通道构建可执行：

```powershell
.\build\chart-venv\Scripts\python.exe tools/run_historical_market.py --config configs/replay-market.example.ini --binary build/channels/Debug/option_arb_live.exe
```

先复制INI并修改 `replay.output` 为新目录再重复运行。报告工具核对源文件清单及哈希、通过统一启动器运行、独立核对撮合/资金/成交，然后生成report.html。它需要现有Python报告依赖，参照[手动回测说明](../manual-backtest.md)。不需要外部柜台SDK或账号；若需真实CTP／易达，一次编入两套适配器后按原统一通道文档配置。

只跑引擎、不生成HTML时使用有界运行器：

```bash
python3 tools/run_live_channels.py --config configs/replay-market.example.ini --binary build/historical/option_arb_live
```

直接执行二进制也支持，但INI的墙上超时由上述Python运行器执行。历史时间推进与机器运行速度无关。

## 证据与能力边界

`orders.csv`、`fills.csv`、`positions.csv`、`capital.csv`分别保存委托、逐笔成交、期末持仓和资金变化；`reconciliations.csv`保存核对检查点，`reconciliation-verification.json`为独立检查结果。报告注明模拟环境，保留未平仓、资金风险或停止状态，不强行生成“成功归零”。

历史装配仍使用完整PortfolioEngine；当前原生公共测试装配仍是有限固定组合ComboEngine。共享核心、策略配置和通道契约，不代表原生入口已获得历史装配的滚动目标、多候选资金管理和生产恢复能力。真实Level-2、CTP自动下单、生产恢复和性能验收保持待办。

CSV身份及历史资金模型目前限IM/MO。IF/IO、IH/HO的产品工厂和通道抽象已有，但它们的历史文件、乘数、手续费与保证金模型还须单独适配和验证。历史报告同步文件I/O仅发生在离线运行中，不进入实盘热路径。

GUI另见[策略Web管理界面设计](../design/strategy-management-gui.md)，本轮仅设计，没有新增Web控制服务。


## 本轮真实历史数据结果

[5月11—15日完整报告](../reports/2026-05-11-to-15-historical-market-verified/report.html)，使用2026年IM2606/MO2606实际录制CSV，不是手工构造行情。

| 项目 | 结果 |
| --- | ---: |
| 文件／行情行 | 205／4,609,652 |
| 报单／撤单请求／成交回报 | 38／5／40 |
| 对账检查点 | 18，全部一致 |
| 组合周期／已归零／期末未平 | 6／5／1 |
| 期末在途 | 0 |
| 已实现毛收益 | 7,320.00元 |
| 已发生费用／融资利息 | 1,465.02／521.40元 |
| 不含浮动损益、扣费扣息 | 5,333.58元 |
| 期末浮动损益 | −2,520.00元 |
| 含浮动损益、扣费扣息 | 2,813.58元 |

本金150万元均为借款，收益口径按原模型，不代表实际成交收益。资金独立复核2869帧及8442条持仓估值，费用、利息、保证金与源盘口通过核验。固定种子／未校准模型适合一致性验证，不用于证明实盘收益。

[基线比较](../reports/2026-05-11-to-15-historical-market-verified/baseline-comparison.json)：与改动前8fb2835构建的同参数结果相比，orders、fills、cycles、positions、decisions、daily、probabilities、capital、capital-positions、opening-budgets及engine-summary共11份文件逐字节一致。

Windows/MSVC Debug完整32项CTest通过，新增边界检查之后定向通过；最终无SDK独立构建也通过205行样本完整链路及输出比对。期间一个较早增量二进制曾在最小样本异常退出，重新编译后未再复现；没有取到调用栈，原因仍待追踪，详见[当日备忘](../task-memos/2026-12-19.md#历史市场接入统一启动器与gui方案)。ASan依赖缺失，本轮没有ASan或Linux通过结论。
