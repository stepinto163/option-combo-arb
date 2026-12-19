#include "option_arb/application/combo_engine.hpp"
#include <deque>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace option_arb;
#define CHECK(expression) do { if (!(expression)) { throw std::runtime_error( \
    std::string("检查失败: ") + #expression + " 行=" + std::to_string(__LINE__)); } } while (false)

namespace {

ComboSpec specification() {
    ComboSpec spec;
    spec.trading_day = 20261123;
    spec.clock_epoch = 1;
    spec.target = {1, 3, 3};
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        spec.contracts[leg] = {{static_cast<InstrumentId>(101 + leg), 10, 1, leg == 0 ? 300U : 100U, 1},
                              static_cast<ContractKind>(leg), 1, 20261218, leg == 0 ? 0 : 40000, 1, 100000};
    }
    return spec;
}

QuotePolicy quote_policy() { return {1000, 100, 1, 1000, MarketDataMode::OfflineSimulation, 0}; }

ExecutionPolicy execution_policy() {
    ExecutionPolicy policy;
    policy.acknowledgement = SimulationChoice::ExplicitSimulationOnly;
    policy.limit_policy = LimitPolicy::TopOfBookOnly;
    policy.version = 1;
    policy.open_threshold = 50;
    policy.repair_threshold = 30;
    policy.exit_threshold = -5;
    policy.opening_timeout = 100;
    policy.observation_timeout = 50;
    policy.cancel_timeout = 20;
    policy.exit_timeout = 200;
    policy.verification_timeout = 30;
    policy.max_repairs = 2;
    policy.max_close_rounds = 3;
    policy.submit_budget = 30;
    policy.cancel_budget = 30;
    policy.reprice_zero_fill = true;
    policy.open_fee_per_lot = {1, 2, 3};
    policy.close_fee_per_lot = {4, 5, 6};
    return policy;
}

Book book(std::size_t leg, PriceUnits bid, PriceUnits ask, MonoNs time = 1, std::uint64_t sequence = 1) {
    Book result;
    result.instrument = static_cast<InstrumentId>(101 + leg);
    result.sequence = sequence;
    result.clock_epoch = 1;
    result.received_ns = time;
    result.exchange_ns = static_cast<std::int64_t>(time);
    result.resolution_ns = 1;
    result.trading_day = 20261123;
    result.continuous = true;
    result.bid_count = 1;
    result.ask_count = 1;
    result.bids[0] = {bid, 10};
    result.asks[0] = {ask, 10};
    return result;
}

struct TestPort final : TradingPort {
    std::vector<OutboundOrder> orders;
    std::vector<ActionContext> contexts;
    std::vector<OrderKey> cancels;
    std::vector<ComboState> states;
    std::vector<ActionContext> verifications;
    std::vector<std::string> alerts;
    std::deque<SubmitResult> results;
    std::deque<SubmitResult> cancel_results;
    std::function<void()> during_submit;
    bool throw_submit{};
    static SubmitResult next(std::deque<SubmitResult>& queue) {
        if (queue.empty()) { return SubmitResult::AcceptedLocally; }
        const auto result = queue.front();
        queue.pop_front();
        return result;
    }
    SubmitResult submit(const OutboundOrder& order, const ActionContext& context) override {
        orders.push_back(order);
        contexts.push_back(context);
        if (during_submit) { during_submit(); }
        if (throw_submit) { throw std::runtime_error("仿真提交异常"); }
        return next(results);
    }
    SubmitResult cancel(OrderKey order, const ActionContext&) override {
        cancels.push_back(order);
        return next(cancel_results);
    }
    void verify(ComboState, const ActionContext& context) noexcept override { verifications.push_back(context); }
    void transition(ComboState state, const ActionContext&) noexcept override { states.push_back(state); }
    void alert(const char* message, const ActionContext&) noexcept override { alerts.emplace_back(message); }
};

struct Harness {
    TestPort port;
    ComboEngine engine;
    std::uint64_t next_trade{1};
    explicit Harness(ExecutionPolicy policy = execution_policy()) : engine(specification(), quote_policy(), policy, 1, 10, port) {}
    void open(bool reverse = false) {
        engine.on_risk(true, 0);
        CHECK(engine.on_book(book(0, reverse ? 40050 : 40040, reverse ? 40060 : 40050), 1) == Result::Applied);
        CHECK(engine.on_book(book(1, reverse ? 990 : 1100, reverse ? 1000 : 1110), 1) == Result::Applied);
        CHECK(engine.on_book(book(2, reverse ? 1000 : 990, reverse ? 1010 : 1000), 1) == Result::Applied);
    }
    Result fill(std::uint64_t reference, Quantity quantity, MonoNs time, std::uint64_t trade_id = 0) {
        const auto* order = engine.ledger().order({1, 10, reference});
        CHECK(order != nullptr);
        const auto* intent = engine.ledger().intent(order->request.intent);
        return engine.on_fill({{1, 1, 20261123, 1, trade_id == 0 ? next_trade++ : trade_id}, order->request.key,
                               intent->instrument, intent->side, intent->open_close, quantity, order->request.limit_price}, time);
    }
    Result update(std::uint64_t reference, OrderState state, Quantity cumulative, MonoNs time) {
        const auto* order = engine.ledger().order({1, 10, reference});
        CHECK(order != nullptr);
        return engine.on_update({order->request.key, state, order->request.quantity, cumulative,
                                 terminal(state) ? std::optional<Quantity>(order->request.quantity - cumulative) : std::nullopt}, time);
    }
    SimulatedVerification proof(Quantities positions) const {
        return {engine.cycle(), engine.revision(), 20261123, true, true, true, true, positions, 0, false};
    }
    void holding(bool reverse = false) {
        open(reverse);
        CHECK(fill(1, 1, 2) == Result::Applied);
        CHECK(fill(2, 3, 2) == Result::Applied);
        CHECK(fill(3, 3, 2) == Result::Applied);
        CHECK(engine.state() == ComboState::VerifyingOpen);
        CHECK(engine.on_verification(proof(reverse ? Quantities{-1, 3, -3} : Quantities{1, -3, 3}), 3) == Result::Applied);
        CHECK(engine.state() == ComboState::Holding);
    }
};

