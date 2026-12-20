#pragma once
#include "option_arb/application/portfolio.hpp"
#include <filesystem>
#include <map>
#include <tuple>
#include <vector>
#include <istream>

namespace option_arb {
// 离线研究专用：盘前表一次载入内存，筛选回调不读文件、不改订单状态。
class BacktestEntryFilter final : public OpeningFilter {
public:
    explicit BacktestEntryFilter(const std::filesystem::path& path);
    bool allow(const CandidateConfig& candidate, Direction direction,
               const Valuation& valuation, SessionTime time) const noexcept override;
    bool dynamic_terms_enabled() const noexcept override { return dynamic_; }
    std::optional<OpeningTerms> terms(const CandidateConfig&, Direction, SessionTime) const noexcept override;
private:
    void read_dynamic(std::istream& input);
    struct TimedRule {
        unsigned second{};
        OpeningTerms terms;
        bool allowed{};
    };
    bool dynamic_{};
    std::map<std::tuple<std::uint32_t, PriceUnits, Quantity, unsigned>, std::vector<TimedRule>> timed_rules_;
    struct Rule { double threshold{}; bool allowed{}; };
    std::map<std::tuple<std::uint32_t, PriceUnits, unsigned>, Rule> rules_;
};
}
