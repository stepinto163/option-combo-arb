# Option Combo Arb

个人期权组合套利项目，独立于 FICC 与 Great Wall。项目目录为 `D:/workspace/personal/option-combo-arb`，拥有独立 Git 仓库，不继承 FICC 的产品发布、命名或公司工作档案流程。

当前阶段为设计，尚未实现交易程序或连接 CTP。路线为先用 CTP 验证功能与恢复，再评估低延迟柜台和托管网络。

- [总体架构与实施计划](docs/design/README.md)
- [组合状态转换](docs/design/01-state-machine.md)
- [最小内部接口](docs/design/02-internal-contracts.md)
- [场景验收表](docs/design/03-acceptance-scenarios.md)
- [原始策略方案](docs/design/sources/strategy-v0.2.md)
- [工作记录](docs/task-memos/INDEX.md)

下一步是 P0 内部类型、订单账本和确定性回放器。57 个验收场景仍待实现、未执行，迁移目录不改变设计和验证状态。设计中既有待定规则继续保持待定。
