# 策略修改、编译、启动与报告操作手册

本手册运行的是**真实历史CSV驱动的离线回测**，不会连接CTP、不会向真实账户报单。推荐在已经打开的Ubuntu/SSH终端操作，避免每次启动WSL的额外等待。

## 1. 进入项目

Windows PowerShell只需先进入Ubuntu一次：

```powershell
wsl -d Ubuntu
```

下面所有命令都在Ubuntu终端执行，不是PowerShell：

```bash
cd /mnt/d/workspace/personal/option-combo-arb
export DATA_ROOT='/mnt/d/workspace/personal/option-combo-arb/data/IM2606 26.5.11-26.6.5/IM2606 26.5.11-26.6.5'
```

独立Linux服务器使用实际克隆目录与行情目录替换上述两个路径。原始行情没有上传GitHub，需要本机已有数据；数据根目录下必须有`pull_summary.json`及原有周/日目录。

## 2. 修改策略参数，不需要编译

编辑`configs/strategy.cfg`，或先复制为自己的场景文件：

```bash
cp configs/strategy.cfg configs/strategy-local.cfg
nano configs/strategy-local.cfg
```

| 键 | 默认场景 | 单位与含义 |
| --- | ---: | --- |
| `quote_depth` | 5 | 整数1—5；策略可见、可估值和可交易统一使用前N档 |
| `open_threshold_points` | 5 | 目标数量逐档加权后的开仓价差下限 |
| `repair_threshold_points` | 3 | 补腿时完整目标组合价差下限 |
| `exit_threshold_points` | −0.5 | 首日及后续交易日上午的反向平仓价差下限 |
| `exit_1030_points` | −1 | 后续交易日10:30后的平仓阈值 |
| `exit_1330_points` | −1.5 | 后续交易日13:30后的平仓阈值 |
| `exit_1430_points` | −2 | 后续交易日14:30后的平仓阈值 |

价格阈值单位是指数点，最小0.1点，比较使用`>=`，不含手续费和利息；负的平仓阈值不是组合总亏损金额。文件必须包含上述7项，未知键、重复键、非法数值会报错，不能静默启动默认策略。

`quote_depth=1`时，即使源文件有五档，目标数量在一档凑不齐也不能触发信号。`quote_depth=5`时逐档计算价量积，报单限价取凑足数量的最深档；模拟成交按各档价格分别记录，不把平均价当作真实报单价格。

资金配置使用`configs/capital-borrowed-1m.cfg`，默认100万元、全部借入、整批开仓：

| 参数 | 修改说明 |
| --- | --- |
| `initial_cents` / `borrowed_cents` | 单位分；100万元填100000000，自有资金情景借款填0 |
| `annual_rate` | 年化小数，默认0.03表示3%；2026-12-06用户指定借贷成本，不自动更新市场利率 |
| `funding_spread_bps` | 融资加点，单位基点 |
| `future_margin_rate` / `option_margin_rate` | 保证金比例小数；示例0.15，不代表真实柜台标准 |
| `open_utilization` / `liquidation_utilization` | 开仓预算及风险退出比例；风险规则保留 |
| `stress_move` | 标的压力幅度，例如0.10表示上下10% |
| `max_batch_units` | 一次开仓最大组合份数，范围1—5，还受盘口与资金限制 |
| `entry_mode` | 目前支持`batch`；`staged`尚未实现，启动会拒绝 |

撮合参数使用`configs/backtest.cfg`，Python回测入口默认自动读取：

```ini
latency_ms=10
loss_weight=1
```

`latency_ms`为报单/撤单延迟毫秒，范围0.001—5000、步长0.001ms（1微秒）；`loss_weight`为流动性流失和不利价格变化的惩罚权重，0—100，允许小数，不是损失百分比。想改为20ms、权重2，就把文件改为`latency_ms=20`、`loss_weight=2`。可用`--backtest-config configs/backtest-local.cfg`选择自己的文件；显式`--latency-ms`或`--loss-weight`优先于文件，省略的项仍读取文件。文件两项都必须提供，未知、重复、缺失及非法值均拒绝启动。

亚毫秒情景可使用`--backtest-config configs/backtest-0.5ms.cfg`，其中`latency_ms=0.5`表示500微秒，权重仍为1。首次更新至支持亚毫秒的源码版本需按下文编译一次；之后改参数不用编译。模型事件按整数纳秒调度，CSV和报告对亚毫秒事件显示6位秒小数；整数毫秒保留原3位格式。原始盘口仍约500ms一张，不能把插值成交模型当成真实微秒行情或实测通道性能。

只修改这些配置文件不需要编译。改变状态转换、概率公式、风险规则等代码逻辑则必须重新编译和测试。

例如把借贷年利率改为3%，在资金文件中设置`annual_rate=0.03`、`funding_spread_bps=0`，然后按下文命令重新运行回测。配置在启动时读取，不会热更新正在运行的进程；也不会改写已有报告。若额外设置`funding_spread_bps=50`，实际计息年利率为3.5%。

这些配置供下述历史CSV入口使用。`option_arb_sim xxx.events`及P3脚本仍使用各自脚本里的参数，不自动读取此文件。直接使用旧的位置参数调用`option_arb_backtest`且不传策略文件时，兼容默认仍为一档；日常操作推荐统一使用Python入口，避免混淆参数来源。

## 3. 修改C++代码后编译、测试

