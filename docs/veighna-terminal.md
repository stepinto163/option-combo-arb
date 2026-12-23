# VeighNa策略终端：历史回放与易达公共测试

## 运行边界

VeighNa运行在Windows电脑；C++策略及历史市场运行在Linux服务器。管理服务独立于桌面进程，桌面关闭、管理连接断开不发送撤单/平仓，也不停止策略。行情到策略、风控、下单、成交回报不经过Qt或远程管理网络。

本版本开放历史模拟：真实历史CSV → 现有PortfolioEngine → 历史市场/独立资金及对账 → 管理事件 → VeighNa委托、成交、持仓、资金。另支持切换易达供应商公共测试，Linux直接连接原生柜台，桌面不另建同账号交易连接。生产选项仍禁用，失败不会回退成模拟后显示连接成功。

历史资金模型目前支持IM/MO。本次功能基线为150万元、全部借款、年息3%、最多1份、五档、开7/平−4、0.5ms、种子20261201；不是滚动对边规则重新调参。滚动规则表仍需原工具生成，本界面暂不编辑或启动这类规则。

## 数据在哪里

历史文件预先复制到运行策略的主机，回放直接读服务器本地磁盘。先传选定日期，后续增量补充；桌面仅传参数和控制、接收结果，不能逐笔远程喂价后仍将网络延迟当作设定的撮合延迟。

本机WSL样本准备（Ubuntu执行，按实际路径调整）：

```bash
cd /mnt/d/workspace/personal/option-combo-arb
python3 tools/prepare_terminal_data.py \
  --source '/mnt/d/workspace/personal/option-combo-arb/data/IM2606 26.5.11-26.6.5/IM2606 26.5.11-26.6.5' \
  --target /home/loongx/option-arb-lab/data/IM2606-20260511-15 \
  --from 20260511 --through 20260515
```

工具保留原始CSV字节，逐文件SHA256核对，生成transfer-check.json；目标已有不同内容时拒绝覆盖。跨真实服务器先用scp/rsync复制所选日期及contracts.csv、清单，再核对文件哈希。原始行情及凭据不纳入Git。

## 多日连续回测

当前WSL服务已准备**2026-05-11至2026-05-15**五个交易日：205个CSV、4,609,652行，逐文件校验一致。此前只准备5月11日，因此不是简单修改结束日期就能回放其余天。

1. 关闭旧版终端后用下面的Windows命令重新打开，连接已有管理服务和SSH隧道。
2. 运行环境选**历史回放**；开始日期填`20260511`，结束日期填`20260515`。若本地保存过单日配置，结束日期需改一次；服务不会擅自覆盖用户保存的参数。
3. 速度填`600`可快放观察，`0`为最快运行；点击**开始回测**。速度不改变0.5ms模拟成交延迟。
4. 系统自动按日期接续行情，跨午休和休市，无需每天启动。上一日未平持仓、资金、成交账本和累计利息继续保留；下一交易日核对后区分今昨仓。
5. 查看**日志**中的交易日、委托/成交及对账；委托和成交的时间列显示完整日期。结束并不等于平仓，仍持仓会明确显示未平组合数。

多日表示同一个合约数据集内的连续运行，**不自动拼接不同到期月份、不执行自动换月**。更长区间先用数据准备工具复制同一合约的所需日期，将服务器`replay.ini`的`data_root/from/through`指向新数据范围；确认无活动任务后重启管理服务，再重新连接终端获取可用日期。不能只改桌面日期而缺少服务器行情。

当前本机模板：`/home/loongx/option-arb-lab/replay.ini`：

```ini
[replay]
data_root = /home/loongx/option-arb-lab/data/IM2606-20260511-15
from = 20260511
through = 20260515
```

### 日志口径

日志由核心真实合约、委托、成交、快照和控制回执生成，包含连接/运行状态、交易日与承接持仓、策略状态、门禁、独立对账次数、每笔委托变化与成交、回放结束。历史事件用历史交易时间，管理连接用当前时间，并分别标注。不是逐tick输出，也不把订单受理当作成交。原先只有控制回执被接到日志表，导致正常自动回测时日志为空；本次已补齐。

