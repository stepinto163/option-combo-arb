# 运行架构、品种组合与多通道接入

日期：2026-12-19。目标为同一套期货期权平价策略支持IF/IO、IH/HO、IM/MO，行情与交易通道独立选择。采用进程内端口/适配器、单写者状态机及组合优于继承的组织方式，不引入服务间RPC或通用事件总线到交易热路径。

## 源码职责

| 目录 | 职责 | 依赖方向 |
| --- | --- | --- |
| include/option_arb/domain、src/domain | 数量、价格、合约、三腿组合、价差计算、订单账本 | 不依赖柜台、文件、报告 |
| include/option_arb/application、src/application | ComboEngine生命周期、PortfolioEngine账户协调、通道路由 | 依赖领域对象与进程内接口 |
| include/option_arb/adapters、src/adapters | CTP/易达等供应商协议、身份和事件转换 | 实现接口，不把SDK结构传入领域层 |
| include/option_arb/infrastructure、src/infrastructure | 时钟、有界队列和接入支撑 | 不包含套利规则 |
| include/option_arb/backtest、src/backtest | 历史CSV、概率撮合、回测资金和历史规则 | 离线运行，不充当生产账户服务 |
| include/option_arb/simulation、src/simulation | 脚本化账本、组合、账户场景 | 明确仿真成交和对账假设 |
| include/option_arb/reporting、src/reporting | 交易员报告及场景说明 | 消费记录，不在交易核心同步格式化 |
| include/option_arb/monitoring、src/monitoring | 只读价格观察 | 不发送交易指令 |
| apps | 可执行入口、依赖装配、启动/停止 | 不承载核心策略公式 |
| tests、cmake | 功能契约、端到端脚本及测试注册 | 与生产源码分离 |

领域、应用、运行支撑、报告是独立CMake库。TradingPort已从ComboEngine头文件分离到application/trading_port.hpp，适配器可只依赖输出契约；backtest/session.cpp负责回测装配，apps/backtest_main.cpp仅转交参数。现有option_arb_core作为聚合链接入口保留；已有option_arb_replay、option_arb_sim、option_arb_portfolio、option_arb_backtest命令不变。

## 品种族与组合定义

品种族描述期货/期权产品、交易所、经济标的及乘数约束。具体组合由合约目录生成，必须指定到期日、Call/Put行权价、整数价格尺度、目标数量和配置版本。IF/IO、IH/HO、IM/MO是配置实例，不分别写三套策略引擎。

| 品种族 | 期货乘数 | 期权乘数 | 最小期货/Call/Put手数 |
| --- | --- | --- | --- |
| IF/IO | 300 | 100 | 1:3:3 |
| IH/HO | 300 | 100 | 1:3:3 |
| IM/MO | 200 | 100 | 1:2:2 |

配比由乘数计算并校验：三腿的手数乘乘数必须一致。不能因为两个合约都叫期权就组成组合；必须检查经济标的、到期日、Call/Put类型、同一行权价和真实挂牌合约。不能按IM/MO字符串规则推断全部品种。实际tick、行权价集合、费率、保证金及交易时段由已核验的合约和配置提供。

一个品种族可以有不同月份和多个行权价候选；同一合约的行情存一份，向相关候选分发。每个已开组合拥有固定的三腿身份及开仓时锁定的退出目标；候选池更新不能替换已持仓腿。三品种同时监控不等于允许同时开三组：账户资金预占、单品种限制和账户总持仓上限共同决定是否放行，保留用户当前单份配置。

## 行情通道与交易通道分离

```text
行情源A / 行情源B → 各自解码与序列恢复 → 标准Book → 活动来源选择
                                                    ↓
                                     品种族 / 月份 / 行权价候选
                                                    ↓
                                        单写者策略与账户风险
                                                    ↓
                  账户+策略路由 → 已绑定交易通道 → 易达 / CTP
                                                    ↓
                                 原始回报 → 标准事件 → 订单账本
```

行情身份至少包含来源、连接世代、合约、源序号和时间证据。每个合约有明确活动来源；不拼接不同来源的买卖两侧或盘口档位。源故障使旧盘口失效，恢复完整快照和序列后才可重新放行。不能把一档行情补成五档，或者将历史回放日期改为当天来通过门禁。

