#pragma once
#include "option_arb/backtest/capital.hpp"
#include "option_arb/backtest/probability_matcher.hpp"
#include "option_arb/backtest/strategy.hpp"
namespace option_arb {
struct HistoricalRunConfig {
    std::filesystem::path data_root;
    std::filesystem::path output;
    std::filesystem::path entry_filter;
    std::uint32_t from{};
    std::uint32_t through{};
    MonoNs latency_ns{500000};
    std::int64_t future_fee{};
    std::int64_t option_fee{};
    bool probabilistic{true};
    bool scheduled_exit_enabled{};
    unsigned retained_percent{100};
    ProbabilityPolicy probability;
    CapitalPolicy capital;
    StrategyConfig strategy;
    BacktestUniverse universe;
    // 以下仅用于交互式离线市场；不影响撮合虚拟时间或生产行情路径。
    bool terminal_enabled{};
    bool start_paused{};
    bool pause_on_order{};
    double replay_speed{600};
};
// 统一启动器和旧CLI共享这份策略/市场装配，不在策略核心区分SDK或历史文件。
struct HistoricalRunResult {
    std::uint64_t rows{};
    std::uint64_t orders{};
    std::uint64_t fills{};
    std::uint64_t reconciliations{};
    std::size_t active_combos{};
    bool stopped{};
    bool user_stopped{};
};
HistoricalRunResult run_historical_market(const HistoricalRunConfig &config);
int run_backtest_cli(int argc, char **argv);
} // namespace option_arb
