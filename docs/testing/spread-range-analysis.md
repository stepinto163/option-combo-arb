# 固定执行价的双向价差与震荡区间分析

入口：[IM2512全区间交互图](../reports/2025-IM2512-spread-range/report.html)。本次覆盖2025-09-16至12-15的59个交易日，固定K=7400和1:2:2手，重点标出组合2于9月18日开仓、10月21日平仓。源数据为原全年回测清单中177个CSV，哈希逐一核对；不重新运行交易引擎，不调整策略参数。

## 看图方法

- 全区间默认显示每分钟有效观察点的中位数。可勾选分钟内P10～P90，缩放、拖动、使用底部滑块；纵轴可适配当前窗口。
- 选线控件直接位于图上方。Line1为深蓝实线，Line2为深橙虚线，既按颜色也按线型区分；取消勾选即可隐藏。
- 选择某个交易日后按需加载该日全部观察点；支持查看条件不满足的灰叉与失败原因。不跨日继承盘口、不插值。
- 黑菱形/方形为原日志中的开/平决策价差；下方▲报单、○模拟成交、×撤单。同一时刻的三腿事件合并悬停展示；其他同K组合只标事件，不把其不同手数当成此曲线的可执行量。
- 固定执行价后，曲线不会因为ATM切换而变成另一组期权。此图不表示整个账户所有执行价的机会，也不把盘口通过等同于可以下单。

## 公式与数量

Line1 = K + Call卖出均价 − Put买入均价 − Future买入均价。

Line2 = Future卖出均价 − K − Call买入均价 + Put卖出均价。

前5档逐档凑足期货1手、Call/Put各2手后计算均价；数量不足保留空值与失败标志，不能用买卖一代替。三腿时间差不超过100ms，新鲜度1秒，单合约买卖价差不超过100点；检查连续交易时段、盘口双侧和档位顺序。行情能力和源清单沿用原离线回测，不声称已验证真实柜台。

同一时刻多条行情采用末张已出现盘口形成分析快照，不逐次重演核心所有同时间回调。实际开仓7.2、平仓−4的两个决策点已与原日志逐一核对；此聚合约定不替代完整订单引擎。

## 数学方法与本次结果

1. **分位区间**：每分钟只用合格盘口计算中位数，再按分钟等权计算每日/全段P10、P50、P90，减少报价密集时刻对分布的影响。所谓主要区间是中间80%分钟样本，不是极值边界或置信区间。
2. **开仓前历史分位**：最近5个有录制的交易日期，含当天已结束的分钟，排除开仓所在分钟及之后数据。9月18日只有两个完整日及早盘，526个有效分钟；Line1 P10/P50/P90为3.80/6.10/8.30，开仓7.2约在74.52百分位。历史不足，不支持直接宣称开在长期低位。
3. **平仓可达性**：同一历史窗口的Line2 P10/P50/P90为−15.80/−13.73/−11.40，固定平仓门槛−4明显高于这一主要区间。开仓时Line2为−14.4；开仓后至实际平仓决策前，合格重建盘口达到−4的观察点为0。
4. **平稳性诊断**：对59个每日中位数用statsmodels的ADF和KPSS。Line1 ADF p≈0.155，Line2≈0.789，两者KPSS p≤0.01；没有支持全区间围绕固定水平稳定震荡。检验不等于未来走势或盈利概率。
5. **事后变点**：ruptures PELT，标准化每日中位数、L2成本、最短5日、penalty=3×ln(N)，两个方向均检出10月21日候选变点。算法使用全样本，只用于解释，不能回填成9月18日已知信息。
6. **首次到达时间**：每天09:35后首个Line1≥7作为观察起点，寻找之后首次Line2≥−4。43个起点均在数据结束前到达，中位等待1.9945个自然日。起点可重叠，未模拟账户/费息/撮合；不等于43笔可实现交易，也不据此改变策略。

事后分段（同一K，按有效分钟中位数统计）：

| 区间 | Line1 P10 / P50 / P90 | Line2 P10 / P50 / P90 |
|---|---|---|
| 09-16～10-20 | 5.45 / 9.20 / 13.65 | −20.60 / −16.25 / −12.60 |
| 10-21～12-15 | 0.60 / 3.20 / 7.10 | −10.40 / −6.60 / −2.80 |

这说明本季度存在区间变化，也暴露固定开平门槛的适用性问题。尚未完成滚动窗口参数筛选和样本外回测，不能把这些事后区间作为新的交易参数。

官方资料：[statsmodels ADF/KPSS](https://www.statsmodels.org/stable/examples/notebooks/generated/stationarity_detrending_adf_kpss.html)、[ruptures变点检测](https://centre-borelli.github.io/ruptures-docs/)。

## 重复生成

Windows PowerShell，在个人项目目录运行。现有分析环境为`build/chart-venv`；新环境可先执行`python -m venv build/chart-venv`。

```powershell
cd D:\workspace\personal\option-combo-arb
.\build\chart-venv\Scripts\python.exe -m pip install -r tools/requirements-spread-analysis.txt
.\build\chart-venv\Scripts\python.exe tools/analyze_spread_range.py `
  docs/reports/2025-full-calendar-1.5m-open7-exit4/IM2512 `
  --output docs/reports/2025-IM2512-spread-range --session 2 --lookback-days 5
Start-Process docs/reports/2025-IM2512-spread-range/report.html
```

参数从选定组合与原报告读取合约、执行价、份数、深度及开平门槛。当前分析限定已平仓的卖合成周期、原始未缩量盘口；其他方向需扩展对应历史位置与等待条件，不能静默套用。本轮预期主图中的手数为1:2:2。

```powershell
.\build\chart-venv\Scripts\python.exe tests/test_spread_range.py
.\build\chart-venv\Scripts\python.exe tests/check_spread_range_report.py docs/reports/2025-IM2512-spread-range
```

第二条验收专门针对本次IM2512/K7400真实报告，需要原CSV、本机日明细及Edge。它独立按标量价量复算开平两日408个双向价格值，核对177个来源清单、59日文件哈希、原回测文件和生成源码哈希，并实际操作Edge选线、日详情、缩放、分钟分位带和手机宽度。

主页面自包含Plotly与分钟图，不联网加载；`statistics.json`和`manifest.json`保留统计与来源哈希。约10MB的`_days`逐点数据及分钟CSV只留本机、不入Git；仅复制主HTML仍可查看季度总览，日详情会明确提示缺文件。原始行情和账户配置不发布。
