# 统一行情与交易通道启动

历史模式使用 `mode=historical`、`market_channel=historical`、`execution_channel=simulated`。无需SDK，可复用现有策略／资金配置；[配置、命令及边界](testing/historical-market.md)。

更新：2026-12-19。程序为`option_arb_live`，使用同一份INI配置独立选择行情和交易通道。部署时同时编译两套适配器；之后切换CTP、易达只修改配置并重启，无需改策略源码或重新编译。

默认 `observe` 只连接观察。新增公共易达 `yd_test_execution` 自动执行验收及 `yd_test_strategy` 三腿接线入口，必须显式传入 `--execute-public-test`。真实对账证明已独立于仿真证明；当前只接受所选合约空仓启动，不支持生产旧仓恢复。[真实对账、测试配置和验收边界](testing/live-broker-reconciliation.md)。

## 1. 配置文件与四种组合

模板：[configs/live.example.ini](../configs/live.example.ini)。复制为`configs/live.local.ini`，填写实际连接。该本机配置已被Git忽略；模板不含真实账号与授权码。

```ini
[runtime]
mode=observe
market_channel=ctp_market
execution_channel=yd
```

上面是“CTP行情、易达交易”。三个通道定义预先写在同一文件中，之后只改两个选择器：

| 行情 | 交易 | market_channel | execution_channel |
| --- | --- | --- | --- |
| CTP | 易达 | ctp_market | yd |
| 易达 | CTP | yd | ctp_execution |
| CTP | CTP | ctp_market | ctp_execution |
| 易达 | 易达 | yd | yd |

`channel.ctp_market`填写CTP行情动态库、行情前置、broker、user、password；`channel.ctp_execution`另填交易动态库、交易前置、investor、app_id、auth_code。`channel.yd`填写易达动态库、主机、端口、user、investor、password、app_id、auth_code。

CTP行情和交易SDK不同，使用两个通道定义。易达的`role=both`允许同一连接兼任两种角色；两处选中同一易达连接时只登录一次。两个易达配置的连接或账号不同，则创建两个会话，不能共用资金身份。当前易达交易适配器只支持配置为该登录下的默认资金账户，非默认账户明确拒绝。

所有声明的配置键都校验；未知键、重复键、不存在的通道、角色错误和不合法数值立即失败。未选中的SDK不加载、不连接；缺少选中SDK、版本不符或登录失败不会回退为其他通道或模拟器。`--check-config`只检查结构与选择关系，不验证SDK存在、账号有效或网络可达。

## 2. 合约和参数

```ini
[instrument.1]
symbol=IM2703
exchange=CFFEX
price_scale=10000
tick_size=2000
multiplier=200
```

这是格式示例，不承诺测试账户具有该合约。`instrument.1`的内部编号为1；后续连续编号到`runtime.instrument_count`，最多64个。行情和交易适配器共用该编号，并分别映射原生合约身份。`price_scale=10000`表示1点为10000个内部价格单位，`tick_size=2000`表示最小变动0.2点。数量步长目前固定1手。

易达初始化及CTP交易合约查询都会核对实际合约、交易所、乘数与最小价格变动，不接受配置猜值。CTP行情数据转换目前仅支持CFFEX日盘；不能用此入口验证商品夜盘日期。易达公共测试环境目前只有SHFE/INE，无法验证IM/MO混合通道；已用cu2701单合约验证真实易达观察链路。

| 参数 | 范围 / 默认 | 含义 |
| --- | --- | --- |
| account_id | 1—1000000 / 1 | 内部交易账户编号，不是柜台账号 |
| startup_timeout_seconds | 1—120 / 40 | 登录、合约/账户查询、订阅及各合约首包总等待上限，秒 |
| observation_seconds | 1—3600 / 15 | 所有合约收到行情后继续观察的时长，秒 |
| state_directory | 必填 | 启动日志、CTP流水目录；SDK原始日志也留本机 |

各路径均相对于**配置文件所在目录**。切换终端当前目录不会改变SDK或状态目录。若CTP配置合约较多，需要覆盖每个合约查询及四类账户查询之间的1秒间隔，适当增加启动超时。

## 3. 构建一次

需要本机C++20编译器、CMake、Python，以及匹配平台的原生SDK。CTP限定6.7.7，易达限定1.502.53.98；不把易达提供的CTP兼容库当原生CTP验收。

Windows首次构建示例（SDK目录替换为本机实际路径）：

```powershell
cmake -S . -B build/channels -G "Visual Studio 17 2022" -A x64 `
  -DOPTION_ARB_LIVE=ON `
  -DOPTION_ARB_CTP_EXECUTION=ON `
  -DOPTION_ARB_CTP_ROOT="D:/workspace/personal/option-combo-arb/build/vendor/ctp-6.7.7" `
  -DOPTION_ARB_CTP_SDK_VERSION=6.7.7 `
  -DOPTION_ARB_YD=ON `
  -DOPTION_ARB_YD_ROOT="D:/workspace/personal/option-combo-arb/external/ydClient_1_502_53_98/ydClient/ydAPI_c++" `
  -DPython3_EXECUTABLE="D:/workspace/personal/option-combo-arb/build/chart-venv/Scripts/python.exe"
