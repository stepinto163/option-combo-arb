# IM2512 入场筛选对照实验

## 目的与固定口径

检验“先观察一周，再按过去的价差区间、等待时间及资金成本决定是否新开仓”。仅使用 IM2512/MO2512 的2025-09-16—12-15原始五档数据；本轮已经知道该季度结果，属于回顾性假设检验，不宣称样本外预测成功。

三组串行比较：原开7/补3/平−4；前5交易日只观察、以后恢复原规则；前5交易日观察、以后每日按历史筛选。150万元全部借入、年息3%、延迟0.5ms、种子20261201和未校准概率撮合保持一致。全部回放59日，观察和空仓期间仍计整笔贷款利息；未平仓、浮动损益、风险退出均保留。默认生产/回测配置没有打开本研究过滤器。

[对照报告及开平仓事件](../reports/2025-IM2512-entry-filter-study/report.html)。三份子报告保留原交易、费用、资金及逐笔证据。

## 规则与可配置参数

配置为`configs/entry-filter-study.json`。修改后必须生成新的规则目录再运行，不能复用旧结果。不改C++核心逻辑时无需重新编译。

| 参数 | 本轮值 | 含义 |
| --- | ---: | --- |
| warmup_days | 5 | 最少观察的完整交易日数 |
| window_days | 5 | 每日盘前使用最近几个已结束交易日 |
| minimum_valid_minutes_per_day | 30 | 同一行权价每个方向每天至少有多少有效分钟 |
| entry_quantile / exit_quantile | 0.8 / 0.9 | 分钟中位价差的开仓/反向分位数 |
| wait_natural_days | 3 | 历史首个开仓信号的退出观察期限，包含周末和假期 |
| minimum_matured_origins | 3 | 完整观察满期限的日首信号数量下限 |
| minimum_hit_fraction | 0.5 | 成熟观察起点中按时达到原平仓阈值的比例下限 |
| recent_days | 2 | 判断价差中心变化时的最近段，其余3日为较早段 |
| minimum_center_band_points | 1 | 中心变化容忍带的最低点数 |
| safety_yuan | 100 | 一份组合的费用及融资预算之外的额外缓冲 |
| open_points / exit_points | 7 / −4 | 研究观察信号及退出目标，须与本次策略配置一致 |

逐日处理顺序是：先用历史生成当天规则，随后才读取当天行情用于下一日统计。各行存储`history_through`；C++拒绝历史截止日期等于或晚于规则交易日。缺少规则或样本不足时不新开。

每个行权价、每个方向单独估计。有效盘口沿用100ms三腿配对、1秒新鲜度、前5档足够1:2:2数量及连续交易约束；分钟统计不是把无效行情填成零。分析同一毫秒取各合约末张，实际交易仍走原CSV逐批事件引擎，因此统计观察不等于实际报单。

价格门槛=max(7，历史开仓P80，(估计往返手续费+整笔借款3日利息+100元)/200−参考退出价差)。参考退出=min(−4，历史反向P90)。手续费使用历史窗口期货最高有效卖价、配置的较高平仓费率和8手次期权费用；只是同价费用估计，不保证未来实际成交价格、手续费或等待成本。实际下单批量仍由原资金/深度规则计算，并按实际数量重新检查价差。

中心=(Line1−Line2)/2。最近2日中位中心相对较早3日的移动，不得超过较早中心P90−P10与1点中的较大值；两条线之间的距离不是往返盘口成本。

等待统计每天09:35后取首个开7信号，逐tick检查同一行权价反方向能否达到−4。整个3自然日窗口未走完的起点，即使已经成功，也暂不纳入成熟样本；已走完但没达到目标的必须保留为失败。日首起点可相互重叠，只是诊断代理，不能解释成独立样本概率，也不是针对每个新门槛重新拟合的精确成交概率。

`opening-budgets.csv`中的allowed只代表资金预算检查，不代表通过全部入场条件；新的历史筛选结果另见entry-filter.csv及filter-diagnostics.json。

