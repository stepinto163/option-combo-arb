#pragma once

namespace option_arb {

// 离线回测装配入口；负责文件、撮合与报告，不能从实时策略线程调用。
int run_backtest_cli(int argc, char** argv);

}
