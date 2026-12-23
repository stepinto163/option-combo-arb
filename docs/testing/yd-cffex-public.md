# 易达中金所公共环境接入

日期：2026-12-23。官网来源：https://www.hanlinit.com/docs/dev-environments/ 。官网正文通过公开的WordPress文章4540接口读取，文章更新于2026-10-30。

## 能力及边界

- 中金所地址118.190.175.212，交易TCP40600、行情TCP40601；上期所/能源所仍为41600/41601。
- 官网明确为历史一档行情、简易交易所模拟撮合，每三小时重置。不能当作五档Level-2源，也不能用其撮合结果校准实盘成交概率。
- 本地SDK1.502.53.98已实际完成登录、初始化、流水追赶、合约查询和行情回调；官网标记的服务端版本为1.502.55。
- 699个初始化记录中包含产品占位记录。探针排除裸MO/IO/HO和零盘口后，实际合约统计IM4、MO278、IF4、IO236、IH4、HO154；收到六类合约有效双边报价。
- 统一启动器实际订阅IM2701、MO2701-C-6100、MO2701-P-6100，收到19次行情更新并run_complete，进程退出0。该过程为observe，orders_sent=0、cancels_sent=0、startup_verified=0，不冒充交易启动对账证明。
- 原SHFE/INE只读复验通过。中金所报撤单、成交与资金对账尚未实测，Linux远端/Qt端到端及服务切换未执行。

## 只读验证命令（Windows PowerShell）

在项目根目录执行：

```powershell
./build/chart-venv/Scripts/python.exe tools/run_yd_public_readonly_probe.py --exchange CFFEX
./build/chart-venv/Scripts/python.exe tools/run_yd_public_readonly_probe.py --exchange SHFE
```

分别输出到build/yd-public-readonly/cffex和shfe。只从已有SDK手册读取公共授权信息，不访问私人账户。单次登录、最多六个合约订阅、独立进程超时退出；没有报撤单入口。CFFEX成功要求收到有效IM和MO双边报价。

## 统一启动器与终端配置

新模板：configs/live-public-cffex.example.ini。按原公共测试流程复制成本机配置并填写供应商公开授权字段，更新SDK路径和当前有效合约；保留独立state_directory，不能覆盖旧上期所运行状态。模板用于单手股指期货执行通道测试，不是完整三腿策略回测。

```powershell
./build/channels/Debug/option_arb_live.exe --config configs/live-public-cffex.local.ini --check-config
```

仅检查配置不连接。运行只读观察需在本机配置把mode改为observe，并去掉trading段；正式公共执行仍要求既有显式执行开关。中金所模式校验CFFEX交易所、股指期货代码、tick及乘数；现有三腿公共策略入口允许40600，但一档测试仍拒绝quote_depth=5。不要把五档策略配置悄悄改为一档生产配置。

管理服务的--yd-template可以指向该中金所本机配置，也保留原上期所模板。服务端返回的说明随交易所和合约更新，不再固定写cu2701。当前是服务端选择一份易达模板，桌面仍在历史回放/易达测试两类之间切换；本轮没有新增“两个易达柜台同时在线”的界面。正在运行的WSL服务和桌面没有被替换或重启。

## 验证及未完成项

- 实际编译统一启动器成功；check_live_config.py通过，含40600接受正确IM、拒绝铜合约/错误乘数/非交易TCP端口，以及三腿一档接受、五档拒绝。
- 管理服务SHFE/CFFEX模板生成配置回读均通过；这不是桌面验收。
- 首次探针错误选中产品占位记录并计入零盘口，已修正后重跑；不采用首次成功标志作为行情证据。
- 首次深实值4950期权观察因报价过期失败；保持原检查，改用平值6100期权后通过。测试环境不是所有合约都能持续提供及时盘口。
- 当前没有经验证可用的中金所五档测试行情源；现有历史五档文件能做回放验证，但不是在线五档源。后续需另接供应商/期货公司授权五档源，并核对交易日、合约和时间戳与交易环境一致。
