# P2：CTP接入首个增量

2026-11-25：已增加可编译的CTP 6.7.7 Linux只读探针及离线契约检查。**P2整体未完成，真实柜台端到端尚未验收。** 本增量不将真实账户送入P1/P3的仿真执行政策，也不把查询完成解释为账本一致。

## 当前实现

`option_arb_ctp_probe`支持认证、交易/行情登录、指定三合约查询、账户订单/成交/持仓/资金查询、三合约订阅和盘口规范化。调用真实CTP头文件和动态库，不使用演示项目代码。仅提供只读入口；没有报单、撤单、结算确认、出入金或修改账户的调用路径。

| 文件 | 职责 |
| --- | --- |
| `include/option_arb/gateway.hpp`、`src/gateway.cpp` | 有界MPSC队列和单线程查询响应跟踪；不依赖CTP头文件 |
| `include/option_arb/ctp.hpp`、`src/ctp.cpp` | 真实SPI回调复制、连接世代、合约/行情规范化、严格配置解析与查询账户范围检查 |
| `src/ctp_probe.cpp` | 独立只读进程，认证/登录、串行查询、订阅、有限批处理、超时和控制台状态 |
| `tests/gateway_tests.cpp` | 队列多生产者、溢出、查询关联、错误、超时、旧世代、实时变更与线程归属 |
| `tests/ctp_tests.cpp` | 真实SDK结构和SPI方法的离线输入检查；不是柜台回调验收 |
| `tests/check_ctp_probe.py` | 真实CLI的离线参数、配置错误、凭据不输出和SDK加载检查 |
| `tools/prepare_ctp_sdk.py` | 校验固定包与六个文件的SHA256，只提取SDK头文件和so |

两条通道各一个256槽固定容量队列，使用互斥保护的MPSC。SDK回调在返回前复制数据，不保留SDK指针、不直接进入核心。队列满后累计丢失数量并永久标记本轮失效，消费后也不会自动解除。消费者每轮每通道至多32条，然后检查超时；空闲等候2ms。**这是功能接入实现，不是微秒级执行路径或性能结论。** 后续换队列实现须保留此语义并独立验收。

每次查询显式关联类别、请求号、连接世代、交易日和截止时间。三合约分别查找，之后按订单→成交→持仓→资金串行查询；本地至少间隔1.1秒，单次15秒截止，进程观察总限60秒。此间隔仅用于查询，不是未来三腿报单的间隔，也不是柜台流控能力保证。非零本地返回码立即失败，不无限重试。

空结果只有收到对应`bIsLast`且无错误才算该查询完成。账户查询行校验BrokerID、InvestorID/AccountID、交易日，资金限单一CNY账户。当前限定UserID与InvestorID/AccountID相同；不同映射需要后续显式配置。查询行目前仅作范围检查和数量审计，**没有重建组合归属、持仓账本或真实保证金预算**。实时订单/成交到达会把整轮标记为非一致；断线或重连立即终止，不用新连接清洗旧证据，不自动恢复交易。

合约限定IF/IO、IH/HO、IM/MO中一个同到期组合，顺序为期货、看涨、看跌，期权同行权价。合约编号完整匹配，不截断；乘数、tick、行权价、到期日来自合约查询。盘口仅接受CFFEX日盘且ActionDay等于TradingDay，检查日期、时刻、有限价格、整数化误差、tick、涨跌停、数量、深度连续性及买卖排序。无效行情不补零，不能计作三腿数据齐备。

价格使用每点10000个整数单位。`Book.exchange_ns`按CTP日期/时刻转换为UTC纳秒，**单位不代表精度**。实际时间精度未知，`resolution_ns`设为最大值、`continuous=false`，因此无法通过原策略时间配对/连续交易检查；探针不把这些Book交给ComboEngine。本轮只验证形状与范围，不声称源行情无丢包、满足100ms、可交易或可获利。

## SDK来源与边界

