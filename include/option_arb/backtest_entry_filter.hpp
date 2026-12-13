#pragma once
#include "option_arb/portfolio.hpp"
#include <filesystem>
#include <map>
#include <tuple>

namespace option_arb {
// 离线研究专用：盘前表一次载入内存，筛选回调不读文件、不改订单状态。
class BacktestEntryFilter final : public OpeningFilter {
public:
    explicit BacktestEntryFilter(const std::filesystem::path& path);
    bool allow(const CandidateConfig& candidate, Direction direction,
               const Valuation& valuation, SessionTime time) const noexcept override;
private:
    struct Rule { double threshold{}; bool allowed{}; };
    std::map<std::tuple<std::uint32_t, PriceUnits, unsigned>, Rule> rules_;
};
}
