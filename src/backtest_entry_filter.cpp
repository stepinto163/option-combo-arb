#include "option_arb/backtest_entry_filter.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace option_arb {
// 表必须明确每条规则的历史截止日期；拒绝当前日/未来数据及重复键。
BacktestEntryFilter::BacktestEntryFilter(const std::filesystem::path& path) {
    std::ifstream input(path);
    std::string line;
    if (!input || !std::getline(input, line) ||
        line != "day,strike,direction,history_through,min_open_points,allowed") {
        throw std::runtime_error("入场筛选表无法读取或列头不符");
    }
    while (std::getline(input, line)) {
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream row(line);
        std::uint32_t day, through;
        PriceUnits strike;
        unsigned direction, allowed;
        double threshold;
        std::string extra;
        if (!(row >> day >> strike >> direction >> through >> threshold >> allowed) || row >> extra ||
            day < 20000101 || through >= day || strike <= 0 || direction > 1 || allowed > 1 ||
            !std::isfinite(threshold) || threshold < 0 || threshold > 100000) {
            throw std::runtime_error("入场筛选表包含无效或非历史规则");
        }
        if (!rules_.emplace(std::make_tuple(day, strike * 10, direction), Rule{threshold, allowed == 1}).second) {
            throw std::runtime_error("入场筛选规则重复");
        }
    }
    if (input.bad() || rules_.empty()) { throw std::runtime_error("入场筛选表为空或读取失败"); }
}

// 缺行保持观察；只筛选新开仓，补腿、撤单、平仓及资金风险处理不经过这里。
bool BacktestEntryFilter::allow(const CandidateConfig& candidate, Direction direction,
                               const Valuation& valuation, SessionTime time) const noexcept {
    const auto code = direction == Direction::SellSynthetic ? 0U : 1U;
    const auto found = rules_.find({time.trading_day, candidate.spec.contracts[1].strike, code});
    if (found == rules_.end() || !found->second.allowed || valuation.issue != QuoteIssue::None) { return false; }
    const double line = valuation.line.numerator / (10.0 * valuation.line.denominator);
    return line + 1e-9 >= found->second.threshold;
}
}
