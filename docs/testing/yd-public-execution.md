# 易达公共测试环境：多通道接入验收

日期：2026-12-19。Windows/MSVC，易达SDK1.502.53.98。仅使用供应商手册公开测试环境，未连接私人或生产账户；测试程序固定公共端点，不读取本机策略私有配置。

## 实际结果

最终行情与交易端口接线验证在北京时间09:36完成。初始化、历史流水追赶成功；选择无持仓、无在途委托的cu2701。以下为本次逻辑委托号，并非跨运行唯一编号。

| 逻辑委托 | 动作 | 报单价 | 结果 |
| --- | --- | ---: | --- |
| 1 | 买入开仓1手，等待撤回 | 92820 | 收到working；发送撤单；收到canceled，累计成交0 |
| 2 | 买入开仓1手 | 93050 | 成交1手，成交价93030，成交号13 |
| 3 | 卖出平今1手 | 93000 | 成交1手，成交价93020，成交号14 |

核对结果：3笔报单、1次撤单、2笔独立成交回报，本次账本净持仓0，SDK持仓视图与在途委托归零；无队列丢失、无断线，销毁完成，退出码0。该开平动作是执行通道验收，不是套利信号或策略收益评估。

环境返回的初始化交易日为20261218，行情日期为20261130。确认的是服务器测试回报通路，不是当日实盘行情。当前环境只有SHFE/INE，不能据此宣称IF/IO、IH/HO、IM/MO的三腿柜台端到端已通过。

## 经由哪些真实代码

`MarketDataChannel → yd::MarketAdapter`负责真实订阅与盘口标准化；`ExecutionRouter → yd::ExecutionAdapter → ApiTransport → YDApi`负责报撤单。原生回报复制到有界队列，由主线程转换后进入原有OrderLedger。SDK扩展持仓回报用于归零检查，不以本地买卖相抵单独冒充柜台持仓核对。

程序最多选择六个铜期货候选，最后只交易其中一个。单笔1手，最多4笔报单；只有本次映射内的委托可撤。异常时尝试撤回本次未终结订单，并仅按已确认成交数量处理本次持仓；未知结果不自动重发。若超时或断线仍有未核实委托/持仓，程序失败退出并要求人工核对，不能称为成功。

## 构建与运行

项目根目录，Visual Studio开发终端或已配置cmake的PowerShell：

```powershell
cmake -S . -B build/channels -G "Visual Studio 17 2022" -A x64 `
  -DOPTION_ARB_CTP_EXECUTION=ON `
  -DOPTION_ARB_CTP_ROOT="D:/workspace/personal/option-combo-arb/build/vendor/ctp-6.7.7" `
  -DOPTION_ARB_YD=ON `
  -DOPTION_ARB_YD_ROOT="D:/workspace/personal/option-combo-arb/external/ydClient_1_502_53_98/ydClient/ydAPI_c++" `
  -DPython3_EXECUTABLE="D:/workspace/personal/option-combo-arb/build/chart-venv/Scripts/python.exe"
cmake --build build/channels --config Debug --parallel 2
ctest --test-dir build/channels -C Debug --output-on-failure
```

下面命令会实际向固定公共测试环境报撤单；仅在需要重新验收时手动执行，不加入CTest或默认启动流程：

```powershell
./build/chart-venv/Scripts/python.exe tools/run_yd_public_execution.py --execute-public-demo --binary build/channels/Debug/option_arb_yd_public_execution.exe
```

SDK和原始手册在external下，不上传仓库。Python运行器需要现有pymupdf依赖；它从供应商公开手册提取授权字段，经标准输入传给进程，不写进源码或命令行。已有ctest不依赖网络或真实账号。

Linux可以用同样的CMake开关、Linux SDK路径和本机Python配置另一个build目录；本轮WSL启动超时，尚未验证Linux构建和运行，不能把这些命令当作已验证结果。

## 过程中的问题及更正

1. 前两次在报单前终止：公共环境的SessionID为0，初版误判无效。修正为允许原生会话0，并增加测试；内部逻辑会话仍保持非零。
2. 第一轮实际交易已经撤单、成交并归零，但验收程序把订单回报先于成交回报时的临时Recovering判为失败。修正等待逻辑，未放宽核心账本；此轮失败记录保留。
3. 09:29修正后的执行链路通过；09:36加入独立行情订阅端口后的闭环再次通过。失败轮次没有合并成通过记录。

本地证据：`build/yd-public-execution/result-before-fill-wait-fix.txt`、`result-20261219T012914361456Z.txt`、`result-20261219T013607785296Z.txt`。最新摘要为`result.txt`，每次运行另存唯一时间戳文件。原始SDK日志、本机凭据和外部SDK不提交。

CTP适配器已实现并完成编译、协议及回调测试；CTP账户连接、报撤单与持仓恢复需另行真实环境验证。总体接口见[多品种与多通道实现](../design/multi-product-multi-channel.md)。