界面保留最近5,000条日志，右键可导出当前可见记录；完整核心事件和进程日志保留在服务器本次运行目录的`output/terminal/events.jsonl`与`core.log`。这两类日志分工不同：桌面为业务摘要，完整进程错误仍查`core.log`。切换运行清空旧视图，重连按序号补齐，重复成交不会增加日志或持仓。

## 查看赚了多少

交易表上方的**收益概览**显示当前所选运行的累计区间、期初资金和净收益，运行中随资金快照更新，结束后保留。委托、成交和资金表继续用于核对细节。

| 项目 | 口径 |
| --- | --- |
| 累计净收益 | 当前权益−期初资金，含浮盈亏，已经扣除费用和利息 |
| 已实现毛盈亏 | 累计已成交平仓部分的毛收益，包含组合部分平仓 |
| 浮动盈亏 | 期末/当前未平仓持仓估值产生的损益 |
| 不含浮盈亏净损益 | 已实现毛盈亏−本次全部手续费−累计利息 |
| 账户收益率 | 累计净收益÷期初账户资金（含借款），不是自有资金收益率 |

示例：2026-05-11—15、150万元，已实现毛盈亏7,320元，浮亏2,520元，手续费1,465.02元，利息521.40元，净收益2,813.58元，账户收益率0.1876%；不含浮盈亏净损益5,333.58元。期末仍有1组未平，浮亏未兑现。资金权益已扣费息，不能再扣一次；保证金、委托冻结是占用，不是损失。

这些公式适用于当前无中途出入金的独立历史账户。读当前运行的实际参数，不读左侧待启动配置；数据缺失显示—，估值陈旧明确标记。易达公共共享账户暂缺策略独立损益归属，收益概览显示—及原因，不能将共享账户变动归为本策略表现。

## 编译与服务启动

Ubuntu无需安装CTP/易达SDK即可验证历史模式：

```bash
cmake -S . -B build/terminal-linux -DCMAKE_BUILD_TYPE=Debug -DOPTION_ARB_CTP=OFF -DOPTION_ARB_YD=OFF
cmake --build build/terminal-linux --target option_arb_live --parallel 2
python3 tools/terminal_management.py \
  --template configs/replay-market.example.ini \
  --binary build/terminal-linux/option_arb_live \
  --directory build/terminal-service --port 8787
```

配置模板中的data_root、strategy.config、account.config均相对模板文件解析。远端改为服务器本地路径。管理服务只绑定127.0.0.1；初次生成access.json和connection.local.json，Linux权限0600。后者包含管理令牌，只留本机，不提交、不发送日志。服务运行目录必须独立，不复用未核对的旧运行目录。

长期测试使用系统服务或nohup维持管理进程，不把服务生存期绑定到桌面SSH交互会话。服务异常重启后，旧运行标记unknown并禁止新运行；当前不会自动接管未知策略进程，需独立核对。这与普通终端断连恢复不同。

## Windows桌面与SSH隧道

终端仓库：D:/workspace/personal/option-arb-terminal，分支codex/option-arb-terminal。首次安装：

```powershell
cd D:\workspace\personal\option-arb-terminal
py -3.13 -m venv build/terminal-venv
./build/terminal-venv/Scripts/python.exe -m pip install -r requirements-terminal.lock.txt
./build/terminal-venv/Scripts/python.exe -m pip install --no-deps -e .
```

真实服务器的连接形式（替换自己的用户/主机，采用正常SSH主机校验）：

```powershell
ssh -N -o ExitOnForwardFailure=yes -o ServerAliveInterval=5 -L 127.0.0.1:8790:127.0.0.1:8787 trader@server
./build/terminal-venv/Scripts/python.exe run_option_arb.py
```

界面填http://127.0.0.1:8790和服务器生成的管理令牌。也可传入仅本机保存的连接JSON：

```powershell
./build/terminal-venv/Scripts/python.exe run_option_arb.py --connection D:/path/connection.local.json
```

JSON为url、token两个字段；经隧道时url使用Windows本地转发端口。令牌不写入配置。远端直接HTTP地址被拒绝，应使用隧道或经正常证书验证的HTTPS入口。

