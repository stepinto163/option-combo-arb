#pragma once
#include "option_arb/backtest/csv_replay.hpp"
#include <map>

namespace option_arb {
struct ProbabilityPolicy {
    double loss_weight{1.0};
    double shared_fraction{0.5};
    std::uint64_t seed{20261201};
    MonoNs max_gap_ns{1'000'000'000};
    std::size_t depth_limit{1};
};

struct ProbabilityEvidence {
    // 所有数量均为手数；price为内部价格单位，不是浮点指数点。
    const char* status{"unavailable"};
    double elapsed_fraction{};
    double retention{};
    double adverse{};
    double unit_probability{};
    double full_probability{};
    Quantity available{};
    Quantity slot_start{};
    Quantity allocated{};
    Quantity filled{};
    PriceUnits price{};
    std::vector<double> draws;
    std::size_t level{1};
};

// 显式假设的两端盘口条件模型，不宣称还原实际队列或真实成交率。
double liquidity_survival(double elapsed, double retention, double adverse, double weight);
double liquidity_draw(const ProbabilityPolicy& policy, const Book& previous, Side side, Quantity slot);

class ProbabilityMatcher final {
public:
    explicit ProbabilityMatcher(ProbabilityPolicy policy);
    std::vector<ProbabilityEvidence> attempt(const Book& previous, const Book* next, RestingReplayOrder& order, MonoNs now);
    const ProbabilityPolicy& policy() const { return policy_; }
private:
    // 同合约、同方向、同快照共用预算，防止拆单或重报重复吃同一份流动性。
    struct Budget {
        MonoNs snapshot{};
        std::array<Quantity, book_depth> claimed{};
    };
    void sample_available_quantity(const Book& previous, RestingReplayOrder& order, ProbabilityEvidence& evidence,
                                   std::size_t level, Quantity slot_offset);
    std::vector<ProbabilityEvidence> sweep_visible_levels(const Book& previous, const Book& next,
                                                         RestingReplayOrder& order, MonoNs now);
    ProbabilityPolicy policy_;
    std::map<std::pair<InstrumentId, Side>, Budget> budgets_;
};
}