// 暂停不能冻结市场或丢弃迟到成交，也不能暗中补腿、平仓或超时撤单。
void observation_accepts_fills_without_automatic_trading() {
    Harness test;
    test.open();
    test.engine.set_observing(true);
    CHECK(test.fill(1, 1, 2) == Result::Applied);
    test.engine.advance(200);
    test.engine.on_risk(false, 201);
    CHECK(test.port.orders.size() == 3 && test.port.cancels.empty());
    CHECK(test.engine.positions() == Quantities({1, 0, 0}));
    CHECK(test.fill(2, 3, 202) == Result::Applied);
    CHECK(test.fill(3, 3, 203) == Result::Applied);
    CHECK(test.engine.state() == ComboState::VerifyingOpen);
    CHECK(test.engine.on_verification(test.proof({1, -3, 3}), 204) == Result::Applied);
    CHECK(test.engine.state() == ComboState::Holding);
    test.engine.on_book(book(0, 40100, 40110, 205, 2), 205);
    test.engine.on_book(book(1, 990, 1000, 205, 2), 205);
    test.engine.on_book(book(2, 1000, 1010, 205, 2), 205);
    CHECK(test.port.orders.size() == 3 && test.port.cancels.empty());
    test.engine.set_observing(false);
    test.engine.on_book(book(0, 40100, 40110, 206, 3), 206);
    CHECK(test.port.orders.size() == 6);
}

void observation_allows_explicit_cancel_and_exit() {
    Harness opening;
    opening.open();
    opening.engine.set_observing(true);
    opening.engine.cancel_active_orders(2);
    CHECK(opening.port.cancels.size() == 3);
    for (unsigned reference = 1; reference <= 3; ++reference) {
        CHECK(opening.update(reference, OrderState::Canceled, 0, 3) == Result::Applied);
    }
    CHECK(opening.engine.state() == ComboState::VerifyingFlat);
    CHECK(opening.engine.on_verification(opening.proof({}), 4) == Result::Applied);
    CHECK(!opening.engine.locked());
    opening.engine.on_book(book(0, 40040, 40050, 5, 2), 5);
    CHECK(opening.port.orders.size() == 3);

    Harness held;
    held.holding();
    held.engine.set_observing(true);
    held.engine.request_exit(4);
    CHECK(held.port.orders.size() == 6);
    CHECK(held.fill(4, 1, 5) == Result::Applied);
    CHECK(held.fill(5, 3, 5) == Result::Applied);
    CHECK(held.fill(6, 3, 5) == Result::Applied);
    CHECK(held.engine.on_verification(held.proof({}), 6) == Result::Applied);
    CHECK(held.engine.observing() && !held.engine.locked());
    held.engine.on_book(book(0, 40040, 40050, 7, 2), 7);
    CHECK(held.port.orders.size() == 6);
}

void directions_and_complete_cycle() {
    for (const bool reverse : {false, true}) {
        Harness test;
        test.holding(reverse);
        CHECK(test.port.orders.size() == 3);
        CHECK(test.port.contexts[0].event_sequence == test.port.contexts[2].event_sequence);
        CHECK(test.port.contexts[0].time == test.port.contexts[2].time);
        CHECK(test.port.orders[0].side == (reverse ? Side::Sell : Side::Buy));
        CHECK(test.port.orders[1].side == (reverse ? Side::Buy : Side::Sell));
        CHECK(test.engine.fees() == 16);
        test.engine.request_exit(4);
        CHECK(test.engine.state() == ComboState::Closing);
        CHECK(test.port.orders.size() == 6);
        CHECK(test.port.orders[3].open_close == OpenClose::CloseToday);
        CHECK(test.port.orders[3].side != test.port.orders[0].side);
        CHECK(test.fill(4, 1, 5) == Result::Applied);
        CHECK(test.fill(5, 3, 5) == Result::Applied);
        CHECK(test.fill(6, 3, 5) == Result::Applied);
        CHECK(test.engine.state() == ComboState::VerifyingFlat);
        CHECK(test.engine.locked());
        CHECK(test.engine.fees() == 53);
        CHECK(test.engine.on_verification(test.proof({0, 0, 0}), 6) == Result::Applied);
        CHECK(test.engine.state() == ComboState::Idle);
        CHECK(!test.engine.locked());
        CHECK(test.port.orders.size() == 6);
        test.engine.on_book(book(0, reverse ? 40050 : 40040, reverse ? 40060 : 40050, 7, 2), 7);
        CHECK(test.engine.cycle() == 2);
        CHECK(test.port.orders.size() == 9);
    }
}

void signal_boundaries_and_weighting() {
    QuoteCalculator quotes(specification(), quote_policy());
    quotes.accept(book(0, 40040, 40050), 1);
    quotes.accept(book(1, 1100, 1110), 1);
    quotes.accept(book(2, 990, 1000), 1);
    CHECK(quotes.value(Direction::SellSynthetic, 1).line.at_least(50));
    quotes.accept(book(0, 40040, 40052, 2, 2), 2);
    const auto below = quotes.value(Direction::SellSynthetic, 2);
    CHECK(below.line.numerator == 144 && below.line.denominator == 3);
    CHECK(!below.line.at_least(50));
    quotes.accept(book(0, 40050, 40060, 3, 3), 3);
    auto call = book(1, 990, 1000, 3, 2);
    call.asks[0].quantity = 1;
    call.ask_count = 2;
    call.asks[1] = {1010, 2};
    quotes.accept(call, 3);
    quotes.accept(book(2, 1000, 1010, 3, 2), 3);
    const auto weighted = quotes.value(Direction::BuySynthetic, 3);
    CHECK(weighted.issue == QuoteIssue::None);
    CHECK(weighted.line.numerator == 130 && weighted.line.denominator == 3);
    CHECK(!weighted.top_sufficient && !weighted.line.at_least(50));
    call.sequence = 3;
    call.ask_count = 1;
    call.asks[0].quantity = 2;
    quotes.accept(call, 3);
    CHECK(quotes.value(Direction::BuySynthetic, 3).issue == QuoteIssue::Insufficient);
}

