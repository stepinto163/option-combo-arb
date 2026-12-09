# 2025年波动行情回测

[结果总览及两段开平明细](../reports/2025-volatile-periods-1.5m-open7-exit4/report.html)：4月已实现净−885.28元、浮亏720元、1组未平；9月净＋4,441.23元、13周期归零。两段均无资金缺口。4月最大账面回撤约21.77万元对应宽价差/缺侧/不足量估值，报告列出真实盘口证据，不能视为已实现损失或可立即清算价格。

原始数据位于`data/25年波动行情数据`。先用脚本扫描四段期货数据的日内高低价及首价，按`(最高−最低)/首价`统计振幅，再冻结两段回测日期；没有按策略收益选样，也没有重新优化参数。

- IM2506/MO2506：2025-04-01至04-11，共8个交易日。4月9日日内振幅约8.35%，4月7日约7.03%；从4月1日开始保留节前建仓和跨假期风险，而非只在大跌当天空账户启动。
- IM2509/MO2509：2025-09-01至09-05，共5个交易日。9月4日振幅约4.11%，9月5日约3.36%，覆盖下跌后反弹。
- 其余两段已列入`selection.json`波动扫描，暂未回测。两段账户独立，不能把净收益简单相加当连续投资收益。

统一配置：150万元全部借入、年息3%、开仓7点、补腿3点、四个平仓阈值均−4点、可见和可交易前五档、0.5ms、概率权重1、随机种子20261201。不缩量、不追加概率惩罚、不重新调参；保留资金/异常退出，取消定时退出。费用及15%保证金沿用统一对照情景，尚未还原2025年每日真实费率/期货公司保证金。

## 合约入口

增加`--contract-expiry YYYY-MM-DD`后，回测从数据根目录的`contracts.csv`读取真实月份和行权价范围，明确建立合约ID、Call/Put和保证金行权价映射。不会将2025年价格改名冒充IM2606，也不会平移真实价格或行权价。

清单必须包含一个IM期货，以及同月份MO、连续100点行权价的完整C/P清单。每日期货文件必须有数据；期权文件可只有合法表头，表示该日没有报价，不生成零价或前值填充行情。文件缺失仍报错，原始行数与采集清单核对。

4月真实数据存在跌停附近买侧价格为空。资金估值单独处理：单侧价格为空时采用当前另一侧作指示价；双侧都为空时沿用最后已观察参考价，标记不可执行/陈旧。该参考值不能视为立即清算价；策略和模拟撮合仍使用真实空盘口，不前值填充可交易数量。缺失报价绝不能估成零资产。

到期日显式提供，不自动猜测节假日顺延：IM2506/MO2506为2025-06-20（[中金所交割通知转载](https://jrapp.jrqh.com.cn/detail/7112)），IM2509/MO2509为2025-09-19（[到期通知](https://futures.pingan.com/pinganqihuogonggao/1758068705915.shtml)）。回测结束必须早于到期日，本轮未实现到期结算。

## 运行

Ubuntu项目目录执行；更新适配器后编译一次，后续日期与配置变化不需要重新编译。

```bash
cmake --build build/linux -j2
ctest --test-dir build/linux --output-on-failure
python3 tools/backtest_volatile_periods.py \
  --data-root 'data/25年波动行情数据' \
  --output build/backtests/my-2025-volatile-periods
```

输出目录须为空。串行运行，逐段1500秒进程组看门狗；日志保存到各段`*-run.log`，控制台只打印摘要。`selection.json`记录选样和状态，`report.html`为汇总，子目录包含开平事件、资金账单和独立核验。

超过5MB的资金审计CSV本机保留，Git只归档无损`.csv.gz`及SHA256；原始行情不上传。克隆后如需展开这两份审计文件，可在对应报告的`april`目录执行`gzip -dk capital.csv.gz capital-positions.csv.gz`。直接查看HTML报告不需要解压。

单独指定日期的命令：

```bash
python3 tools/backtest_week.py \
  --data-root 'data/25年波动行情数据/IM2506 25.4.1-25.4.15' \
  --start 2025-04-01 --end 2025-04-11 --contract-expiry 2025-06-20 \
  --strategy-config configs/strategy-candidate-open7-exit4.cfg \
  --capital-config configs/capital-borrowed-1.5m.cfg \
  --backtest-config configs/backtest-0.5ms.cfg --exit-mode spread-only \
  --output build/backtests/my-april
```

未提供`--contract-expiry`保留旧IM2606入口，避免改变既有脚本含义。其他月份的旧价差/价格绘图尚未适配，入口明确拒绝，不把错误月份的线与真实成交叠加。报告的开平事件和资金核验支持本次两个真实月份。
