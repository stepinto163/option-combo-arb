#include "option_arb/backtest/csv_replay.hpp"
#include "option_arb/backtest/probability_matcher.hpp"
#include "option_arb/simulation/portfolio_simulation.hpp"
#include <iostream>
#include <stdexcept>
#include <cmath>

using namespace option_arb;
#define CHECK(value) do { if (!(value)) { throw std::runtime_error("回放检查失败: " #value); } } while (false)
namespace {
struct Port final : TradingPort {
    std::vector<OutboundOrder> orders;
    SubmitResult submit(const OutboundOrder& order, const ActionContext&) override { orders.push_back(order); return SubmitResult::AcceptedLocally; }
    SubmitResult cancel(OrderKey, const ActionContext&) override { return SubmitResult::AcceptedLocally; }
    void verify(ComboState, const ActionContext&) noexcept override {}
    void transition(ComboState, const ActionContext&) noexcept override {}
    void alert(const char*, const ActionContext&) noexcept override {}
};

Book book(InstrumentId instrument, MonoNs time, PriceUnits bid, PriceUnits ask, Quantity size = 10) {
    Book result;
    result.instrument = instrument;
    result.sequence = 1;
    result.clock_epoch = 1;
    result.received_ns = time;
    result.exchange_ns = static_cast<std::int64_t>(time);
    result.resolution_ns = 1;
    result.trading_day = 20261120;
    result.continuous = true;
    result.bids[0] = {bid, size};
    result.asks[0] = {ask, size};
    result.bid_count = result.ask_count = 1;
    return result;
}

// 缩量后的空洞必须压缩，空侧不得补一手或被撮合；100%必须保持原盘口。
void depth_stress_contract() {
    auto original = book(1, 100, 100, 102, 1);
    original.ask_count = 3;
    original.asks[1] = {104, 2};
    original.asks[2] = {106, 5};
    auto stressed = original;
    scale_replay_depth(stressed, 50);
    CHECK(stressed.bid_count == 0 && stressed.bids[0].quantity == 0 && stressed.bids[0].price == 100);
    CHECK(stressed.ask_count == 2 && stressed.asks[0].price == 104 && stressed.asks[0].quantity == 1);
    CHECK(stressed.asks[1].price == 106 && stressed.asks[1].quantity == 2);
    CHECK(stressed.asks[2].quantity == 0 && stressed.received_ns == original.received_ns);
    auto unchanged = original;
    scale_replay_depth(unchanged, 100);
    CHECK(unchanged.ask_count == 3 && unchanged.asks[0].quantity == 1 && unchanged.asks[2].quantity == 5);
    const OutboundOrder buy{{{1, 1, 1}, 1, 106, 2}, 1, Side::Buy, OpenClose::Open};
    std::vector<RestingReplayOrder> orders{{buy, 100, 0, 0, true}};
    CHECK(match_next_quote(stressed, 100, orders, 5).empty());
    for (const auto invalid : {0U, 101U}) {
        bool rejected = false;
        try { scale_replay_depth(stressed, invalid); }
        catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);
    }
}

void matching() {
    const OutboundOrder buy{{{1, 1, 1}, 1, 102, 2}, 1, Side::Buy, OpenClose::Open};
    auto second_buy = buy;
    second_buy.request.key.reference = 2;
    std::vector<RestingReplayOrder> orders{{buy, 150, 0, 0, true}, {second_buy, 150, 0, 0, true}};
    CHECK(match_next_quote(book(1, 100, 100, 102, 3), 100, orders).empty());
    CHECK(match_next_quote(book(1, 200, 100, 104, 3), 200, orders).empty());
    auto fills = match_next_quote(book(1, 300, 100, 102, 3), 300, orders);
    CHECK(fills.size() == 2 && fills[0].quantity == 2 && fills[1].quantity == 1);
    CHECK(!orders[0].active && orders[1].filled == 1 && orders[1].active);
    orders[1].cancel_at = 450;
    CHECK(match_next_quote(book(1, 450, 100, 102, 3), 450, orders).empty());
    // 撤单生效之前允许成交；不能在请求撤单时立即把剩余数量清零。
    fills = match_next_quote(book(1, 400, 100, 102, 3), 400, orders);
    CHECK(fills.size() == 1 && fills[0].quantity == 1);
    orders = {{buy, 150, 0, 0, true}};
    auto auction = book(1, 500, 100, 102);
    auction.continuous = false;
    CHECK(match_next_quote(auction, 500, orders).empty());
    CHECK(match_next_quote(book(1, 500, 100, 102), 600, orders).empty());
}