void quote_health_and_timestamp_boundaries() {
    QuoteCalculator quotes(specification(), quote_policy());
    quotes.accept(book(0, 40040, 40050), 1);
    quotes.accept(book(1, 1100, 1110), 1);
    quotes.accept(book(2, 990, 1000, 101), 101);
    CHECK(quotes.value(Direction::SellSynthetic, 101).issue == QuoteIssue::None);
    quotes.accept(book(2, 990, 1000, 102, 2), 102);
    CHECK(quotes.value(Direction::SellSynthetic, 102).issue == QuoteIssue::Timestamp);
    CHECK(quotes.accept(book(2, 990, 1000, 101, 1), 102) == Result::Stale);
    CHECK(quotes.value(Direction::SellSynthetic, 2000).issue == QuoteIssue::Stale);
    quotes.accept(book(0, 40040, 40050, 2000, 2), 2000);
    quotes.accept(book(1, 1100, 1110, 2000, 2), 2000);
    auto put = book(2, 990, 1000, 2000, 3);
    put.resolution_ns = 2;
    quotes.accept(put, 2000);
    CHECK(quotes.value(Direction::SellSynthetic, 2000).issue == QuoteIssue::Timestamp);
    put.resolution_ns = 1;
    put.sequence = 4;
    put.bids[0].price = 1001;
    quotes.accept(put, 2000);
    CHECK(quotes.value(Direction::SellSynthetic, 2000).issue == QuoteIssue::Invalid);
    put.sequence = 5;
    put.bids[0].price = 990;
    put.asks[0].quantity = 0;
    quotes.accept(put, 2000);
    CHECK(quotes.value(Direction::SellSynthetic, 2000).issue == QuoteIssue::Invalid);
    put.sequence = 6;
    put.asks[0].quantity = 10;
    quotes.accept(put, 2000);
    CHECK(quotes.value(Direction::SellSynthetic, 2000).issue == QuoteIssue::None);
}

void no_signal_or_depth_no_orders() {
    Harness test;
    test.engine.on_risk(true, 0);
    test.engine.on_book(book(0, 40040, 40052), 1);
    test.engine.on_book(book(1, 1100, 1110), 1);
    test.engine.on_book(book(2, 990, 1000), 1);
    CHECK(test.port.orders.empty());
    auto call = book(1, 1110, 1120, 2, 2);
    call.bids[0].quantity = 1;
    call.bid_count = 2;
    call.bids[1] = {1109, 2};
    test.engine.on_book(call, 2);
    CHECK(test.engine.quotes().value(Direction::SellSynthetic, 2).issue == QuoteIssue::Insufficient);
    CHECK(test.port.orders.empty());
    CHECK(!test.engine.locked());

    // 同一盘口在多档模式中可计算且可报到第二档，不能继续套用一档门禁。
    auto policy = execution_policy();
    policy.limit_policy = LimitPolicy::ConfiguredDepth;
    Harness sweeping(policy);
    sweeping.engine.on_risk(true, 0);
    sweeping.engine.on_book(book(0, 40040, 40052), 1);
    sweeping.engine.on_book(book(2, 990, 1000), 1);
    sweeping.engine.on_book(call, 2);
    CHECK(sweeping.port.orders.size() == 3);
    CHECK(sweeping.port.orders[1].request.limit_price == 1109);
}

void opening_reservations_and_single_lock() {
    Harness test;
    test.open();
    CHECK(test.engine.state() == ComboState::Opening);
    CHECK(test.engine.positions() == Quantities({0, 0, 0}));
    CHECK(test.engine.ledger().exposure(2).reserved == 3);
    test.engine.on_book(book(1, 1110, 1120, 2, 2), 2);
    CHECK(test.port.orders.size() == 3 && test.engine.cycle() == 1);
}

void preflight_reserves_all_before_first_call() {
    Harness test;
    unsigned callbacks = 0;
    test.port.during_submit = [&] {
        ++callbacks;
        CHECK(test.engine.ledger().order_count() == 3);
        CHECK(test.engine.ledger().exposure(1).reserved == 1);
        CHECK(test.engine.ledger().exposure(2).reserved == 3);
        CHECK(test.engine.ledger().exposure(3).reserved == 3);
    };
    test.open();
    CHECK(callbacks == 3);
}

void partial_submission_and_unknown() {
    for (const bool unknown : {false, true}) {
        Harness test;
        test.port.results = {SubmitResult::AcceptedLocally, unknown ? SubmitResult::OutcomeUnknown : SubmitResult::NotSent};
        test.open();
        CHECK(test.port.orders.size() == 2);
        CHECK(test.engine.ledger().order({1, 10, 3})->submission == SubmitResult::NotSent);
        CHECK(test.engine.state() == ComboState::CancelingOpen);
        CHECK(test.engine.locked());
        CHECK(test.port.cancels.size() == (unknown ? 2U : 1U));
        CHECK(test.engine.gate() == (unknown ? Gate::Recovering : Gate::Trading));
        CHECK(test.fill(1, 1, 2) == Result::Applied);
        if (unknown) {
            CHECK(test.port.orders.size() == 2);
            CHECK(test.engine.ledger().exposure(2).reserved == 3);
        } else {
            CHECK(test.port.orders.size() == 3);
            CHECK(test.port.orders.back().open_close == OpenClose::CloseToday);
            CHECK(test.port.orders.back().request.quantity == 1);
        }
    }
}

