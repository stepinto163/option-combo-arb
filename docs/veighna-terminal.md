# VeighNa策略终端与远程历史回放

## 运行边界

VeighNa运行在Windows电脑；C++策略及历史市场运行在Linux服务器。管理服务独立于桌面进程，桌面关闭、管理连接断开不发送撤单/平仓，也不停止策略。行情到策略、风控、下单、成交回报不经过Qt或远程管理网络。

本版本开放历史模拟：真实历史CSV → 现有PortfolioEngine → 历史市场/独立资金及对账 → 管理事件 → VeighNa委托、成交、持仓、资金。未接入桌面的易达测试及生产选项明确禁用，不会回退成模拟后显示实盘成功。终端不另建同账号交易连接。

历史资金模型目前支持IM/MO。本次功能基线为150万元、全部借款、年息3%、最多1份、五档、开7/平−4、0.5ms、种子20261201；不是滚动对边规则重新调参。滚动规则表仍需原工具生成，本界面暂不编辑或启动这类规则。

## 数据在哪里

历史文件预先复制到运行策略的主机，回放直接读服务器本地磁盘。先传选定日期，后续增量补充；桌面仅传参数和控制、接收结果，不能逐笔远程喂价后仍将网络延迟当作设定的撮合延迟。

本机WSL样本准备（Ubuntu执行，按实际路径调整）：

```bash
cd /mnt/d/workspace/personal/option-combo-arb
python3 tools/prepare_terminal_data.py \
  --source '/mnt/d/workspace/personal/option-combo-arb/data/IM2606 26.5.11-26.6.5/IM2606 26.5.11-26.6.5' \
  --target /home/loongx/option-arb-lab/data/IM2606-20260511 \
  --from 20260511 --through 20260511
```

工具保留原始CSV字节，逐文件SHA256核对，生成transfer-check.json；目标已有不同内容时拒绝覆盖。跨真实服务器先用scp/rsync复制所选日期及contracts.csv、清单，再核对文件哈希。原始行情及凭据不纳入Git。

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

JSON为url、token两个字段；经隧道时url使用Windows本地转发端口。令牌不写入环境草稿。远端直接HTTP地址被拒绝，应使用隧道或经正常证书验证的HTTPS入口。

## 界面操作语义

| 操作 | 结果 |
| --- | --- |
| 保存环境草稿 | 保存下次启动参数，不修改运行中的实例 |
| 启动历史策略 | 服务校验配置后创建独立运行目录及C++进程 |
| 暂停新开仓 | 禁止新仓，已有持仓、补齐及风险处置继续 |
| 恢复新开仓 | 门禁就绪且无未完成撤平时恢复 |
| 撤销在途委托 | 暂停新开仓，撤当前目标订单；迟到成交仍可能产生仓位，不代表归零 |
| 平仓并核对 | 暂停新开仓，核心按后续有效历史盘口退出；独立核对持仓和在途均归零才完成 |
| 暂停/继续历史时间 | 仅研究回放时钟；与暂停开仓不同，撤平时自动继续时钟以接收回报 |
| 首批报单后暂停历史时间 | 首次报单断点，便于观察在途并测试撤单，不改变模拟延迟参数 |
| 关闭/断开终端 | 停止桌面观察，不发撤平、不终止服务端策略 |

回执区分已提交、执行中、已完成、拒绝、失败、未确认。请求带唯一ID、运行身份、核心会话和有效期；重复同一请求不会重复执行，旧会话或过期指令被拒绝。断线期间未发送的桌面请求丢弃，响应丢失不推断未执行、不自动换ID重发。

重连按事件序号/文件游标补齐；显式重连或重开终端从完整事件重建，清理本适配器的VeighNa缓存。序号缺口先清空旧视图并重新同步，追上快照后才开放控制。资金按核心独立账户口径显示，available使用明确字段，不能用权益减冻结替代。缺失的逐腿浮盈、昨仓、冻结字段不显示伪零。

历史时间显示中国时区及微秒；金额显示两位小数，内部保留精度。回放结束可以仍持仓，不等于平仓完成。估值含陈旧报价时明确提示。

## 性能与生产限制

管理轮询、事件输出和回放节奏属于离线历史市场；当前文件事件桥有同步I/O，不能复制到实盘行情热路径。未来原生实盘桥必须沿用有界队列、异步输出及单写者控制事件。未测微秒性能，不承诺人工远程平仓的响应时间。

管理服务崩溃恢复、多操作者权限、生产持仓恢复、真实柜台人工控制、托管网络中断等需另行验收。本机WSL SSH验证不等于真实异地或交易所机房验收。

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
nohup python3 tools/terminal_management.py --directory /home/loongx/option-arb-lab/service --template /home/loongx/option-arb-lab/replay.ini --binary /home/loongx/option-arb-lab/build/option_arb_live --port 8789 > /home/loongx/option-arb-lab/management.log 2>&1 < /dev/null &
```

仅在旧服务已停止且运行状态可核对时重启；若旧任务标记unknown，应检查实际进程和输出，不要手工改成completed。上述测试密钥、服务器目录和本地配置不随公开仓库发布，其他机器按自己的SSH部署流程建立环境。
