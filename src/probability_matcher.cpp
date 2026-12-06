#include "option_arb/probability_matcher.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace option_arb {
namespace {
std::uint64_t mix(std::uint64_t value) {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}
// 保留固定散列与53位映射，保证相同数据、参数和种子的历史结果可复现。
double uniform(std::uint64_t value) {
    return static_cast<double>(mix(value) >> 11) / 9007199254740992.0;
}

bool same_session(MonoNs left, MonoNs right) {
    constexpr MonoNs second = 1'000'000'000;
    const auto previous_second = left / second % 86400;
    const auto next_second = right / second % 86400;
    return (previous_second >= 34200 && next_second < 41400) ||
           (previous_second >= 46800 && next_second < 53820);
}

// 前后盘口必须包围本次尝试时间；跨日、午休或非连续竞价不能插值。
bool brackets_arrival(const Book& previous, const Book* next, MonoNs now) {
    return next && next->instrument == previous.instrument && next->trading_day == previous.trading_day &&
           next->continuous && next->bid_count != 0 && next->ask_count != 0 &&
           next->received_ns > previous.received_ns && now < next->received_ns &&
           same_session(previous.received_ns, next->received_ns);
}

// 后盘口只用于估算旧价位流动性的留存；它不是策略可见行情，也不是成交价来源。
void calculate_survival(const Book& previous, const Book& next, Side side, MonoNs now,
                        const ProbabilityPolicy& policy, ProbabilityEvidence& evidence) {
    const bool buy = side == Side::Buy;
    const auto& top = buy ? previous.asks[0] : previous.bids[0];
    const auto& levels = buy ? next.asks : next.bids;
    const auto count = buy ? next.ask_count : next.bid_count;
    Quantity retained = 0;
    for (std::size_t index = 0; index < count; ++index) {
        if (buy ? levels[index].price <= top.price : levels[index].price >= top.price) {
            retained += levels[index].quantity;
        }
    }
    const auto gap = next.received_ns - previous.received_ns;
    evidence.elapsed_fraction = static_cast<double>(now - previous.received_ns) / gap;
    evidence.retention = std::min(1.0, static_cast<double>(retained) / top.quantity);
    const auto adverse_move = buy ? levels[0].price - top.price : top.price - levels[0].price;
    const auto spread = std::max<PriceUnits>(2, previous.asks[0].price - previous.bids[0].price);
    evidence.adverse = static_cast<double>(std::max<PriceUnits>(0, adverse_move)) / spread;
    evidence.unit_probability = liquidity_survival(evidence.elapsed_fraction, evidence.retention,
                                                   evidence.adverse, policy.loss_weight);
}
}

double liquidity_survival(double elapsed, double retention, double adverse, double weight) {
    if (!std::isfinite(elapsed) || !std::isfinite(retention) || !std::isfinite(adverse) || !std::isfinite(weight) ||
        elapsed < 0 || elapsed > 1 || retention < 0 || retention > 1 || adverse < 0 || weight < 0) {
        throw std::invalid_argument("概率模型参数越界");
    }
    return retention + (1 - retention) * (1 - elapsed) * std::exp(-weight * elapsed * (adverse + 1 - retention));
}

double liquidity_draw(const ProbabilityPolicy& policy, const Book& previous, Side side, Quantity slot) {
    const auto base = policy.seed ^ previous.received_ns ^ mix(static_cast<std::uint64_t>(slot));
    const auto local = base ^ mix(static_cast<std::uint64_t>(previous.instrument) * 2 + (side == Side::Buy ? 0 : 1));
    // 相同时间标签/手数序号共享部分随机因素；该比例不是三腿成交相关系数。
    return uniform(local ^ 0xa0761d6478bd642fULL) < policy.shared_fraction ? uniform(base) : uniform(local ^ 0xe7037ed1a0b428dbULL);
}

ProbabilityMatcher::ProbabilityMatcher(ProbabilityPolicy policy) : policy_(policy) {
    if (!std::isfinite(policy.loss_weight) || policy.loss_weight < 0 || policy.loss_weight > 100 ||
        !std::isfinite(policy.shared_fraction) || policy.shared_fraction < 0 || policy.shared_fraction > 1 ||
        policy.max_gap_ns == 0 || policy.max_gap_ns > 5'000'000'000ULL) {
        throw std::invalid_argument("概率撮合权重、共同因素或跨度参数无效");
    }
}

ProbabilityEvidence ProbabilityMatcher::attempt(const Book& previous, const Book* next, RestingReplayOrder& resting, MonoNs now) {
    ProbabilityEvidence evidence;
    const auto& order = resting.order;
    // 先确认订单到达且撤单尚未生效；此次重构保留同刻撤单优先的约定。
    if (!resting.active || previous.instrument != order.instrument || now < resting.eligible_at ||
        (resting.cancel_at && resting.cancel_at <= now)) {
        evidence.status = "inactive";
        return evidence;
    }
    resting.arrival_processed = true;
    // 失败也算一次尝试，不能在同一盘口反复抽样直到成交。
    if (resting.last_attempt_book_ns == previous.received_ns) {
        evidence.status = "already_attempted";
        return evidence;
    }
    resting.last_attempt_book_ns = previous.received_ns;
    if (!previous.continuous || previous.bid_count == 0 || previous.ask_count == 0 || previous.received_ns > now) {
        evidence.status = "invalid_previous";
        return evidence;
    }
    const bool buy = order.side == Side::Buy;
    const auto& top = buy ? previous.asks[0] : previous.bids[0];
    evidence.price = top.price;
    if (buy ? top.price > order.request.limit_price : top.price < order.request.limit_price) {
        evidence.status = "limit_not_marketable";
        return evidence;
    }
    if (!brackets_arrival(previous, next, now)) {
        evidence.status = "missing_bracket";
        return evidence;
    }
    const auto gap = next->received_ns - previous.received_ns;
    if (gap > policy_.max_gap_ns) {
        evidence.status = "gap_too_long";
        return evidence;
    }
    calculate_survival(previous, *next, order.side, now, policy_, evidence);
    sample_available_quantity(previous, resting, evidence);
    return evidence;
}

// 已知限制：这里只消耗前盘口一档预算；多档信号对应的逐档撮合尚待独立修复。
void ProbabilityMatcher::sample_available_quantity(const Book& previous, RestingReplayOrder& resting,
                                                   ProbabilityEvidence& evidence) {
    const auto& order = resting.order;
    const auto& top = order.side == Side::Buy ? previous.asks[0] : previous.bids[0];
    auto& budget = budgets_[{previous.instrument, order.side}];
    if (budget.snapshot != previous.received_ns) {
        budget = {previous.received_ns, 0};
    }
    evidence.slot_start = budget.claimed;
    evidence.available = std::max<Quantity>(0, top.quantity - budget.claimed);
    const auto remaining = order.request.quantity - resting.filled;
    evidence.allocated = std::min(remaining, evidence.available);
    evidence.full_probability = evidence.allocated == remaining ? std::pow(evidence.unit_probability, remaining) : 0;
    // 成交或推定流失均占用此批可见数量；重报/归档不得重新使用同一份数量。
    for (Quantity index = 0; index < evidence.allocated; ++index) {
        const auto draw = liquidity_draw(policy_, previous, order.side, budget.claimed++);
        evidence.draws.push_back(draw);
        evidence.filled += draw < evidence.unit_probability;
    }
    resting.filled += evidence.filled;
    resting.active = resting.filled != order.request.quantity;
    evidence.status = "sampled";
}
}