void third_leg_not_sent_cancels_known_legs() {
    Harness test;
    test.port.results = {SubmitResult::AcceptedLocally, SubmitResult::AcceptedLocally, SubmitResult::NotSent};
    test.open();
    CHECK(test.port.orders.size() == 3 && test.port.cancels.size() == 2);
    CHECK(test.fill(2, 1, 2) == Result::Applied);
    test.update(1, OrderState::Canceled, 0, 3);
    test.update(2, OrderState::Canceled, 1, 3);
    CHECK(test.port.orders.size() == 4);
    CHECK(test.port.orders.back().instrument == 102 && test.port.orders.back().request.quantity == 1);
    CHECK(test.port.orders.back().open_close == OpenClose::CloseToday);
}

void repair_second_snapshot_and_cancel_race() {
    Harness test;
    test.open();
    test.fill(1, 1, 2);
    test.fill(2, 1, 2);
    CHECK(test.engine.state() == ComboState::RepairingOpen);
    const auto first = book(1, 1078, 1088, 3, 2);
    test.engine.on_book(first, 3);
    CHECK(test.port.cancels.empty());
    CHECK(test.engine.on_book(first, 3) == Result::Stale);
    CHECK(test.port.cancels.empty());
    test.engine.on_book(book(1, 1080, 1090, 4, 3), 4);
    CHECK(test.engine.state() == ComboState::CancelingOpen);
    CHECK(test.port.cancels.size() == 2);
    test.update(2, OrderState::Canceled, 2, 5);
    test.update(3, OrderState::Canceled, 0, 5);
    CHECK(test.port.orders.size() == 3 && test.engine.gate() == Gate::Recovering);
    test.fill(2, 1, 6);
    CHECK(test.engine.gate() == Gate::Trading);
    CHECK(test.port.orders.size() == 5);
    CHECK(test.port.orders[3].request.quantity == 1 && test.port.orders[4].request.quantity == 3);
    CHECK(test.port.orders[3].request.limit_price == 1080);
    test.fill(4, 1, 7);
    test.fill(5, 3, 7);
    CHECK(test.engine.state() == ComboState::VerifyingOpen);
}

void repair_rechecks_latest_line() {
    Harness test;
    test.open();
    test.fill(1, 1, 2);
    test.fill(2, 1, 2);
    test.engine.on_book(book(1, 1080, 1090, 3, 2), 3);
    test.engine.on_book(book(1, 1070, 1080, 4, 3), 4);
    test.update(2, OrderState::Canceled, 1, 5);
    test.update(3, OrderState::Canceled, 0, 5);
    CHECK(test.engine.exit_requested());
    CHECK(test.engine.state() == ComboState::Closing);
    CHECK(test.port.orders.size() == 5);
    CHECK(test.port.orders[3].open_close == OpenClose::CloseToday);
    CHECK(test.port.orders[4].request.quantity == 1);
}

void two_low_snapshots_exit() {
    Harness test;
    test.open();
    test.fill(1, 1, 2);
    test.engine.on_book(book(1, 1078, 1088, 3, 2), 3);
    test.engine.on_book(book(1, 1076, 1086, 4, 3), 4);
    CHECK(test.engine.exit_requested());
    CHECK(test.port.cancels.size() == 2);
    test.update(2, OrderState::Canceled, 0, 5);
    test.update(3, OrderState::Canceled, 0, 5);
    CHECK(test.port.orders.size() == 4);
    CHECK(test.port.orders[3].instrument == 101 && test.port.orders[3].request.quantity == 1);
}

void no_tick_timeouts_and_unknown_lock() {
    Harness empty;
    empty.open();
    empty.engine.advance(101);
    CHECK(empty.port.cancels.size() == 3);
    for (std::uint64_t id = 1; id <= 3; ++id) { empty.update(id, OrderState::Canceled, 0, 102); }
    CHECK(empty.engine.state() == ComboState::VerifyingFlat && empty.engine.locked());
    CHECK(empty.engine.on_verification(empty.proof({0, 0, 0}), 103) == Result::Applied);
    CHECK(!empty.engine.locked());
    Harness partial;
    partial.open();
    partial.fill(1, 1, 2);
    partial.engine.advance(52);
    CHECK(partial.engine.state() == ComboState::CancelingOpen);
    partial.engine.advance(72);
    CHECK(partial.engine.gate() == Gate::Recovering && partial.engine.locked());
    CHECK(partial.port.orders.size() == 3);
}

void exit_signal_boundaries() {
    for (const bool reverse : {false, true}) {
        Harness test;
        test.holding(reverse);
        test.engine.on_book(book(1, reverse ? 1064 : 1030, reverse ? 1074 : 1036, 4, 2), 4);
        CHECK(test.engine.state() == ComboState::Holding);
        test.engine.on_book(book(1, reverse ? 1065 : 1030, reverse ? 1075 : 1035, 5, 3), 5);
        CHECK(test.engine.state() == ComboState::Closing);
        CHECK(test.port.orders.size() == 6);
    }
}

void partial_exit_reprices_once_and_retains_gap() {
    Harness test;
    test.holding();
    test.engine.request_exit(4);
    test.fill(4, 1, 5);
    test.fill(5, 1, 5);
    test.engine.on_book(book(1, 1090, 1100, 6, 2), 6);
    CHECK(test.port.cancels.size() == 2);
    test.engine.on_book(book(2, 980, 990, 7, 2), 7);
    CHECK(test.port.cancels.size() == 2);
    test.update(5, OrderState::Canceled, 2, 8);
    test.update(6, OrderState::Canceled, 0, 8);
    CHECK(test.port.orders.size() == 6 && test.engine.gate() == Gate::Recovering);
    test.fill(5, 1, 9);
    CHECK(test.port.orders.size() == 8);
    CHECK(test.port.orders[6].instrument == 102 && test.port.orders[6].request.quantity == 1);
    CHECK(test.port.orders[6].request.limit_price == 1100);
    CHECK(test.port.orders[7].request.limit_price == 980);
    test.fill(7, 1, 10);
    test.fill(8, 3, 10);
    CHECK(test.engine.state() == ComboState::VerifyingFlat);
    CHECK(test.engine.on_verification(test.proof({0, 0, 0}), 11) == Result::Applied);
}

