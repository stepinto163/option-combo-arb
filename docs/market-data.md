# 高频Level-2行情输入契约

2026-11-26用户明确要求策略使用高频Level-2行情。此次实现行情能力门禁和测试，不宣称已经取得真实Level-2数据或完成生产验收。

## 输入与决策路径

供应商适配器 → 完整`Book`及`FeedEvidence` → `QuoteCalculator`质量检查 → `ComboEngine`逐事件决策 → 现有交易端口。每个有效输入均进入核心；控制台每秒采样与决策时钟分离。输入结构使用固定容量，无新网络依赖或热路径动态字符串。

`QuotePolicy`默认`RequireLevel2`。各腿需绑定已核实的`source_id/session_id`，并显式设置`max_publication_interval_ns`。用户确认当前供应商可能为250ms或500ms，没有100ms周期；两种值均可配置并有边界测试，100ms三腿配对要求独立保留。默认0表示未选择，禁止行情通过能力门禁。

目前通过C++启动配置设置：`policy.max_publication_interval_ns = 250'000'000`或`500'000'000`；`policy.max_exchange_skew_ns = 100'000'000`。来源契约填写的是实际发布周期，不能复制策略上限冒充供应商能力。本次未增加生产配置文件或宣称现有CTP探针能够提供这种服务。

| 字段 | 含义 |
| --- | --- |
| FeedEvidence.service / verified | 供应商及权限实际核实的Level-2服务，不从价位数量推断 |
| source_id / session_id | 与策略启动配置绑定；换源/重连必须重新建立绑定并清空旧盘口，不能继续混用 |
| publication_interval_ns | 服务契约的发布周期上界；0未知。不能通过几次密集回调倒推，也不是网络延迟上界 |
| complete_snapshot / loss_detected | 适配器确认的完整盘口与丢包状态；未恢复的增量或丢包期间禁止策略使用 |
| Book.resolution_ns | 来源时间戳实际精度，与整数存储单位不同 |
| Book.exchange_ns / received_ns | 交易所时间与本地单调接收时间，分别用于三腿配对与接收新鲜度 |
| Book.sequence | 适配器分配的每腿单调输入身份；不是交易所无丢包证明 |

证据字段由受信适配器填写，不是用户任意打开交易的开关，也不是软件自动认证。生产适配器须留存订阅权限、源协议、时间精度及周期的外部依据。重建实例或会话时还必须保留订单账本恢复约束，不能靠重建行情对象清除已有头寸。

## 盘口与失败处理

当前核心消费最多买卖五档的完整盘口，不直接消费逐笔委托、逐笔成交或增量更新。Level-2不等于逐笔订单流。提供增量流的供应商必须另行实现序号检查、缺口检测和快照重建，尚无此供应商适配器。超出五档不可静默当完整深度，须明确支持范围。

完整服务在某时刻可以只有一档真实挂单；门禁不强求五档都非零。实际量不足仍拒绝，不补档；多档均价继续用整数有理数计算。2026-12-06起，策略通过quote_depth统一可见与可交易档数；旧TopOfBookOnly兼容模式同时限制估值为一档。适配器可保存完整原始盘口，但交易信号及模拟执行不得使用配置之外的档位。

返回原因包括`feed_unverified`、`feed_mismatch`、`level2_required`、`feed_frequency`、`feed_incomplete`，之后仍检查盘口合法性、时间精度、新鲜度和三腿配对。新到达的能力降级或失效盘口替换旧行情并阻止使用；旧包不能恢复资格。适配器丢包/失效必须传播到每个受影响合约的新本地事件，不能只写日志或沿用上一张好盘口；回调队列溢出仍终止本轮。

这些检查也用于退出定价。若严格行情不再可用，系统保留实际敞口及未完成状态，不能编造平仓价。未来降级行情的紧急减仓政策需单独定义，不在本次隐式放宽。

## 离线与真实数据边界

P1脚本显式`simulation_only`政策和P3的`synthetic_p3_v1`选择`OfflineSimulation`，保留已有逻辑回归；其人工盘口不被标为真实Level-2。新增Q11—Q15也使用人工声明的能力夹具，证明代码的判断，不证明上游能力。

标准CTP转换器继续输出未知服务、未知发布周期和未知时间精度；结构中存在五档字段不构成服务证明。价格观察器明确打印`market_data_mode=observation_only level2_eligibility=not_evaluated`，不接交易端口。

[RQData get_ticks/get_live_ticks官方说明](https://www.ricequant.com/doc/rqdata/python/generic-api.html#rqdata-API-get_ticks)明确为Level-1快照，不能直接作为本次Level-2验收来源。可用于另外标明限制的历史观察，但不能补写能力字段使其通过严格模式。

真实端到端仍待具备权限的供应商数据、协议、频率和精度证据，以及适配器→核心→日志的实际链路验证。此前热点复查已证实独立Windows行情登录成功，Linux探针仍被行情登录响应request_id=0与1001不匹配阻塞；本次不顺带修改登录关联策略。没有生产性能或微秒延迟结论。

## 验证入口

```bash
cd /mnt/d/workspace/personal/option-combo-arb
ctest --test-dir build/linux-ctp-6.7.11 --output-on-failure
./build/linux-ctp-6.7.11/option_arb_p1_tests
```

查看Q11—Q15和对应具名测试见[覆盖矩阵](testing/coverage.html)。实际编译/测试结果和未完成范围见[工作记录](task-memos/2026-11-26.md)。