需要系统已安装`cmake`、支持C++20的编译器和`python3`。从项目根目录运行：

```bash
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Debug
cmake --build build/linux -j2
ctest --test-dir build/linux --output-on-failure
```

`build/linux/option_arb_backtest`是编译后的二进制。Python入口负责调用它、独立核验、生成报告；修改C++后直接运行旧二进制不会使用新代码。测试失败应先处理，不把失败版本结果作为已验证报告。

## 4. 回测一周并生成报告

```bash
REPORT_DIR="docs/reports/manual-week-$(date +%Y%m%d-%H%M%S)"
python3 tools/backtest_week.py \
  --data-root "$DATA_ROOT" \
  --week 2026-05-11 \
  --binary build/linux/option_arb_backtest \
  --strategy-config configs/strategy.cfg \
  --capital-config configs/capital-borrowed-1m.cfg \
  --backtest-config configs/backtest.cfg \
  --exit-mode spread-only \
  --output "$REPORT_DIR"
```

想使用自己的参数，把`--strategy-config`改为`configs/strategy-local.cfg`。`--quote-depth 1`可以临时覆盖文件的深度；生效值会保存到报告目录。

`--exit-mode spread-only`取消第二日14:50定时退出，保留价差、资金风险和异常退出；`scheduled`保留定时退出。不填写该参数时仍是`scheduled`，并非取消定时退出。

`latency_ms=10`是假设报单到达撮合端的10毫秒，不是每笔订单保证10毫秒成交。行情快照间隔仍由原始CSV决定；模型允许在两张快照之间撮合。此配置由Python入口读取并传入现有二进制；直接运行C++二进制仍使用其位置参数，不会自动读取backtest.cfg。

## 5. 回测整个数据集

```bash
REPORT_DIR="docs/reports/manual-full-$(date +%Y%m%d-%H%M%S)"
python3 tools/backtest_week.py \
  --data-root "$DATA_ROOT" \
  --start 2026-05-11 --end 2026-06-05 \
  --binary build/linux/option_arb_backtest \
  --strategy-config configs/strategy.cfg \
  --capital-config configs/capital-borrowed-1m.cfg \
  --backtest-config configs/backtest.cfg --exit-mode spread-only \
  --output "$REPORT_DIR"
```

输出目录必须为空，避免覆盖旧证据。同一套数据、配置、模型与随机种子应得到确定性结果；默认种子20261201、损失权重1、共同因素0.5、最大插值跨度1000ms，可通过`--help`查看参数。

## 6. 查看与重新生成报告

回测入口会自动生成报告，不需要另跑绘图工具：

| 文件 | 内容 |
| --- | --- |
| `report.html` / `report.md` | 中文汇总、开平事件、逐腿成交与资金结果 |
| `strategy-config.cfg` / `capital-config.cfg` / `backtest-config.cfg` | 本次实际采用的参数快照，包含命令行覆盖后的值 |
| `run-metadata.json` | 完整命令、源文件/二进制哈希、输入清单、参数及运行状态 |
| `orders.csv` / `fills.csv` | 每笔订单和每一档的模拟成交 |
| `account-breakdown.json` | 首个完整组合、保证金最高、可用最低及期末的资金拆解；在报告收益率之前展示 |
| `probabilities.csv` | 每档概率、抽样值、容量与档位编号`level` |
| `cycles.csv` / `capital.csv` | 组合周期与资金快照 |

WSL下可用Windows资源管理器打开报告目录，然后双击`report.html`：

```bash
explorer.exe "$(wslpath -w "$REPORT_DIR")"
```

已有交易日志，只想重新核验并生成报告：

```bash
python3 tools/regenerate_report.py "$REPORT_DIR"
```

收益率以初始账户本金为分母，分别展示包含及排除全部浮动损益的口径，均扣实际已发生手续费和利息。简单年化使用365自然日及回测实际经过时长。夏普使用含浮动损益的每日末次权益快照、样本标准差和252交易日；默认无风险年利率0，与借款利率独立。可仅修改报告基准，不重跑交易也不重新编译：

```bash
python3 tools/regenerate_report.py "$REPORT_DIR" --risk-free-rate 0.02
```

该参数表示夏普基准为年化2%，保存到`report-settings.json`，下次省略参数沿用此值。`daily-returns.csv`保存逐日权益、收益及陈旧标志，`performance-metrics.json`保存统计结果和输入哈希。样本不足、零波动或非正权益时夏普不可用；陈旧估值保留并标示，不因其可能包含浮亏而剔除。短样本年化与夏普不代表全年预期或正式收盘净值绩效。

重新生成仍需要元数据记录的原始CSV路径可访问；不会重跑交易策略，也不会把修改后的配置应用到旧成交。更改参数必须新建目录完整回测。新深度模式的报告含事件表；旧版交互图不作为新模式的深度执行证据。

## 7. 如何判断运行成功

程序退出码为0，且`run-metadata.json`的`state`为`completed_and_independently_checked`，表示本次离线核验完成；检查`report.html`是否有“执行提前停止”或“期末仍有持仓”。后两种状态不能当作全部平仓。

期末未平仓浮盈亏、已实现损益、手续费和借款利息分开展示。回测通过不代表实盘接口验收或盈利保证。WSL代理/systemd启动警告与策略撮合耗时应分开判断；本手册不修改系统环境。