void stop_is_sticky_and_closes_actual() {
    Harness test;
    test.open();
    test.fill(2, 1, 2);
    test.engine.on_risk(false, 3);
    CHECK(!test.engine.opening_permitted() && test.engine.exit_requested());
    CHECK(test.port.cancels.size() == 3);
    test.engine.on_risk(true, 4);
    for (std::uint64_t id = 1; id <= 3; ++id) { test.update(id, OrderState::Canceled, id == 2 ? 1 : 0, 5); }
    CHECK(test.engine.state() == ComboState::Closing);
    CHECK(test.port.orders.size() == 4);
    CHECK(test.port.orders.back().instrument == 102 && test.port.orders.back().request.quantity == 1);
}

void incomplete_and_conflicting_verification() {
    Harness test;
    test.open();
    test.fill(1, 1, 2);
    test.fill(2, 3, 2);
    test.fill(3, 3, 2);
    auto proof = test.proof({1, -3, 3});
    proof.trades_complete = false;
    CHECK(test.engine.on_verification(proof, 3) == Result::Blocked);
    CHECK(test.engine.state() == ComboState::VerifyingOpen);
    proof.trades_complete = true;
    proof.ledger_revision--;
    CHECK(test.engine.on_verification(proof, 4) == Result::Stale);
    proof.ledger_revision++;
    proof.signed_positions[0] = 0;
    CHECK(test.engine.on_verification(proof, 5) == Result::Conflict);
    CHECK(test.engine.gate() == Gate::Recovering && test.engine.locked());
}

void flat_lock_not_released_by_bad_proof() {
    Harness test;
    test.holding();
    test.engine.request_exit(4);
    test.fill(4, 1, 5);
    test.fill(5, 3, 5);
    test.fill(6, 3, 5);
    auto proof = test.proof({0, 0, 0});
    proof.active_orders = 1;
    CHECK(test.engine.on_verification(proof, 6) == Result::Conflict);
    CHECK(test.engine.locked() && test.engine.state() == ComboState::VerifyingFlat);
    test.engine.on_book(book(0, 40040, 40050, 7, 2), 7);
    CHECK(test.port.orders.size() == 6);
}

void failed_close_and_finite_rounds() {
    Harness rejected;
    rejected.holding();
    rejected.engine.request_exit(4);
    rejected.update(5, OrderState::Rejected, 0, 5);
    CHECK(rejected.engine.gate() == Gate::Recovering);
    CHECK(rejected.engine.positions() == Quantities({1, -3, 3}));
    auto policy = execution_policy();
    policy.max_close_rounds = 1;
    Harness limited(policy);
    limited.holding();
    limited.engine.request_exit(4);
    limited.engine.on_book(book(1, 1090, 1100, 5, 2), 5);
    for (std::uint64_t id = 4; id <= 6; ++id) { limited.update(id, OrderState::Canceled, 0, 6); }
    CHECK(limited.engine.gate() == Gate::Recovering && limited.engine.locked());
    CHECK(limited.port.orders.size() == 6);
}

void stale_exit_reports_unfinished() {
    Harness test;
    test.holding();
    test.engine.request_exit(2000);
    CHECK(test.engine.state() == ComboState::Closing && test.port.orders.size() == 3);
    CHECK(!test.port.alerts.empty());
    test.engine.advance(2200);
    CHECK(test.engine.gate() == Gate::Recovering);
    CHECK(test.engine.positions() == Quantities({1, -3, 3}));
}

void reentrant_callback_and_exception() {
    Harness test;
    unsigned blocked = 0;
    test.port.during_submit = [&] {
        try { test.engine.advance(1); }
        catch (const std::logic_error&) { ++blocked; }
    };
    test.open();
    CHECK(blocked == 3 && test.engine.gate() == Gate::Trading);
    Harness throwing;
    throwing.port.throw_submit = true;
    throwing.open();
    CHECK(throwing.port.orders.size() == 1);
    CHECK(throwing.engine.gate() == Gate::Recovering);
    CHECK(throwing.engine.ledger().exposure(1).reserved == 1);
}

