# 多品种与多通道接入实现

更新：2026-12-19。实现基于个人项目重构提交e9b4c54，保持原策略阈值、资金配置、最大组合份数及历史撮合规则。

## 1. 现在实现了什么

| 抽象 | 实现 | 作用 |
| --- | --- | --- |
| 品种族 | domain/product_family.hpp | IF/IO、IH/HO、IM/MO共用组合构造规则 |
| 具体组合 | make_combo与ComboSpec | 同标的、同到期日、同Call/Put行权价、真实合约身份和乘数校验 |
| 交易端口 | ExecutionChannel | 柜台只负责submit/cancel及协议转换 |
| 行情端口 | MarketDataChannel | 订阅与交易独立，输出标准Book |
| 交易路由 | ExecutionRouter : TradingPort | 按策略选择通道，订单发出后固定归属 |
| 行情选择 | MarketDataMux | 按合约绑定来源和会话，隔离其他来源、旧序号及切换前缓存 |
| 原生实现 | ctp/ExecutionAdapter、yd/ExecutionAdapter | CTP和易达实现同一个接口；没有在策略引擎里增加柜台分支 |
| 行情实现 | ctp/MarketAdapter、yd/MarketAdapter | 复用各自原生订阅接口及标准Book |

品种族最小配比为IF/IO 1:3:3、IH/HO 1:3:3、IM/MO 1:2:2，由乘数最大公约数计算；核心每腿最多10手的既有容量仍生效。新增品种族不会自动放开同时持仓数或本金预算。原有账户引擎继续共享资金预占和OrderLedger，通道中没有第二份可用余额。

合约的标准InstrumentId、underlying、price_scale必须由启动目录统一分配。同一合约在CTP与易达使用同一内部ID和价格尺度；原生InstrumentRef或字符串只在适配器内映射，不能把不同柜台原生编号直接当作同一个内部ID。

当前历史CSV的合约识别仍限定IM/MO。本次三品种验证使用同一ComboEngine的行情→三腿订单路径；没有声称IF/IO、IH/HO真实历史数据已经回测。

## 2. 接线与生命周期

```text
CTP行情适配器 / 易达行情适配器 / 未来独立行情源
                        ↓ Book
                MarketDataMux（按合约选源）
                        ↓
          PortfolioEngine → ComboEngine → TradingPort
                        ↓
                ExecutionRouter（按策略选柜台）
                   ↙                 ↘
          CTP ExecutionAdapter    YD ExecutionAdapter
                   ↘                 ↙
              原生回报复制入有界队列
                        ↓ 单写者转换
              ExecutionEvent → 核心订单/成交入口
```

启动时构造合约目录、行情源、交易通道及策略实例。路由配置目前通过启动装配API完成，例如`router.add(ctp_channel)`、`router.add(yd_channel)`、`router.bind(strategy_id, channel_id)`；新增[统一配置启动器](../runtime-channels.md)按文件装配这些对象，切换通道只改选择器并重启；当前只开放真实连接观察模式，完整实盘策略启动与恢复仍未提供。不同资金账户使用不同路由实例和账本，不能随意把两个柜台账户映射成同一账户、重复计算余额。

适配器的`ApiTransport`使用真实SDK对象，功能测试注入协议传输替身。测试替身只替换网络发送，订单结构和回报转换代码与真实接入相同。真实易达验证使用`ApiTransport`，没有伪造报单、撤单或成交回报。

`activate`只建立一个已经完成外部初始化的会话绑定。调用方必须先完成登录、合约加载、历史流水追赶、结算状态及账户核对；该函数本身不是生产恢复证明。已有ComboEngine仍保留显式仿真确认和SimulatedVerification，本轮没有用模拟对账证明打开生产门禁。

CTP原生SPI现在包括OnRspOrderInsert、OnErrRtnOrderInsert、OnRspOrderAction、OnErrRtnOrderAction、OnRtnOrder和OnRtnTrade。全部复制入队后，交易线程调用`ExecutionAdapter::consume`；连接世代不同的旧事件不进入当前会话。断线或通用错误返回Fault，调用方必须停开并进行恢复，不能当作普通不相关消息忽略。队列溢出同样必须停止并核对。

## 3. 不变量

1. `AcceptedLocally`只代表本地API接受。持仓只能由独立成交回报改变；订单回报的累计成交先到时，账本暂时进入Recovering，收到匹配成交后才继续。
2. 新订单可以切换默认通道；已有订单的撤单始终走原通道。结果不明时停开，不跨柜台补发，也不删除委托身份。
3. 回报必须通过原通道和内部OrderKey核对，再调用核心`on_update/on_fill/on_cancel_failure`。成交去重键包含标准账户、交易所、交易日、合约作用域和成交号，不包含连接世代。
4. CTP采用完整OrderRef、FrontID、SessionID及交易所订单号匹配；本版CTP成交号要求可完整解析的数字，不能解析时返回Fault，不使用截断哈希。易达保留OrderRef、UserRef、SessionID及交易所订单号。原生会话号0有效，内部逻辑会话仍非零。
5. 同一合约不拼接不同来源的买卖盘或档位。切源返回失效Book，调用方必须投递；严格QuotePolicy的来源绑定还需显式重建，本轮不提供持仓中无缝自动切源。
6. 丢包、不完整、时间倒退的盘口显式失效；失效事件保留必要的单调时间，避免旧报价因失效包时间缺失而继续有效。切换前已经接收的缓存包不重新放行。
7. 前置行情有五档字段不等于已验证Level-2。易达本接口输出Level1；CTP服务能力保持Unknown。行情连续竞价状态、发布时间及精度未核实时，生产门禁保持关闭。

## 4. 性能与容量

单个账户路由最多8个通道、16个策略槽、128个订单映射；每个原生适配器最多64个合约映射，沿用账本容量。行情选择器接受1—4095的标准合约ID。容量到达后拒绝新增，不淘汰仍可能收到迟到回报的身份；生产长期运行需要明确恢复与归档方案。

提交、撤单和身份转换由所属交易线程执行。路由和映射使用固定容量内存，不在核心解析配置、写报告或分配任务。订阅和重配置在启动/控制流程完成。SDK回调复制后排队，防止回调重入策略或保存临时SDK指针。

当前SDK回调缓冲沿用正确的有界MPSC互斥队列，尚未做低延迟优化；SDK内部是否阻塞也未测量。这里交付的是接口及功能链路，不是微秒级性能结论。CPU绑核、Linux驱动及延迟测量需要独立验收。

## 5. 验证边界

- Windows/MSVC Debug：26项CTest全部通过；最后行情失效处理补充后，三项相关通道测试再次通过。
- 10份旧事件脚本输出与重构前完全一致。
- 三品种测试实际调用ComboEngine产生三腿订单，检查1:3:3/1:2:2；双通道测试覆盖切路由、原通道撤单、错误来源、未知结果停开及行情失效。
- CTP使用真实6.7.7 SDK头文件编译，覆盖原有协议转换、SPI→队列→执行事件、拒单与撤单失败；未连接CTP账户交易。
- 易达使用供应商真实SDK1.502.53.98，已完成公共环境报单、撤单、两笔成交及归零核对，见[验收记录](../testing/yd-public-execution.md)。
- Ubuntu启动探测12秒超时，本轮Linux编译和真实交易未验；未运行性能测试。