本机使用[中信期货信息系统外部接入页](https://www.citicsf.com/e-futures/csc/app/external_access)发布的“期货生产版下载”包：[原始ZIP](https://www.citicsf.com/static/download/soft/%E5%A4%96%E9%83%A8%E6%8E%A5%E5%85%A5/%E6%9C%9F%E8%B4%A7%E7%94%9F%E4%BA%A7%E7%89%88api.zip)。提取其中`v6.7.7_20240607_api_traderapi_se_linux64`的四个头文件和两个so。未提取包内演示代码。该选择是实际可验证的版本基线，不声称为最新版本；上期技术SimNow下载入口本轮返回防护页面/抓取失败。

原始ZIP SHA256：`52af5bb99f35ae74a1a0d1d4eb9e9644182c9244b640feb3943f837ff9410b80`。每个文件的哈希固定在提取工具中；来源内容变化会失败，不静默升级。已下载原始包放在`build/ctp-broker-sdk.zip`，已提取文件放在`build/vendor/ctp-6.7.7/`；两者均被Git忽略。可在取得同一原始包后重复执行：

```bash
python3 tools/prepare_ctp_sdk.py build/ctp-broker-sdk.zip
```

本版本是生产版API，不能从`CTP_PRODUCTION_MODE=true`推导账户为实盘，也不能据此确认期货/期权权限。6.7.7创建函数没有后来版本的生产模式参数；当前不支持false对应的评测版库，不兼容替换为另一SDK后直接使用。程序连接前检查库的版本前缀，后续升级还须重新核对头文件、动态库、接口行为和柜台兼容性。

## 在Ubuntu中验证

以下命令均在个人项目根目录执行。默认构建仍不要求SDK，原有三个回放程序不变。

```bash
cd /mnt/d/workspace/personal/option-combo-arb
cmake -S . -B build/linux-ctp -DCMAKE_BUILD_TYPE=Debug \
  -DOPTION_ARB_CTP=ON \
  -DOPTION_ARB_CTP_ROOT="$PWD/build/vendor/ctp-6.7.7"
cmake --build build/linux-ctp -j 2
ctest --test-dir build/linux-ctp --output-on-failure
./build/linux-ctp/option_arb_ctp_probe --version
./build/linux-ctp/option_arb_ctp_probe --check-config external/Parity-Arbitrage-System-Pro/.env
```

`--version`只加载动态库，不创建API对象或联网。实际读得两库均为`v6.7.7_20240607 15:51:36.7347`。`--check-config`只检查配置，预期打印：

```text
CONFIG VALID | connection_not_attempted | account_environment_unverified | trading_disabled
```

仅读取用户指定文件的CTP_USER、CTP_PASSWORD、CTP_BROKER_ID、CTP_APPID、CTP_AUTHCODE、CTP_TD_FRONT、CTP_MD_FRONT、CTP_PRODUCTION_MODE。不执行或source该文件，不继承策略参数、通知、备用前置或另一套账户。必需字段重复、缺失、超长及非法端口都会失败。不会打印凭据或SDK错误原文；错误保留数字代码。账户资料不复制到源码、不写Git、不推送。

## 真实只读观察：尚未执行

用户确认账户环境和只读连接范围，并选择有效三合约后，才运行以下模板。`simulation`与`live`是用户声明的账户环境，**不是SDK生产模式开关，也不会打开报单**。命令中的三个变量必须换为该环境真实可查询的合约，不使用历史示例自动下单。

```bash
timeout --signal=TERM --kill-after=5s 75s \
  ./build/linux-ctp/option_arb_ctp_probe --connect-read-only \
  external/Parity-Arbitrage-System-Pro/.env simulation \
  "$FUTURE" "$CALL" "$PUT"
```

程序在60秒内等候双通道登录、全部查询、三份订阅回报和三腿最近5秒内接收的有效盘口；外部75秒看门狗覆盖SDK启动/Release阻塞。成功只表示本次观察完成，打印`reconciliation_verified=false trading_enabled=false`。连续交易状态和源时间精度未验证，即使退出码0也不表示策略可用。断线、查询期间实时账户变化、接口失败、队列满等返回非0。SDK流文件放入唯一的`build/ctp-flow/`子目录；Linux进程使用0077 umask，此目录可能含账户状态，不能上传。

## 后续P2工作及完成条件

1. **本增量真实观察验收**：确认环境、三合约、前置/API兼容性，实际认证/登录/查询/行情；保留不含凭据的状态证据。当前未执行，不能用离线回调代替。
2. **订单身份与通道**：持久化账户/会话/订单/组合映射；报撤单、实时/查询成交去重键、平今平昨、错误及未知提交语义。当前探针不向OrderLedger写入查询结果。
3. **真实恢复协调**：订单、成交、今昨/冻结持仓及资金的非原子查询合并，处理实时交错、外部头寸、崩溃缺尾与重启。不得将结果包装成`SimulatedVerification`以绕过生产约束。
4. **生产政策与影子运行**：明确D01—D08、行情精度/状态、交易时段、费用/资金及权限，先记录信号与账本检查结果。
5. **获准测试环境交易验收**：真实三腿开平仓、部分成交、撤单竞态、断线/重连、未知提交和最终账本一致。实盘下单需要另行明确授权；性能试验仍独立授权。

当前P0/P1/P3仍保留原仿真行为。队列和查询检查属于新增L1证据，L2/L3仍未执行；测试覆盖矩阵保留未实现和局部覆盖缺口。