cmake --build build/channels --config Debug --parallel 2
ctest --test-dir build/channels -C Debug --output-on-failure
```

统一程序通过配置路径动态加载选中SDK。编译所用头文件必须与运行动态库的版本和平台匹配；首次部署SDK仍是必要步骤。当前机器上有CTP Linux原生库、易达Windows/Linux原生库，没有经过验证的CTP Windows原生6.7.7库，因此不能将Windows编译成功当作CTP网络验收。

Linux构建参数示例如下，本轮未实际完成Linux构建/运行验收：

```bash
cmake -S . -B build/live-linux -DCMAKE_BUILD_TYPE=Release \
  -DOPTION_ARB_LIVE=ON -DOPTION_ARB_CTP_EXECUTION=ON \
  -DOPTION_ARB_CTP_ROOT=/path/to/ctp-6.7.7 \
  -DOPTION_ARB_YD=ON -DOPTION_ARB_YD_ROOT=/path/to/ydAPI_c++
cmake --build build/live-linux --parallel 2
```

Linux配置的library对应`.so`，Windows对应`.dll`。切换通道不必重新编译；升级SDK版本/ABI不属于普通通道切换，需要另行适配验证。

## 4. 校验和启动

项目根目录执行，仅检查配置，不登录：

```powershell
./build/channels/Debug/option_arb_live.exe --config configs/live.local.ini --check-config
```

带独立进程看门狗启动，持续输出启动摘要：

```powershell
./build/chart-venv/Scripts/python.exe tools/run_live_channels.py --binary build/channels/Debug/option_arb_live.exe --config configs/live.local.ini
```

Linux对应命令：

```bash
python3 tools/run_live_channels.py --binary build/live-linux/option_arb_live --config configs/live.local.ini
```

启动脚本使用Python标准库，无新增Python依赖。看门狗总上限为“启动超时＋观察时长＋15秒”，超时退出124，用户中断退出130。SDK若在销毁过程中卡住，不会无限等待；程序错误退出非零。正常观察完成退出0，仅表示本轮观察成功。

启动器只读一次配置，不支持运行中热切换。改好两个选择器后停止旧实例，再用同一命令启动。未实现持仓迁移或持仓中自动故障切换。

## 5. 如何读日志

`state=starting`只表示本地启动进行中。`state=sessions_initialized route_bound=1`表示两个选定会话完成初始化、配置合约完成检查、交易路由已绑定；CTP交易还等待四类查询结束，易达等待初始化与CaughtUp。它们都不是原子账户恢复证明。

- `received_books`：收到的已映射行情包数量，包括历史日期和无效盘口。
- `current_books`：选择器接受、交易日匹配且两侧有报价的盘口数量；仍不代表Level-2能力、连续交易状态和策略门禁通过。
- `execution_events`：适配器归一化后的执行事件数，不等于账户历史成交总数。未归属的历史回报不冒充本策略成交。
- `orders_sent=0 trading_enabled=false recovery_verified=false`：本入口始终不发单，也不生成仿真对账证明。
- `state=observation_complete`：初始化及本轮持续收包完成。历史测试行情可能同时显示`current_books=0`，不能据此开展当前日交易。

日志线程负责控制台和`state_directory/startup-*.log`文件输出。SDK回调只复制入有界队列，运行线程只做内存转换和统计；不逐tick同步打印。队列满、丢包、断线、登录交易日不一致和行情持续中断均显式失败。该设计未进行微秒级性能验收。

## 6. 实际验证与剩余工作

- Windows/MSVC已编译统一程序，28项功能回归通过（55.71秒）。四种选择使用同一二进制通过配置校验；运行器测试覆盖四种会话装配、易达同连接复用、不同账号隔离、日期不一致、超时及断线，测试替身不等于柜台验收。
- 已实际使用供应商公共易达测试环境：初始化并绑定路由，收到cu2701的4条行情，观察结束正常销毁、退出0，零报撤单。初始化交易日20261218；该公共环境提供历史日期行情，`current_books=0`，没有改日期或伪造行情能力。证据在`build/live-smoke/public-result.txt`及对应startup日志，临时凭据配置已删除。
- SDK缺失真实进程启动失败，控制台/文件都保留错误且不含测试密码；非当前目录启动的相对路径校验通过。
- CTP原生服务器、CTP与易达混合链路、Linux平台、自动策略发单、生产恢复及持仓迁移尚未验收。本次没有重新进行实际报撤单，也没有修改策略阈值、资金参数或回测模型。

新增代码入口：`runtime/config`负责严格配置解析，`runtime/host`负责通道装配和观察生命周期，`runtime/ctp_session`与`runtime/yd_session`负责原生SDK会话，`runtime/sdk_library`负责按需加载，`runtime/log`负责异步摘要；`apps/live_main.cpp`仅做启动编排。
