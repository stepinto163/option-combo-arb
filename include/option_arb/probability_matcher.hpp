#pragma once
#include "option_arb/csv_replay.hpp"
#include <map>

namespace option_arb {
struct ProbabilityPolicy {
    double loss_weight{1.0};
    double shared_fraction{0.5};
    std::uint64_t seed{20261201};
    MonoNs max_gap_ns{1'000'000'000};
};

struct ProbabilityEvidence {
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
};

// 显式假设的两端盘口条件模型，不宣称还原实际队列或真实成交率。
double liquidity_survival(double elapsed, double retention, double adverse, double weight);
double liquidity_draw(const ProbabilityPolicy& policy, const Book& previous, Side side, Quantity slot);

class ProbabilityMatcher final {
public:
    explicit ProbabilityMatcher(ProbabilityPolicy policy);
    ProbabilityEvidence attempt(const Book& previous, const Book* next, RestingReplayOrder& order, MonoNs now);
    const ProbabilityPolicy& policy() const { return policy_; }
private:
    struct Budget { MonoNs snapshot{}; Quantity claimed{}; };
    ProbabilityPolicy policy_;
    std::map<std::pair<InstrumentId, Side>, Budget> budgets_;
};
}