void reject_bad_config_and_day_change() {
    auto policy = execution_policy();
    policy.acknowledgement = SimulationChoice::Unspecified;
    bool rejected = false;
    try { Harness invalid(policy); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
    auto spec = specification();
    spec.contracts[2].spec.multiplier = 200;
    rejected = false;
    try { QuoteCalculator invalid(spec, quote_policy()); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
    Harness test;
    test.holding();
    auto next_day = book(0, 40040, 40050, 4, 2);
    next_day.trading_day++;
    CHECK(test.engine.on_book(next_day, 4) == Result::Invalid);
    CHECK(test.engine.gate() == Gate::Recovering && test.engine.locked());
}

void batch_reservation_is_atomic() {
    OrderLedger ledger;
    ledger.add_intent({1, 1, 1, 101, Side::Buy, OpenClose::Open, 3});
    const std::array<OrderRequest, 2> requests{{{{1, 10, 1}, 1, 1000, 2}, {{1, 10, 2}, 1, 1000, 2}}};
    CHECK(ledger.reserve_batch(requests) == Result::Blocked);
    CHECK(ledger.order_count() == 0 && ledger.exposure(1).reserved == 0);
    CHECK(ledger.reserve({{1, 10, 3}, 1, 1000, 3}) == Result::Applied);
}

void repair_round_limit_and_budgets() {
    auto policy = execution_policy();
    policy.max_repairs = 1;
    Harness test(policy);
    test.open();
    test.fill(1, 1, 2);
    test.engine.on_book(book(1, 1080, 1090, 3, 2), 3);
    test.update(2, OrderState::Canceled, 0, 4);
    test.update(3, OrderState::Canceled, 0, 4);
    CHECK(test.port.orders.size() == 5);
    test.engine.on_book(book(1, 1080, 1090, 5, 3), 5);
    CHECK(test.engine.exit_requested() && test.port.cancels.size() == 4);
    test.update(4, OrderState::Canceled, 0, 6);
    test.update(5, OrderState::Canceled, 0, 6);
    CHECK(test.port.orders.size() == 6);
    CHECK(test.port.orders.back().open_close == OpenClose::CloseToday);

    policy = execution_policy();
    policy.submit_budget = 3;
    Harness no_budget(policy);
    no_budget.holding();
    no_budget.engine.request_exit(4);
    CHECK(no_budget.port.orders.size() == 3);
    CHECK(no_budget.engine.gate() == Gate::Recovering && no_budget.engine.locked());
    policy.cancel_budget = 1;
    Harness cancel_budget(policy);
    cancel_budget.open();
    cancel_budget.engine.on_risk(false, 2);
    CHECK(cancel_budget.port.cancels.size() == 1);
    CHECK(cancel_budget.engine.gate() == Gate::Recovering);
    CHECK(cancel_budget.engine.reservations(false) == Quantities({1, 3, 3}));
}

void verification_deadline_cannot_be_extended() {
    Harness test;
    test.open();
    test.fill(1, 1, 2);
    test.fill(2, 3, 2);
    test.fill(3, 3, 2);
    auto proof = test.proof({1, -3, 3});
    proof.funds_complete = false;
    CHECK(test.engine.on_verification(proof, 10) == Result::Blocked);
    CHECK(test.engine.on_verification(proof, 20) == Result::Blocked);
    test.engine.advance(32);
    CHECK(test.engine.gate() == Gate::Recovering);
    proof.funds_complete = true;
    CHECK(test.engine.on_verification(proof, 33) == Result::Blocked);
    CHECK(test.engine.state() == ComboState::VerifyingOpen && test.engine.locked());
}

void cancel_failure_never_replaces() {
    Harness test;
    test.open();
    test.fill(1, 1, 2);
    test.port.cancel_results = {SubmitResult::NotSent};
    test.engine.on_book(book(1, 1080, 1090, 3, 2), 3);
    CHECK(test.engine.gate() == Gate::Recovering);
    test.engine.on_book(book(1, 1100, 1110, 4, 3), 4);
    CHECK(test.port.orders.size() == 3);
    CHECK(test.engine.reservations(false) == Quantities({0, 3, 3}));
}

void duplicate_fill_does_not_charge_fees_twice() {
    Harness test;
    test.open();
    CHECK(test.fill(2, 1, 2, 90) == Result::Applied);
    CHECK(test.engine.fees() == 2);
    CHECK(test.fill(2, 1, 2, 90) == Result::Duplicate);
    CHECK(test.engine.fees() == 2);
    CHECK(test.engine.positions() == Quantities({0, -1, 0}));
}

void zero_fill_exit_policy_and_close_timeout() {
    auto policy = execution_policy();
    policy.reprice_zero_fill = false;
    Harness test(policy);
    test.holding();
    test.engine.request_exit(4);
    test.engine.on_book(book(1, 1090, 1100, 5, 2), 5);
    CHECK(test.port.cancels.empty());
    test.engine.advance(204);
    CHECK(test.port.cancels.size() == 3);
    CHECK(test.engine.gate() == Gate::Recovering && test.engine.locked());
}

// 以下能力、时间和盘口均为人工夹具，只验证门禁，不冒充真实Level-2服务。
QuotePolicy level2_policy() {
    QuotePolicy policy{500'000'000, 100'000'000, 1'000'000, 1000};
    policy.max_publication_interval_ns = 250'000'000;
    policy.feeds.fill({7, 1});
    return policy;
}

Book level2_book(std::size_t leg, MonoNs time = 1'000'000'000, std::uint64_t sequence = 1) {
    const std::array<PriceUnits, 3> bids{40040, 1100, 990};
    const std::array<PriceUnits, 3> asks{40050, 1110, 1000};
    auto result = book(leg, bids[leg], asks[leg], time, sequence);
    result.feed = {FeedService::Level2, 7, 1, true, 250'000'000, true, false};
    result.resolution_ns = 1'000'000;
    return result;
}

void level2_capabilities_fail_closed() {
    // 价格始终达到开仓线；各项能力错误必须阻止信号，不能借旧价格继续。
    const std::array expected{
        QuoteIssue::FeedUnverified, QuoteIssue::Level2Required, QuoteIssue::FeedUnverified,
        QuoteIssue::FeedUnverified, QuoteIssue::FeedMismatch, QuoteIssue::FeedMismatch,
        QuoteIssue::Frequency, QuoteIssue::Frequency, QuoteIssue::IncompleteFeed,
        QuoteIssue::IncompleteFeed, QuoteIssue::FeedUnverified, QuoteIssue::Frequency};
    for (std::size_t failure = 0; failure < expected.size(); ++failure) {
        auto policy = level2_policy();
        auto bad = level2_book(1);
        switch (failure) {
        case 0: bad.feed = {}; break;
        case 1: bad.feed.service = FeedService::Level1; break;
        case 2: bad.feed.verified = false; break;
        case 3: bad.feed.source_id = 0; break;
        case 4: bad.feed.source_id = 8; break;
        case 5: bad.feed.session_id = 2; break;
        case 6: bad.feed.publication_interval_ns = 0; break;
        case 7: bad.feed.publication_interval_ns = 250'000'001; break;
        case 8: bad.feed.complete_snapshot = false; break;
        case 9: bad.feed.loss_detected = true; break;
        case 10: policy.feeds[1] = {}; break;
        case 11: policy.max_publication_interval_ns = 0; break;
        }
        // 即使有真实形状的五档，Level-1或未知来源也不能成为Level-2。
        bad.bid_count = book_depth;
        bad.ask_count = book_depth;
        for (std::size_t level = 0; level < book_depth; ++level) {
            bad.bids[level] = {1100 - static_cast<PriceUnits>(level), 10};
            bad.asks[level] = {1110 + static_cast<PriceUnits>(level), 10};
        }
        QuoteCalculator calculator(specification(), policy);
        CHECK(calculator.accept(level2_book(0), 1'000'000'000) == Result::Applied);
        CHECK(calculator.accept(bad, 1'000'000'000) == Result::Applied);
        CHECK(calculator.accept(level2_book(2), 1'000'000'000) == Result::Applied);
        CHECK(calculator.value(Direction::SellSynthetic, 1'000'000'000).issue == expected[failure]);
        CHECK(calculator.value(Direction::BuySynthetic, 1'000'000'000).issue == expected[failure]);
        Prices limits{};
        CHECK(calculator.execution_prices(QuoteCalculator::sides(Direction::BuySynthetic),
                                           {0, 3, 0}, 1'000'000'000, limits) == expected[failure]);
    }
    CHECK(QuotePolicy{}.market_data_mode == MarketDataMode::RequireLevel2);
}

void level2_publication_intervals_are_configurable() {
    for (const std::uint64_t limit : {250'000'000ULL, 500'000'000ULL}) {
        auto policy = level2_policy();
        policy.max_publication_interval_ns = limit;
        QuoteCalculator calculator(specification(), policy);
        for (std::size_t leg = 0; leg < leg_count; ++leg) {
            auto input = level2_book(leg);
            input.feed.publication_interval_ns = limit;
            CHECK(calculator.accept(input, input.received_ns) == Result::Applied);
        }
        CHECK(calculator.value(Direction::SellSynthetic, 1'000'000'000).issue == QuoteIssue::None);
        auto call = level2_book(1, 1'100'000'001, 2);
        call.feed.publication_interval_ns = limit;
        CHECK(calculator.accept(call, call.received_ns) == Result::Applied);
        // 允许500ms发布，不代表允许三腿相差500ms。
        CHECK(calculator.value(Direction::SellSynthetic, call.received_ns).issue == QuoteIssue::Timestamp);
        call = level2_book(1, 1'100'000'001, 3);
        call.feed.publication_interval_ns = limit + 1;
        CHECK(calculator.accept(call, call.received_ns) == Result::Applied);
        CHECK(calculator.value(Direction::SellSynthetic, call.received_ns).issue == QuoteIssue::Frequency);
    }
    QuoteCalculator stricter(specification(), level2_policy());
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        auto input = level2_book(leg);
        input.feed.publication_interval_ns = 500'000'000;
        CHECK(stricter.accept(input, input.received_ns) == Result::Applied);
    }
    CHECK(stricter.value(Direction::SellSynthetic, 1'000'000'000).issue == QuoteIssue::Frequency);
}

void level2_timing_and_depth_are_independent() {
    QuoteCalculator calculator(specification(), level2_policy());
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        CHECK(calculator.accept(level2_book(leg), 1'000'000'000) == Result::Applied);
    }
    // 深度服务可以在稀疏盘口时只有一档；必须保留真实数量，不补造空档。
    CHECK(calculator.value(Direction::SellSynthetic, 1'000'000'000).issue == QuoteIssue::None);
    auto call = level2_book(1, 1'100'000'000, 2);
    CHECK(calculator.accept(call, call.received_ns) == Result::Applied);
    CHECK(calculator.value(Direction::SellSynthetic, call.received_ns).issue == QuoteIssue::None);
    call = level2_book(1, 1'100'000'001, 3);
    CHECK(calculator.accept(call, call.received_ns) == Result::Applied);
    CHECK(calculator.value(Direction::SellSynthetic, call.received_ns).issue == QuoteIssue::Timestamp);
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        CHECK(calculator.accept(level2_book(leg, 1'200'000'000, 4), 1'200'000'000) == Result::Applied);
    }
    CHECK(calculator.value(Direction::SellSynthetic, 1'700'000'001).issue == QuoteIssue::Stale);
    call = level2_book(1, 1'200'000'000, 5);
    call.resolution_ns = 1'000'001;
    CHECK(calculator.accept(call, call.received_ns) == Result::Applied);
    CHECK(calculator.value(Direction::SellSynthetic, call.received_ns).issue == QuoteIssue::Timestamp);
    call = level2_book(1, 1'200'000'000, 6);
    call.bids[0].quantity = 1;
    call.bids[1] = {1090, 2};
    call.bid_count = 2;
    CHECK(calculator.accept(call, call.received_ns) == Result::Applied);
    const auto valuation = calculator.value(Direction::SellSynthetic, call.received_ns);
    CHECK(valuation.issue == QuoteIssue::None && !valuation.top_sufficient);
    CHECK(valuation.line.numerator == 130 && valuation.line.denominator == 3);
    CHECK(!valuation.line.at_least(50));
    call.sequence = 7;
    call.bid_count = 1;
    CHECK(calculator.accept(call, call.received_ns) == Result::Applied);
    CHECK(calculator.value(Direction::SellSynthetic, call.received_ns).issue == QuoteIssue::Insufficient);
}

void level2_downgrade_invalidates_previous_prices() {
    QuoteCalculator calculator(specification(), level2_policy());
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        CHECK(calculator.accept(level2_book(leg), 1'000'000'000) == Result::Applied);
    }
    auto call = level2_book(1, 1'000'100'000, 2);
    call.feed.service = FeedService::Level1;
    CHECK(calculator.accept(call, call.received_ns) == Result::Applied);
    CHECK(calculator.value(Direction::SellSynthetic, call.received_ns).issue == QuoteIssue::Level2Required);
    CHECK(calculator.accept(level2_book(1), call.received_ns) == Result::Stale);
    CHECK(calculator.value(Direction::SellSynthetic, call.received_ns).issue == QuoteIssue::Level2Required);
    call = level2_book(1, 1'000'200'000, 3);
    call.feed.loss_detected = true;
    CHECK(calculator.accept(call, call.received_ns) == Result::Applied);
    CHECK(calculator.value(Direction::SellSynthetic, call.received_ns).issue == QuoteIssue::IncompleteFeed);
    call = level2_book(1, 1'000'300'000, 4);
    CHECK(calculator.accept(call, call.received_ns) == Result::Applied);
    CHECK(calculator.value(Direction::SellSynthetic, call.received_ns).issue == QuoteIssue::None);
}

void level2_engine_uses_each_event_without_assumed_fills() {
    TestPort port;
    ComboEngine engine(specification(), level2_policy(), execution_policy(), 1, 10, port);
    engine.on_risk(true, 0);
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        auto input = level2_book(leg);
        if (leg == 1) {
            input.feed.service = FeedService::Level1;
        }
        CHECK(engine.on_book(input, input.received_ns) == Result::Applied);
    }
    CHECK(port.orders.empty() && engine.state() == ComboState::Idle);
    auto call = level2_book(1, 1'000'100'000, 2);
    call.bids[0].price = 1099;
    CHECK(engine.on_book(call, call.received_ns) == Result::Applied);
    CHECK(port.orders.empty());
    call = level2_book(1, 1'000'200'000, 3);
    CHECK(engine.on_book(call, call.received_ns) == Result::Applied);
    CHECK(port.orders.size() == 3 && engine.state() == ComboState::Opening);
    CHECK(engine.positions() == Quantities({0, 0, 0}));
    CHECK(engine.reservations(false) == Quantities({1, 3, 3}));
    CHECK(engine.quotes().vector() == QuoteVector({1, 3, 1}));
}

void time_overflow_and_bad_book_block() {
    Harness test;
    bool rejected = false;
    try { test.engine.advance(std::numeric_limits<MonoNs>::max()); }
    catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
    test.open();
    auto bad = book(1, 1100, 1110, 2, 2);
    bad.exchange_ns = -1;
    CHECK(test.engine.on_book(bad, 2) == Result::Invalid);
    CHECK(test.engine.gate() == Gate::Recovering);
}

}

int main() {
    const std::vector<std::pair<const char*, std::function<void()>>> tests{
        {"observation accepts late fills without automatic trading", observation_accepts_fills_without_automatic_trading},
        {"observation explicit cancel and exit", observation_allows_explicit_cancel_and_exit},
        {"Q11 Q12 Q14 Level-2 capability gates", level2_capabilities_fail_closed},
        {"Q12 configurable 250ms and 500ms publication", level2_publication_intervals_are_configurable},
        {"Q12 Q13 independent timing and depth", level2_timing_and_depth_are_independent},
        {"Q14 downgrade and loss invalidate old prices", level2_downgrade_invalidates_previous_prices},
        {"Q15 every event drives orders without fills", level2_engine_uses_each_event_without_assumed_fills},
        {"Q01 Q02 O02 complete cycles both directions", directions_and_complete_cycle},
        {"Q03 Q04 Q05 rational weighting", signal_boundaries_and_weighting},
        {"Q06 Q07 Q09 quote health", quote_health_and_timestamp_boundaries},
        {"Q03 top-only execution policy", no_signal_or_depth_no_orders},
        {"O01 single combination lock", opening_reservations_and_single_lock},
        {"atomic preflight", preflight_reserves_all_before_first_call},
        {"O04 O12 submission outcomes", partial_submission_and_unknown},
        {"O03 third leg not sent", third_leg_not_sent_cancels_known_legs},
        {"O05 O08 Q08 R02 repair race", repair_second_snapshot_and_cancel_race},
        {"O06 latest line recheck", repair_rechecks_latest_line},
        {"O07 two low snapshots", two_low_snapshots_exit},
        {"O09 O10 R08 no-tick deadlines", no_tick_timeouts_and_unknown_lock},
        {"E01 exit thresholds both directions", exit_signal_boundaries},
        {"E02 E03 E04 partial exit race", partial_exit_reprices_once_and_retains_gap},
        {"E07 sticky risk exit", stop_is_sticky_and_closes_actual},
        {"S03 partial verification", incomplete_and_conflicting_verification},
        {"E10 flat proof disagreement", flat_lock_not_released_by_bad_proof},
        {"E05 E06 finite exit", failed_close_and_finite_rounds},
        {"no valid exit price", stale_exit_reports_unfinished},
        {"S08 reentry and exceptions", reentrant_callback_and_exception},
        {"configuration and trading day", reject_bad_config_and_day_change},
        {"batch rollback", batch_reservation_is_atomic},
        {"O11 repair and command budgets", repair_round_limit_and_budgets},
        {"finite verification deadline", verification_deadline_cannot_be_extended},
        {"R06 failed cancellation", cancel_failure_never_replaces},
        {"R03 fill fee idempotency", duplicate_fill_does_not_charge_fees_twice},
        {"E05 zero-fill policy and deadline", zero_fill_exit_policy_and_close_timeout},
        {"time overflow and invalid book", time_overflow_and_bad_book_block},
    };
    std::size_t failures = 0;
    for (const auto& [label, test] : tests) {
        try {
            test();
            std::cout << "PASS " << label << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL " << label << ": " << error.what() << '\n';
        }
    }
    std::cout << "combo_tests=" << tests.size() << " failed=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}