## 界面操作语义

| 操作 | 结果 |
| --- | --- |
| 保存配置 | 保存环境和参数，下次启动使用；不修改当前运行 |
| 开始回测 | 校验后直接运行策略和模拟市场；满足条件自动报单、撮合，不再二次恢复 |
| 暂停策略 | 进入观察模式：行情、时间、成交回报、持仓、资金和独立核对继续；停止自动开仓、补腿、撤单和平仓 |
| 继续策略 | 根据当前盘口、订单和持仓继续决策，保留原成交事实、期限和风险门禁，不重开会话 |
| 撤销委托 | 进入观察模式，撤销本次运行已有在途委托；保留持仓，迟到成交继续记账 |
| 全部平仓 | 进入观察模式，人工指令执行本次运行全部持仓退出；独立核对持仓及在途归零才报告完成 |
| 回放速度／应用倍速 | 运行中调速：1×原速、0.1×慢放、600×加速、0最快；不改变模拟延迟、撮合模型和事件顺序 |
| 关闭／断开终端 | 仅停止桌面观察，服务端继续运行，不自动撤单或平仓 |

“开始回测”和“保存配置”固定在配置面板底部，不随参数滚走。顶部显示本次运行的策略状态、历史时间和实际生效倍速；配置区的倍速用于下次启动。

已移除“启动时暂停新开仓”“首批报单后暂停历史时间”两个勾选项，以及独立的历史时钟冻结按钮。旧本地配置里的这两个值不会被终端重新带入；服务拒绝携带旧暂停选项的启动请求。配置`replay.pause_on_order=true`也明确报错，不能再冻结首次报单后的撮合。底层`replay.start_paused=true`只保留离线程序直接启动观察模式的能力，不作为桌面默认流程。

观察模式不是冻结整个模拟市场，也不撤销已送出的委托；已挂订单仍可能成交。自动风险减仓也停止，风险状态和资金核对仍持续；柜台或交易所自身风控不受终端控制。手动平仓受已存在的订单状态、有效报价和风险门禁约束，不能保证立即成交。恢复时继续按当前历史时间检查期限，不把暂停时间从市场里删除。

易达公共测试有明确的最长运行期限，到期仍清理测试委托／持仓。这是供应商通讯验收的退出约束，不是生产策略的暂停规则。

正常使用：选择历史环境及参数 → 开始回测 → 查看委托、成交、持仓和资金。需要慢看时调整运行中倍速；需要停止自动交易时点暂停策略。回放结束可直接查看记录，不能把带人工干预的收益当作无人干预策略回测结果。

### 产品流程依据

