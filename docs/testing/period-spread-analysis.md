# 2026年20日150万元7/−4价差区间图

[打开完整区间图](../reports/2026-05-11-to-06-05-spread-range-1.5m-open7-exit4/report.html) · [原资金与交易报告](../reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4/report.html)

覆盖2026-05-11—06-05共20交易日，IM2606/MO2606。账户150万元全部借入、年息3%、五档可见且可交易、模拟延迟0.5ms、开仓≥7点、补腿≥3点、反向平仓≥−4点。此图只复用原回测交易，不重新撮合或改变收益。

## 看图

- 10个实际交易行权价8100—9000，原交易均为1份，即1期货:2Call:2Put；每个K单独计算20日曲线，不把不同行权价拼接。
- Line1＝K＋Call bid－Put ask－Future ask；Line2＝Future bid－K－Call ask＋Put bid。三腿价格用所需数量的五档加权均价，缺量或无效盘口按原全年图规则标记。
- 68个归零周期全部保留，67个完整建仓后退出，1个缺腿处置后归零；模拟成交、报单与撤单请求按原记录标注。表中毛损益及手续费不等于扣全账户利息后的净收益，完整账单见原报告。
- 默认展示最长持仓周期对应的K，是事后展示选择。下方任一周期的定位按钮会切换到其K并放大持有区间；只在当前曲线上显示属于该K的事件。
- 采用全年图同一统计、配对和交互算法：分钟中位数/P10—P90、单日全部观察点、无效条件、每日区间、ADF/KPSS与事后变点、历史位置和右删失等待。统计描述不保证将来回归，也不是新的回测收益。
- 主HTML内嵌分钟数据，可独立离线查看；单日全部点需要同目录`_days/`。该目录和原始行情不上传Git。

## 生成及核验

在项目根目录PowerShell执行，沿用已有分析环境；输出目录须不存在：

```powershell
.\build\chart-venv\Scripts\python.exe tools/analyze_period_spreads.py docs/reports/2026-05-11-to-06-05-depth5-1.5m-rate3-0.5ms-open7-exit4 --output docs/reports/2026-05-11-to-06-05-spread-range-1.5m-open7-exit4
.\build\chart-venv\Scripts\python.exe tests/check_period_spread_report.py docs/reports/2026-05-11-to-06-05-spread-range-1.5m-open7-exit4
python tools/render_document_index.py
```

生成器从早期回测的真实输入合约名推导缺少的月份元信息，并验证三腿同月，不改原run-metadata.json。manifest记录推导结果、源报告和行情哈希、实际生成源码以及输出哈希。源报告生成前后字节一致才能写完成状态。

旧版`2026-05-11-probability-10ms`的两份图只覆盖5月11—15日，采用旧参数/买卖一口径；本图才是150万元7/−4五档20日方案的区间图。2025全年图仍保持原文件，二者共享计算代码，不混用交易记录。

本次生成后仅修正Git换行/空白规则；实际生成源码无损保存在generation-source.py.gz，manifest区分生成时哈希与收尾版本哈希。HTML与分钟/日数据未改变。


## 2026年12月13日补充

原入口已增加Line3价差中轴、独立开关及决策时刻投影，详见[公式、解释与核验](spread-midpoint.md)。原交易和收益不变；此前“原文件不变”仅指首次生成，本次明确更新图形，旧来源另行归档。


## 价差K线更新

原入口默认增加[K线与开平标记对齐](spread-candles.md)，远景合并周期、放大恢复分钟，单日保持逐点。图头可切回原中位数折线；原统计及交易收益不变。