交易路由在发单前选定，订单记录保存通道身份和原生委托映射。改变新订单的默认通道，不改变历史订单的撤单和回报归属。AcceptedLocally、NotSent、OutcomeUnknown必须区分；未知结果不得自动跨通道补发。账户资金与在途数量统一预占，不能每个通道各自认为可以花完全部余额。成交去重身份不随连接重建变化。

## 性能边界

- 启动阶段加载配置、构造合约目录、绑定通道和预分配容量。热路径不解析字符串配置、不读文件/数据库、不执行报告格式化。
- 每个账户/策略分片有明确写者。供应商接收回调只复制必要的定长字段，交给所属交易核心；不得在回调里异步捕获临时SDK指针。
- 单生产者来源使用有界SPSC队列；多生产者必须分别排队或使用正确的MPSC方案，不为追求无锁把并发模型写错。队列满触发停开/恢复，不能静默丢失订单成交。
- 下单从核心直接调用已绑定适配器，避免先绕到一个统一发送线程。一次虚调用不是主要性能结论；优先减少线程交接、重复查询、动态分配和SDK内部阻塞。
- 风险和数量预占与交易状态同线程执行。界面、审计落盘和较重压力分析在后台，控制命令按有序事件生效。
- “性能最优”必须用真实Linux、网卡、柜台、报撤单及行情负载证明。分别测行情到决策、决策到发出、首腿到末腿发出、回报到状态更新，并报告P50/P99/最大值、丢失和异常。未经授权不运行性能实验。

## 阶段名称迁移与兼容

| 原源码入口 | 新入口 |
| --- | --- |
| src/main.cpp | apps/ledger_replay_main.cpp |
| src/backtest_main.cpp | src/backtest/session.cpp；apps/backtest_main.cpp为薄入口 |
| src/sim_main.cpp | apps/combo_sim_main.cpp |
| src/p3_main.cpp | apps/portfolio_sim_main.cpp |
| src/p3_profile.cpp | src/simulation/portfolio_profile.cpp |
| src/p3_simulation.cpp | src/simulation/portfolio_simulation.cpp |
| include/option_arb/p3_simulation.hpp | include/option_arb/simulation/portfolio_simulation.hpp |
| tests/p1_tests.cpp | tests/combo_engine_tests.cpp |
| tests/p3_tests.cpp | tests/portfolio_tests.cpp |
| tests/check_p1.py | tests/check_combo_simulation.py |
| tests/check_p3.py | tests/check_portfolio_simulation.py |

P3SyntheticProfile改为PortfolioSimulationProfile，synthetic_p3_v1()函数改为synthetic_portfolio_v1()。历史事件文件头P0/P1/P3_SIM、trace头和tests/fixtures/p1/p3路径作为旧数据格式契约保留，防止历史脚本和报告失效；它们不再用于源码模块划分。历史工作记录不改写，当前导读和覆盖矩阵已更新新路径。tools/backtest_week.py的源码校验清单同步新路径，并包含拆出的运行器和交易接口，保证报告能追溯实际实现。

## 交付边界

结构重构完成后，已单独实现三品种组合工厂、行情/交易双端口、账户内路由、CTP和易达适配器，详见[实现与边界](../design/multi-product-multi-channel.md)。易达公共环境的执行闭环已通过；CTP当前为编译和协议测试通过。 新增[统一配置启动器](../runtime-channels.md)，行情和交易分别选择通道，当前支持真实连接观察，自动策略发单仍受恢复门禁限制。现有ComboEngine的仿真确认及SimulatedVerification不能伪装成真实柜台恢复证明；接入验收会先使用真实报撤单回报与独立账本，完整组合上线仍需真实对账契约。

公共易达测试环境只含SHFE/INE。铜合约的小数量执行测试用于验证交易通道，不扩大需求中的套利标的范围，也不证明IF/IO、IH/HO、IM/MO已完成端到端测试。当前一档历史行情不能用于通过五档实时生产门禁。
## 编译与回归

Linux下沿用原命令，不需要改事件文件或策略配置：

```bash
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux --parallel 2
ctest --test-dir build/linux --output-on-failure
./build/linux/option_arb_sim tests/fixtures/p1/repair_then_exit.events
```

Windows使用Visual Studio 2022构建时，构建和ctest均指定`--config Debug`／`-C Debug`。CMake已明确UTF-8源码和Python测试环境，避免中文路径与日志受系统代码页影响。重构后的实际验证平台为Windows/MSVC；Linux与真实柜台需要各自验证，不能由Windows离线测试代替。
