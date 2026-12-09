# 持续低深度容量压力

本轮只回答：真实历史价格路径不变，盘口长期变薄时，策略的开平机会、成交、缺腿和资金状态怎样变化。它不是程序负载测试，也不是对极端行情风险的完整验收。

已完成的20日结果见[三场景对照报告](../reports/2026-05-11-to-06-05-depth-capacity-stress/report.html)。

## 固定条件与场景

原始100%、保留50%、保留20%三个场景各自从空账户开始，依次回放同一日期区间。固定150万元全部借入、年利率3%、开仓7点、补腿3点、各时段平仓−4点、0.5ms、概率权重1、种子20261201、可见与可交易前五档。保留资金风险与异常退出，关闭第二日定时退出。默认策略文件不变。

| 变更 | 做法 |
| --- | --- |
| 数量 | 每个合约、每张盘口、买卖各五档分别计算`floor(原数量 × retained_percent / 100)` |
| 零档 | 删除零数量档，剩余档位按原顺序前移；不补一手，不获取原CSV之外的第六档 |
| 价格与时间 | 幸存档位价格、成交价字段、时间戳、行情顺序不改；最佳可执行价可能因零档移除而变化 |
| 前后盘口 | 都在CSV适配器边界转换；后盘口只进入模拟柜台，不提前交给策略 |
| 概率 | 仍按转换后的前后盘口计算留存、价格不利变动和延迟；不再叠加一次深度惩罚 |
| 空侧估值 | 该侧无可执行档，禁止成交；原始该侧最佳价只用于指示估值，有持仓时标记估值不可执行 |

整数取整意味着名义20%不等于总数量精确保留20%；1—4手的档位在20%场景会消失。档位移动会影响最佳价、VWAP、开平阈值和资金估值，因此不能预期成交次数或净收益随压力强度单调变化。

既有概率模型对空前盘口返回`invalid_previous`，空后盘口返回`missing_bracket`，均不成交。本轮没有改成精确模拟撤单的微观结构模型。0.5ms是模拟参数，原始约500ms快照无法还原真实亚毫秒队列。

## 编译与运行

以下命令在Ubuntu项目目录执行。只在首次取得本次C++适配器更新时编译；之后调整压力配置不需要重新编译。

```bash
cd /mnt/d/workspace/personal/option-combo-arb
cmake --build build/linux -j2
ctest --test-dir build/linux --output-on-failure
python3 tools/run_depth_stress.py \
  --data-root 'data/IM2606 26.5.11-26.6.5/IM2606 26.5.11-26.6.5' \
  --output build/backtests/my-depth-capacity-stress
```

默认日期2026-05-11至2026-06-05，可通过`--start`和`--end`指定。输出目录必须为空。三个场景串行运行，各自有1500秒进程组看门狗；内部引擎另有超时。失败保留现场，`study.json`记录状态，不将中断结果当作完整通过。

已完成后只刷新汇总（先核对归档证据哈希，不重跑交易）：

```bash
python3 tools/run_depth_stress.py --refresh --output build/backtests/my-depth-capacity-stress
```

单独测试自定义比例时，复制配置并改`retained_percent`（整数1—100），例如：

```bash
python3 tools/backtest_week.py \
  --data-root 'data/IM2606 26.5.11-26.6.5/IM2606 26.5.11-26.6.5' \
  --start 2026-05-11 --end 2026-06-05 \
  --binary build/linux/option_arb_backtest \
  --strategy-config configs/strategy-candidate-open7-exit4.cfg \
  --capital-config configs/capital-borrowed-1.5m.cfg \
  --backtest-config configs/backtest-0.5ms.cfg \
  --depth-stress-config configs/stress-depth-50.cfg \
  --exit-mode spread-only \
  --output build/backtests/my-depth50
```

未指定压力配置或指定100%保持原行为。`configs/stress-depth-50.cfg`和`configs/stress-depth-20.cfg`为独立压力配置，不写入生产行情设置。全矩阵入口的名称对应固定百分比，不应把50配置改成另一数值；其他比例用单场景入口。

## 结果与核验

- 总报告`report.html`：已实现/浮动净损益、记录快照最大回撤、最低可用资金、最高实际/假设压力占用、补腿周期、未完整建仓周期、未平及执行停止状态。
- “进入补齐检查”按决策kind=2/3统计不同周期；“实际开仓补单/重报”按初始三腿委托之外出现额外开仓单统计。旧`cycles.csv`的`repair_rounds`计数包含正常完成后的撤后核对，不能直接当作补单次数。
- 各场景`report.html`：开平原因、报撤单、成交、三腿损益和资金账单；`run-metadata.json`记录原数据哈希、二进制哈希、有效配置及验证状态。
- 概率核验从原始CSV独立缩量，重建档位、数量预算、随机数及逐笔成交；资金核验独立重建报价、费用、利息、保证金及空盘口/陈旧标志。
- 原始820个CSV不复制、不改写；转换在内存中进行。100%基线需要与既有同参数结果对照，防止压力功能改变普通回放。
- 旧价差/价格绘图入口尚未适配缩量后的盘口，因此对压力报告明确拒绝绘图，防止用原始价差图解释压力成交；普通历史报告绘图不变。

“期末归零”只适用于该场景的实际回放结果。减少开仓导致风险指标下降，不表示原有持仓更耐受危机。未平仓且盘口为空时，报告估值不能作为可立即实现的清算收益。

## 后续独立场景

持仓后突发流动性消失、单腿中断、撤单延迟、价差反向扩大、保证金上调、价格/波动率联合冲击、反向压力阈值、多种子稳健性尚待单独实现和验证。本轮不据此给出安全杠杆或最低充分本金结论。