// 10→8与5→4留存比例相同，缩量只减少容量，不额外乘一次成交概率。
void depth_stress_probability_separation() {
    constexpr MonoNs start = 34200ULL * 1'000'000'000;
    auto previous = book(1, start, 100, 102, 10);
    auto next = book(1, start + 500'000'000, 100, 102, 8);
    ProbabilityPolicy policy;
    const OutboundOrder buy{{{1, 1, 1}, 1, 102, 1}, 1, Side::Buy, OpenClose::Open};
    RestingReplayOrder original_order{buy, start + 500'000, 0, 0, true};
    ProbabilityMatcher original_matcher(policy);
    const auto original = original_matcher.attempt(previous, &next, original_order, original_order.eligible_at).front();
    scale_replay_depth(previous, 50);
    scale_replay_depth(next, 50);
    RestingReplayOrder stressed_order{buy, start + 500'000, 0, 0, true};
    ProbabilityMatcher stressed_matcher(policy);
    const auto stressed = stressed_matcher.attempt(previous, &next, stressed_order, stressed_order.eligible_at).front();
    CHECK(original.available == 10 && stressed.available == 5);
    CHECK(original.retention == stressed.retention && original.unit_probability == stressed.unit_probability);
}

void batch_selection() {
    auto profile = synthetic_portfolio_v1();
    Port port;
    PortfolioEngine engine(profile.policy, {profile.candidates.data(), 5}, port);
    const SessionTime time{20261120, 34200, 1'000'000};
    engine.on_future_trade(1, 40000, time);
    AccountFunds funds;
    funds.trading_day = time.trading_day;
    funds.sequence = 1;
    funds.received_ns = time.mono_ns;
    funds.equity = 100000;
    funds.complete = true;
    engine.on_funds(funds, time);
    std::vector<Book> batch{book(101, time.mono_ns, 40040, 40050)};
    // 首先给较差候选完整三腿，再给较好候选；批次应选后者。
    for (std::size_t index : {2U, 3U}) {
        const auto& spec = profile.candidates[index].spec;
        const auto call = 43050 + (index == 2 ? 50 : 80) - spec.contracts[1].strike;
        batch.push_back(book(spec.contracts[1].spec.instrument, time.mono_ns, call, call + 10));
        batch.push_back(book(spec.contracts[2].spec.instrument, time.mono_ns, 2990, 3000));
    }
    CHECK(engine.on_books(batch, time) == Result::Applied);
    CHECK(port.orders.size() == 3);
    CHECK(!engine.candidate(2).locked() && engine.candidate(3).locked());
    CHECK(engine.on_books(batch, time) == Result::Stale);
    CHECK(port.orders.size() == 3);
}

void probability_bridge() {
    CHECK(liquidity_survival(0, 0, 10, 1) == 1);
    CHECK(liquidity_survival(1, .3, 10, 1) == .3);
    CHECK(liquidity_survival(.5, 1, 0, 1) == 1);
    CHECK(liquidity_survival(.02, 0, 1, 1) > liquidity_survival(.8, 0, 1, 1));
    CHECK(liquidity_survival(.02, 0, 1, 2) < liquidity_survival(.02, 0, 1, 1));
    constexpr MonoNs start = 34200ULL * 1'000'000'000;
    const auto previous = book(1, start, 100, 102, 2);
    auto following = book(1, start + 500'000'000, 102, 104, 2);
    ProbabilityPolicy policy;
    policy.loss_weight = 0;
    ProbabilityMatcher matcher(policy);
    const OutboundOrder buy{{{1, 1, 1}, 1, 102, 2}, 1, Side::Buy, OpenClose::Open};
    RestingReplayOrder order{buy, start + 10'000'000, 0, 0, true};
    CHECK(matcher.attempt(previous, &following, order, start + 9'000'000).front().filled == 0);
    auto evidence = matcher.attempt(previous, &following, order, start + 250'000'000).front();
    CHECK(evidence.unit_probability == .5 && evidence.full_probability == .25);
    CHECK(evidence.allocated == 2 && evidence.filled == 1 && order.filled == 1 && order.active);
    CHECK(std::abs(evidence.draws[0] - .8679303221849808) < 1e-15);
    CHECK(std::abs(evidence.draws[1] - .3990586683176236) < 1e-15);
    CHECK(std::string(matcher.attempt(previous, &following, order, start + 260'000'000).front().status) == "already_attempted");
    RestingReplayOrder retry{buy, start + 270'000'000, 0, 0, true};
    CHECK(matcher.attempt(previous, &following, retry, start + 270'000'000).front().allocated == 0);
    // 未抽中的手数也已流失；新订单不能刷新同一张盘口预算。
    ProbabilityMatcher fresh(policy);
    RestingReplayOrder fast{buy, start + 10'000'000, 0, 0, true};
    evidence = fresh.attempt(previous, &following, fast, start + 10'000'000).front();
    CHECK(evidence.unit_probability == .98 && evidence.filled == 2);
    RestingReplayOrder no_future{buy, start + 10'000'000, 0, 0, true};
    CHECK(std::string(fresh.attempt(previous, nullptr, no_future, start + 10'000'000).front().status) == "missing_bracket");
    following.received_ns = start + 2'000'000'000;
    RestingReplayOrder gap{buy, start + 10'000'000, 0, 0, true};
    CHECK(std::string(fresh.attempt(previous, &following, gap, start + 10'000'000).front().status) == "gap_too_long");
    following = previous;
    following.received_ns = start + 500'000'000;
    ProbabilityMatcher cancel_matcher(policy);
    RestingReplayOrder canceled{buy, start + 10'000'000, start + 10'000'000, 0, true};
    CHECK(std::string(cancel_matcher.attempt(previous, &following, canceled, start + 10'000'000).front().status) == "inactive");
    RestingReplayOrder late_fill{buy, start + 10'000'000, start + 20'000'000, 0, true};
    CHECK(cancel_matcher.attempt(previous, &following, late_fill, start + 10'000'000).front().filled == 2);
    const OutboundOrder sell{{{1, 1, 2}, 1, 100, 2}, 1, Side::Sell, OpenClose::Open};
    RestingReplayOrder seller{sell, start + 10'000'000, 0, 0, true};
    const auto sell_evidence = cancel_matcher.attempt(previous, &following, seller, start + 10'000'000).front();
    CHECK(sell_evidence.filled == 2 && sell_evidence.price == 100);
    auto before_lunch = previous;
    before_lunch.received_ns = 41399ULL * 1'000'000'000;
    following.received_ns = 46800ULL * 1'000'000'000;
    RestingReplayOrder lunch{buy, before_lunch.received_ns + 10'000'000, 0, 0, true};
    CHECK(std::string(fresh.attempt(before_lunch, &following, lunch, lunch.eligible_at).front().status) == "missing_bracket");
    auto another = previous;
    another.instrument = 99;
    policy.shared_fraction = 1;
    CHECK(liquidity_draw(policy, previous, Side::Buy, 0) == liquidity_draw(policy, another, Side::Sell, 0));
    policy.shared_fraction = 0;
    CHECK(liquidity_draw(policy, previous, Side::Buy, 0) != liquidity_draw(policy, another, Side::Sell, 0));
}

// 不等下一快照的跨档成交，以及不同订单共享各档容量的边界。
void probability_depth_budget() {
    constexpr MonoNs start = 34200ULL * 1'000'000'000;
    auto previous = book(1, start, 100, 102, 1);
    previous.ask_count = 3;
    previous.asks[1] = {104, 2};
    previous.asks[2] = {106, 4};
    auto next = previous;
    next.received_ns += 500'000'000;
    ProbabilityPolicy policy;
    policy.depth_limit = 2;
    ProbabilityMatcher matcher(policy);
    const OutboundOrder buy{{{1, 1, 1}, 1, 106, 2}, 1, Side::Buy, OpenClose::Open};
    RestingReplayOrder first{buy, start + 10'000'000, 0, 0, true};
    const auto fills = matcher.attempt(previous, &next, first, first.eligible_at);
    CHECK(fills.size() == 2 && fills[0].filled == 1 && fills[0].price == 102);
    CHECK(fills[1].filled == 1 && fills[1].price == 104 && !first.active);
    RestingReplayOrder second_order{buy, start + 20'000'000, 0, 0, true};
    const auto remaining = matcher.attempt(previous, &next, second_order, second_order.eligible_at);
    CHECK(remaining.size() == 2 && remaining[0].allocated == 0 && remaining[1].filled == 1);
    CHECK(second_order.active && second_order.filled == 1); // 第三档虽有量，也不可越过深度2。
    ProbabilityMatcher limited(policy);
    auto top_limit = buy;
    top_limit.request.limit_price = 102;
    RestingReplayOrder one_level{top_limit, start + 10'000'000, 0, 0, true};
    const auto bounded = limited.attempt(previous, &next, one_level, one_level.eligible_at);
    CHECK(bounded.size() == 1 && one_level.filled == 1 && one_level.active);
}
}

int main() {
    try {
        matching();
        depth_stress_contract();
        depth_stress_probability_separation();
        batch_selection();
        probability_bridge();
        probability_depth_budget();
        std::cout << "PASS next_quote_latency_limit_depth_cancel_and_auction\nPASS atomic_batch_best_candidate\nPASS probability_bridge_boundaries_capacity_partial_cancel_and_shared_draws\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