- [VeighNa CTA回测](https://www.vnpy.com/docs/cn/community/app/cta_backtester.html)：配置后开始回测，随后查看结果。
- [VeighNa CTA策略](https://www.vnpy.com/docs/cn/community/app/cta_strategy.html)：初始化、启动、停止和编辑参数分开。
- [LEAN调试](https://www.quantconnect.com/docs/v2/lean-cli/backtesting/debugging)：IDE断点通过显式调试模式启用。

参考的是任务和操作的分离，不宣称这些产品的停止行为与本项目完全相同。本项目“暂停策略＝观察模式”依据用户明确要求；没有照搬上游策略引擎或变更撮合模型。

回执区分已提交、执行中、已完成、拒绝、失败、未确认。请求带唯一ID、运行身份、核心会话和有效期；重复同一请求不会重复执行，旧会话或过期指令被拒绝。断线期间未发送的桌面请求丢弃，响应丢失不推断未执行、不自动换ID重发。

重连按事件序号/文件游标补齐；显式重连或重开终端从完整事件重建，清理本适配器的VeighNa缓存。序号缺口先清空旧视图并重新同步，追上快照后才开放控制。资金按核心独立账户口径显示，available使用明确字段，不能用权益减冻结替代。缺失的逐腿浮盈、昨仓、冻结字段不显示伪零。

历史时间显示中国时区及微秒；金额显示两位小数，内部保留精度。回放结束可以仍持仓，不等于平仓完成。估值含陈旧报价时明确提示。

## 性能与生产限制

管理轮询、事件输出和回放节奏属于离线历史市场；当前文件事件桥有同步I/O，不能复制到实盘行情热路径。本轮易达桥采用定长事件、有界SPSC队列、独立写盘线程及单写者控制；订单/成交/回执队列满即报错并保留未决状态，展示快照可以跳帧。未测微秒性能，不承诺人工远程平仓的响应时间。

管理服务崩溃恢复、多操作者权限、生产持仓恢复、私人/生产柜台控制、托管网络中断等需另行验收。本机WSL SSH验证不等于真实异地或交易所机房验收。

## 验证记录

实际运行、失败修正、验证结果及未完成项见[当日工作备忘](task-memos/2026-12-19.md)。跨仓源码与终端测试见终端仓库OPTION-ARB.md及tests/verify_remote_history.py。

### 当前WSL验收环境

- Linux项目源码：/mnt/d/workspace/personal/option-combo-arb；原生构建与数据：/home/loongx/option-arb-lab。
- Linux管理端口8789、SSH回环端口2223、Windows转发端口8790。只用专用测试密钥，未开放默认22端口。
- Windows连接文件：D:/workspace/personal/option-combo-arb/build/terminal-linux-validation/connection.local.json。
- SSH主机公钥已通过本机读取核对并写入专用known_hosts，连接要求StrictHostKeyChecking=yes。

当前环境的Windows连接命令：

```powershell
$base = 'D:/workspace/personal/option-combo-arb/build/terminal-linux-validation'
ssh -N -p 2223 -i "$base/client_key" -o BatchMode=yes -o StrictHostKeyChecking=yes -o "UserKnownHostsFile=$base/known_hosts" -o ExitOnForwardFailure=yes -L 127.0.0.1:8790:127.0.0.1:8789 loongx@127.0.0.1
```

此命令占用一个窗口维持隧道；已有隧道时不要重复启动。另一窗口运行：

```powershell
cd D:/workspace/personal/option-arb-terminal
./build/terminal-venv/Scripts/python.exe run_option_arb.py --connection D:/workspace/personal/option-combo-arb/build/terminal-linux-validation/connection.local.json
```

本轮Linux服务与测试SSH进程不是开机自启。WSL重启后，先在Linux恢复已有本机测试配置：

```bash
sudo /usr/sbin/sshd -f /home/loongx/option-arb-lab/ssh-test/sshd_config
cd /mnt/d/workspace/personal/option-combo-arb
nohup python3 tools/terminal_management.py --directory /home/loongx/option-arb-lab/service --template /home/loongx/option-arb-lab/replay.ini --binary /home/loongx/option-arb-lab/build/option_arb_live --port 8789 --yd-template /home/loongx/option-arb-lab/yd-public.local.ini > /home/loongx/option-arb-lab/management.log 2>&1 < /dev/null &
```

仅在旧服务已停止且运行状态可核对时重启；若旧任务标记unknown，应检查实际进程和输出，不要手工改成completed。上述测试密钥、服务器目录和本地配置不随公开仓库发布，其他机器按自己的SSH部署流程建立环境。


## 易达公共测试接入（2026-12-19）

### 当前验证范围

Windows VeighNa → SSH隧道 → Ubuntu管理服务 → 原生C++/易达SDK → 供应商公共测试柜台。SDK为1.502.53.98；本次初始化7397个合约，仅SHFE/INE，未提供IF/IO、IH/HO、IM/MO。使用cu2701单手买开/卖平测试通讯、账本及资金；这不是股指期权套利验收，更不是生产实盘。柜台交易日20261218，测试行情携带历史日期，不冒充当前真实市场行情。

### 配置和启动

现有Linux原生build已启用`OPTION_ARB_YD=ON`和`OPTION_ARB_CTP_EXECUTION=ON`；当前工厂要求两者一起编译，CTP头文件版本6.7.7。仅按前面的历史专用OFF选项构建，不能连接易达。首次原生构建的SDK参数见[统一配置与通道启动](runtime-channels.md)。现有WSL可直接增量编译：

```bash
cd /mnt/d/workspace/personal/option-combo-arb
cmake --build /home/loongx/option-arb-lab/build --target option_arb_live option_arb_verify_public_flat --parallel 2
```

管理服务增加`--yd-template /home/loongx/option-arb-lab/yd-public.local.ini`即可同时提供两种环境。该本机模板按现有公共执行配置填写原生SDK路径、供应商公共连接资料及固定state_directory；不提交账号授权资料。服务端只接受指定公共端点/001账户/公共执行模式，核心再校验单合约。桌面只选择环境和5—120秒运行上限，不能借此改为私人账户；未传模板时易达选项不可用。

服务为每次运行生成独立配置，并设置：

```ini
[management]
enabled=true
terminal_directory=<本次运行目录>/output/terminal
[trading]
terminal_control=true
max_seconds=120
```

`terminal_control`仅供此公共执行模式；启动默认暂停开仓。state_directory跨运行保持不变，异常标记不能用新目录绕过。账户凭据保留服务器；运行配置Linux权限0600。已有管理进程时先核对没有活动任务，再停止重启，不启动第二个同端口服务。

### 界面操作

1. 运行环境选择“易达公共测试”。历史本金/回放速度等字段隐藏；界面显示公共测试账户及cu2701单手限制。
2. 点“连接易达测试”，等待柜台初始化和独立对账完成。
3. 点“继续测试”，核心提交一笔远离盘口的被动买开；委托表出现已受理订单。
4. 点“撤销委托”。核心进入观察模式并撤当前委托，回执完成只表示目标委托已终态，不表示仓位必然归零。
5. 再点“继续测试”，核心按有效盘口提交单手买开；成交与持仓表应出现真实柜台回报。
6. 点“全部平仓”。收到平仓成交后，再核对柜台订单、成交、持仓和资金，才显示归零完成。

这是受限执行验收流程，不由股指套利信号触发。持仓时关闭/重开桌面不会重启核心或自动平仓，但本测试有独立总时限，达到时限会清理；不能用这个120秒测试判断无限期运行行为。易达环境没有历史行情回放控制。

挂单等待最长30秒；发出撤单后另起8秒回报等待，不能沿用挂单起点。总运行时限到达后撤开仓在途、处理持仓；额外15秒仍未归零则失败并保留未决标记。管理服务另有独立进程看门狗。公共环境并不保证被动单永远不成交，迟到成交仍按账本处理。

切回“历史回放”恢复原参数；切换的是下次启动配置，当前查看的运行仍按自身环境标识。已有活动运行时不能叠加启动另一环境。运行记录切换时清理VeighNa本适配器缓存，避免混入旧账户/旧持仓。

### 资金口径

| 界面字段 | 易达数据来源及含义 |
| --- | --- |
| 账户权益 | 独立稳定查询的YDExtendedAccount.marketValue() |
| 可用资金 | SDK usable()，不自行用权益减保证金替代 |
| 保证金 / 手续费 | SDK Margin / Commission，全账户口径 |
| 委托冻结 / 利息 / 压力可用 | 本接口未提供对应完整值，显示“—”，不是0 |
| 资金待更新 | 最近独立查询版本尚未覆盖最新柜台变化；与网络连接是否正常分开 |

001为共享公共账户，其他合约已有保证金/手续费，所以本次cu2701归零不等于整个账户总保证金归零。核对的是本测试合约的多空今昨仓、冻结数量和在途；不得撤平别人的其他合约。终端订单/成交时间为核心观察到回报的时间，非交易所原始成交时间；不能据此测量微秒延迟。

### 实际验收及复跑

[脱敏验收摘要](testing/evidence/veighna-yd-20261219.json)记录完整资金快照和运行身份：

- 自动远程测试`20261219-134202-b19284fa`：3委托、1撤单、2成交、9次独立核对，末仓0；带仓关闭并重建整个MainEngine，核心PID不变、成交无重复，客户端资金与柜台快照一致。
- 可见界面`20261219-134250-3c76701e`：通过界面逐步执行上述流程，3委托、2成交、239次核对，平仓回执与持仓表均归零；资金表及顶部同源。
- 原30秒超时场景`20261219-134556-0cf3d3c8`：1委托、1撤单、0成交，3次核对后正常结束。
- 同一窗口切回历史`20261219-134518-678e3d21`：真实20260511 CSV，在暂停开仓状态完整回放，无订单；历史账户/资金替换公共账户缓存。另实际回放开启/关闭终端桥，15份交易、资金和对账文件逐字节一致。

Windows终端仓库执行（已有SSH隧道；会向供应商公共测试柜台发单）：

```powershell
cd D:/workspace/personal/option-arb-terminal
./build/terminal-venv/Scripts/python.exe tests/verify_remote_yd.py --connection D:/workspace/personal/option-combo-arb/build/terminal-linux-validation/connection.local.json --evidence build/remote-yd-check.json --execute-public-test
```

增加`--timeout-cleanup`复验30秒被动挂单超时后的撤单归零。不要与界面活动测试并行；输出和本机连接文件不提交Git。

### 失败保护与恢复边界

首次界面验收发现撤单等待误用挂单起始时间，导致过早报超时；已修正，并用上述真实公共测试复验。原失败运行`20261219-132601-82f03dfe`保留；恢复前运行只读程序确认cu2701多空今昨仓/冻结/在途均0，且查询完整稳定。核验结果为`complete=1 flat=1 orders_sent=0 cancels_sent=0`后才归档未决目录，没有直接删除标记冒充成功。

```bash
/home/loongx/option-arb-lab/build/option_arb_verify_public_flat --config /home/loongx/option-arb-lab/yd-public.local.ini
```

该程序不会报单、撤单或自行清理标记；只能核对固定公共测试合约，不是生产灾难恢复工具。核验前确认旧核心已退出，保留原失败记录；非0退出或共享账户状态变化时不得启动新测试。本机恢复证据在`/home/loongx/option-arb-lab/yd-recovery-evidence.json`。

仍未验证：生产CTP/YD账户、CFFEX三腿套利、Level-2深度行情、服务器崩溃后自动接管、跨日恢复、多操作者冲突和托管机房延迟。当前扩展不改变开平仓阈值、概率撮合、费用或借贷算法。


## 停止当前回测并从头重跑

1. 运行记录选中当前历史回测，点击左下角 **停止回测**。启动中、正常运行和慢速回放均可操作。
2. 等待状态变为 **已停止（部分回测）**。停止推进历史行情，保留截止时刻的委托、成交、持仓、资金及盈亏；未平仓不会被自动平掉。结果只覆盖已处理时段，不能作为完整配置区间的收益。
3. 按需修改左侧日期、初始资金、策略参数或倍速，点击 **重新回测**。新建独立运行，行情从起始日期开始，模拟账户、持仓、委托、手续费及利息重新初始化；旧运行仍可在运行记录中查看。无需先手工清空或删除结果。

“暂停策略”只是进入观察模式，行情和已有订单处理继续；“继续策略”接着当前状态运行。关闭终端也不停止服务端。停止回测后不能接着原轮继续，应重新回测。

停止仅限历史环境，不提供通过此按钮终止易达或生产进程的能力。收尾异常或超过30秒时会显示失败并保留部分结果，不冒充已正常停止。加载当日CSV期间可能需等待加载结束才响应。`inputs.csv`/`rows`仍表示已加载输入文件行数，实际推进范围以停止时刻、`batches`和事件流为准。

验收脚本（已启动Ubuntu服务与SSH隧道，且没有其他活动运行）：

```powershell
./build/terminal-venv/Scripts/python.exe tests/verify_replay_stop.py --connection D:/workspace/personal/option-combo-arb/build/terminal-linux-validation/connection.local.json --evidence build/replay-stop-verified.json
```

脚本在终端仓库执行；核对真实核心事件→管理接口→VeighNa缓存→Qt表格，覆盖持仓停止、0.1倍速停止、重跑空账户、旧请求隔离、自然结束、启动即停和易达环境拒绝。不会发出新的柜台交易。


## 中金所公共环境（2026-12-23）

新增40600配置模板及管理服务适配，见[中金所说明](testing/yd-cffex-public.md)。Windows只读行情已验，远端服务切换、报撤成交与桌面端到端尚未验；不是五档源。