入场筛选不修改已持有组合的退出阈值，不拦截补齐、撤单、资金风险退出或归零核对。`OpeningFilter`接口只做内存读取，默认空指针保留原行为；离线表在启动时读取，过滤器的生命周期覆盖PortfolioEngine。

## 运行

首次编译和既有回归，在Ubuntu项目目录执行：

```bash
cmake -S . -B build/linux-release -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux-release -j2
ctest --test-dir build/linux-release --output-on-failure
```

本机已有`build/chart-venv`及价差分析依赖。在Windows项目目录生成盘前表（输出目录必须不存在）：

```powershell
.\build\chart-venv\Scripts\python.exe tools/prepare_entry_filter.py --baseline docs/reports/2025-full-calendar-1.5m-open7-exit4/IM2512 --config configs/entry-filter-study.json --output build/backtests/my-entry-filter
```

然后在Ubuntu同一项目目录运行：

```bash
python3 tools/run_entry_filter_study.py --baseline docs/reports/2025-full-calendar-1.5m-open7-exit4/IM2512 --output build/backtests/my-entry-filter
```

每组独立进程组看门狗，串行回放；引擎7200秒、含核验7500秒超时。不自动提高负载，不覆盖旧目录。三组都会回放完整区间，原规则组还与已有报告的14份交易/资金文件逐字节比较。所有实际模拟成交继续回查源CSV并独立复算订单、费用、持仓、融资和保证金。

在Windows核验最终报告（替换输出目录）：

```powershell
.\build\chart-venv\Scripts\python.exe tests/test_entry_filter_statistics.py
.\build\chart-venv\Scripts\python.exe tests/check_entry_filter_report.py build/backtests/my-entry-filter
```

HTML和Markdown由运行入口在三组核验完成后生成。只重新渲染现有结果时，在Ubuntu项目目录执行：

```bash
python3 -c "import sys; from pathlib import Path; sys.path.insert(0,'tools'); from run_entry_filter_study import render, read_json; p=Path('build/backtests/my-entry-filter'); render(p,read_json(p/'comparison.json'))"
```

规则源哈希、完整理由、按日历史统计压缩件、运行计划和状态分别保存在报告目录。大体积资金CSV无损gzip入库，本机原CSV保留；验证前如原CSV不在需解压。原始行情、环境和编译产物不上传。最终实测数字与未完成项见当日工作记录及报告，不把本测试当作真实CTP或生产低延迟验收。

## 本轮结果

| 规则 | 完整开平 | 扣费扣息净损益（元） | 最长持仓（自然日） | 期末持仓 |
| --- | ---: | ---: | ---: | ---: |
| 原规则 | 19 | −791.77 | 33.04 | 0 |
| 仅5日观察 | 18 | −1,323.59 | 28.07 | 0 |
| 观察加历史筛选 | 5 | −245.97 | 8.01 | 0 |

筛选另有1次未成交超时撤回，不计作完整开平。三组无资金风险退出，最长持仓为自然时间。历史筛选的5笔交易扣手续费后10,878.17元，小于全期借款利息11,124.14元，仍净亏245.97元。较原规则改善545.80元，但不能据此宣称稳定盈利或替换默认策略。单笔3日等待目标仍有8日超期实例。

本次执行版本留在`execution-source-snapshot.json.gz`，最后展示版本来源见`report-render-provenance.json`，运行后空白清理的AST一致性见`postrun-formatting.json`。后续运行入口自动归档执行版本并校验研究/执行阈值一致；不能在回测过程中修改源文件。机会审计可用：

```powershell
.\build\chart-venv\Scripts\python.exe tools/audit_entry_opportunities.py --baseline docs/reports/2025-full-calendar-1.5m-open7-exit4/IM2512 --output build/backtests/my-entry-filter
```

本次得到43条ATM窗口内允许规则、12,542个满足门槛的合并毫秒观察；其中包括已有持仓期间，不能当作独立成交数量。
