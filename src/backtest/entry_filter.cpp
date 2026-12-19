#include "option_arb/backtest/entry_filter.hpp"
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
    if (input && std::getline(input, line) &&
        line == "day,second,strike,units,direction,history_day,history_second,min_open_points,exit_points,allowed") {
        dynamic_ = true;
        read_dynamic(input);
        return;
    }
    if (!input ||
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
    if (dynamic_) {
        const auto selected = terms(candidate, direction, time);
        return selected && valuation.issue == QuoteIssue::None && valuation.line.at_least(selected->open_threshold);
    }
    const auto code = direction == Direction::SellSynthetic ? 0U : 1U;
    const auto found = rules_.find({time.trading_day, candidate.spec.contracts[1].strike, code});
    if (found == rules_.end() || !found->second.allowed || valuation.issue != QuoteIssue::None) { return false; }
    const double line = valuation.line.numerator / (10.0 * valuation.line.denominator);
    return line + 1e-9 >= found->second.threshold;
}

// 规则只在历史目标变化时写一行；查询采用同日向后查找，绝不跨到未来规则。
void BacktestEntryFilter::read_dynamic(std::istream& input) {
    std::string line;
    while (std::getline(input, line)) {
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream row(line);
        std::uint32_t day, history_day;
        unsigned second, history_second, direction, allowed;
        PriceUnits strike;
        Quantity units;
        double opening, closing;
        std::string extra;
        if (!(row >> day >> second >> strike >> units >> direction >> history_day >> history_second >> opening >> closing >> allowed) || row >> extra ||
            day < 20000101 || second >= 86400 || history_second >= 86400 ||
            std::make_pair(history_day, history_second) >= std::make_pair(day, second) ||
            strike <= 0 || units < 1 || units > 5 || direction > 1 || allowed > 1 ||
            !std::isfinite(opening) || !std::isfinite(closing) || opening < -100000 || opening > 100000 || std::abs(closing) > 100000 ||
            std::abs(opening * 10 - std::round(opening * 10)) > 1e-6 || std::abs(closing * 10 - std::round(closing * 10)) > 1e-6) {
            throw std::runtime_error("动态开平仓表含无效、重复精度或非历史规则");
        }
        auto& rules = timed_rules_[{day, strike * 10, units, direction}];
        if (!rules.empty() && rules.back().second >= second) {
            throw std::runtime_error("动态开平仓表时刻重复或倒序");
        }
        rules.push_back({second, {static_cast<PriceUnits>(std::llround(opening * 10)),
                                 static_cast<PriceUnits>(std::llround(closing * 10))}, allowed == 1});
    }
    if (input.bad() || timed_rules_.empty()) {
        throw std::runtime_error("动态开平仓表为空或读取失败");
    }
}

std::optional<OpeningTerms> BacktestEntryFilter::terms(const CandidateConfig& candidate, Direction direction,
                                                       SessionTime time) const noexcept {
    const auto code = direction == Direction::SellSynthetic ? 0U : 1U;
    const auto found = timed_rules_.find({time.trading_day, candidate.spec.contracts[1].strike, candidate.spec.target[0], code});
    if (found == timed_rules_.end()) {
        return std::nullopt;
    }
    const auto& rules = found->second;
    const auto after = std::upper_bound(rules.begin(), rules.end(), time.second_of_day,
        [](unsigned second, const TimedRule& rule) { return second < rule.second; });
    if (after == rules.begin() || !std::prev(after)->allowed) {
        return std::nullopt;
    }
    return std::prev(after)->terms;
}

}
