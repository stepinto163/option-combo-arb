# 2025全年双向价差交互图

[打开全年图](../reports/2025-full-year-spread-range/report.html)。这是既有全年回测的行情分析图，不重新运行交易，也不修改策略参数。

## 范围与阅读方法

覆盖2025年1月2日至12月31日的243个交易日、IM2503/IM2506/IM2509/IM2512/IM2603五个合约区间。为117个交易周期涉及的40种“合约＋行权价＋份数”分别计算曲线，保留两种开仓方向、1份/2份及最后一组未平仓。

全年总览每个区间默认展示该区间最长持仓周期对应的固定行权价和份数。这是事后选择的展示窗口，不是可用于盘前决策的选样规则；切换区间后可选择该区间其他实际交易组合。不同合约、行权价、份数不连线，五段独立回测不能视作一个连续换月账户。

- Line1＝K＋Call bid－Put ask－Future ask，卖合成、买期货。
- Line2＝Future bid－K－Call ask＋Put bid，买合成、卖期货。
- 报价按五档累计足量加权，1份为1:2:2，2份为2:4:4。深度不足、错时、陈旧、异常盘口和非连续竞价分别标记，不补零。
- 主图默认分钟中位数，可勾选分钟P10—P90范围。选择单日查看全部合并毫秒观察点；同毫秒采用各腿最后一条报价，不等同于策略逐条回调顺序。
- 线条开关、日期、缩放和纵轴适配位于图上方。开平仓表的定位按钮显示对应组合与持有区间；事件包括报单、模拟成交和撤单。
- 日分位、ADF/KPSS、变点和等待统计均按固定组合分别计算。变点是事后分析；历史位置只用开仓前已结束的分钟。等待样本可能重叠，未到退出目标的样本保留为右删失，不是成交笔数或未来收益保证。

## 文件与复制

主HTML内嵌全部分钟曲线、统计与交易事件，可单独复制并离线打开。单日全点需要同目录的`_days/`，缺失会明确提示，不影响分钟总览。原始行情、`_days/`和编译环境不纳入Git；主报告、压缩分钟载荷、生成清单及工具纳入Git。

## 本机生成与核验

在项目根目录的PowerShell执行（已有chart-venv分析环境）：

```powershell
.\build\chart-venv\Scripts\python.exe tools/analyze_year_spreads.py docs/reports/2025-full-calendar-1.5m-open7-exit4 --output docs/reports/2025-full-year-spread-range
.\build\chart-venv\Scripts\python.exe tests/test_year_spreads.py
.\build\chart-venv\Scripts\python.exe tests/check_year_spread_report.py docs/reports/2025-full-year-spread-range
```

输出目录必须不存在，重新生成使用新目录。生成器串行读取原回测清单指定的真实CSV并校验哈希；不会把全部原始行情载入对话。依赖沿用`spread-range-analysis.md`的图表环境，完整核验还需本机Edge与Playwright。

`manifest.json`记录原始行情、交易证据、日归档与生成源码哈希。核验程序检查243日/40系列/117周期、原交易记录不变、所有日归档，再按原始CSV独立逐档计算两方向价格，并实际操作Edge页面。此验收限于离线图表，不代表真实CTP成交或撮合模型校准。


## 2026年12月13日补充

原入口已增加Line3价差中轴、独立开关及决策时刻投影，详见[公式、解释与核验](spread-midpoint.md)。原交易和收益不变；此前“原文件不变”仅指首次生成，本次明确更新图形，旧来源另行归档。


## 价差K线更新

原入口默认增加[K线与开平标记对齐](spread-candles.md)，远景合并周期、放大恢复分钟，单日保持逐点。图头可切回原中位数折线；原统计及交易收益不变。
