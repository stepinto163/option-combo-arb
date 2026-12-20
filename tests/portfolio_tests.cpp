#include "option_arb/simulation/portfolio_simulation.hpp"
#include <deque>
#include <functional>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

using namespace option_arb;
#define CHECK(expression) do { if (!(expression)) { throw std::runtime_error( \
    std::string("检查失败: ") + #expression + " 行=" + std::to_string(__LINE__)); } } while (false)

namespace {
struct Port final : TradingPort {
    std::vector<OutboundOrder> orders;
    std::vector<ActionContext> contexts;
    std::vector<OrderKey> cancels;
    std::vector<std::string> alerts;
    std::deque<SubmitResult> results;
    std::function<void()> during_submit;
    SubmitResult submit(const OutboundOrder& order, const ActionContext& context) override {
        orders.push_back(order);
        contexts.push_back(context);
        if (during_submit) { during_submit(); }
        if (results.empty()) { return SubmitResult::AcceptedLocally; }
        const auto result = results.front();
        results.pop_front();
        return result;
    }
    SubmitResult cancel(OrderKey order, const ActionContext&) override {
        cancels.push_back(order);
        return SubmitResult::AcceptedLocally;
    }
    void verify(ComboState, const ActionContext&) noexcept override {}
    void transition(ComboState, const ActionContext&) noexcept override {}
    void alert(const char* text, const ActionContext&) noexcept override { alerts.emplace_back(text); }
};

struct Harness {
    PortfolioSimulationProfile profile;
    Port port;
    PortfolioEngine engine;
    SessionTime time{20261120, 34200, 1'000'000};
    std::map<InstrumentId, std::uint64_t> sequences;
    std::uint64_t trade_id{1};
    explicit Harness(PortfolioSimulationProfile config = synthetic_portfolio_v1())
        : profile(config), engine(profile.policy, profile.candidates, port) {}
    Book quote(InstrumentId instrument, PriceUnits bid, PriceUnits ask, bool continuous = true) {
        Book value;
        value.instrument = instrument;
        value.sequence = ++sequences[instrument];
        value.clock_epoch = 1;
        value.received_ns = time.mono_ns;
        value.exchange_ns = static_cast<std::int64_t>(time.mono_ns);
        value.resolution_ns = 1;
        value.trading_day = time.trading_day;
        value.continuous = continuous;
        value.bid_count = 1;
        value.ask_count = 1;
        value.bids[0] = {bid, 10};
        value.asks[0] = {ask, 10};
        return value;
    }
    void market(std::size_t index, PriceUnits edge = 50) {
        const auto& spec = profile.candidates[index].spec;
        engine.on_book(quote(spec.contracts[0].spec.instrument, 40040, 40050), time);
        const auto call = 43050 + edge - spec.contracts[1].strike;
        engine.on_book(quote(spec.contracts[1].spec.instrument, call, call + 10), time);
        engine.on_book(quote(spec.contracts[2].spec.instrument, 2990, 3000), time);
    }
    AccountFunds funds(std::uint64_t sequence, std::int64_t used, std::initializer_list<std::size_t> reflected = {}, std::int64_t equity = 10000) {
        AccountFunds value;
        value.trading_day = time.trading_day;
        value.sequence = sequence;
        value.received_ns = time.mono_ns;
        value.equity = equity;
        value.margin_used = used;
        value.complete = true;
        for (const auto index : reflected) { value.reflected_cycles[value.reflected_count++] = engine.reservation_token(index); }
        return value;
    }
    void activate(std::initializer_list<std::size_t> indices) {
        for (const auto index : indices) {
            market(index);
            engine.on_future_trade(profile.candidates[index].spec.contracts[0].underlying, 40000, time);
        }
        CHECK(engine.on_funds(funds(1, 1000), time) == Result::Applied);
    }
    OrderKey key(std::size_t index, std::uint32_t reference) const {
        return {1, 10, (static_cast<std::uint64_t>(index + 1) << 32) | reference};
    }
    TradeFill make_fill(std::size_t index, std::uint32_t reference, Quantity quantity) {
        const auto* order = engine.ledger().order(key(index, reference));
        CHECK(order != nullptr);
        const auto* intent = engine.ledger().intent(order->request.intent);
        return {{1, 1, time.trading_day, 1, trade_id++}, order->request.key, intent->instrument,
                intent->side, intent->open_close, quantity, order->request.limit_price};
    }
    SimulatedVerification proof(std::size_t index, Quantities expected, std::uint32_t day = 0) const {
        const auto& candidate = engine.candidate(index);
        return {candidate.cycle(), candidate.revision(), day == 0 ? time.trading_day : day,
                true, true, true, true, expected, 0, false};
    }
    void holding(std::size_t index) {
        time.mono_ns += 1'000'000;
        CHECK(engine.on_fill(make_fill(index, 1, 1), time) == Result::Applied);
        CHECK(engine.on_fill(make_fill(index, 2, 3), time) == Result::Applied);
        CHECK(engine.on_fill(make_fill(index, 3, 3), time) == Result::Applied);
        CHECK(engine.candidate(index).positions() == Quantities({1, -3, 3}));
        CHECK(engine.on_verification(index, proof(index, {1, -3, 3}), time) == Result::Applied);
        CHECK(engine.candidate(index).state() == ComboState::Holding);
    }
    std::array<SimulatedVerification, 10> rollover_proofs(std::initializer_list<std::size_t> held, std::uint32_t day = 20261123) const {
        std::array<SimulatedVerification, 10> proofs;
        for (std::size_t index = 0; index < proofs.size(); ++index) { proofs[index] = proof(index, {0, 0, 0}, day); }
        for (const auto index : held) { proofs[index] = proof(index, {1, -3, 3}, day); }
        return proofs;
    }
    void roll(std::initializer_list<std::size_t> held) {
        auto next = SessionTime{20261123, 34200, time.mono_ns + 100'000'000'000};
        CHECK(engine.roll_day(next, rollover_proofs(held), 2) == Result::Applied);
        time = next;
        sequences.clear();
    }
    void close_fills(std::size_t index) {
        time.mono_ns += 1'000'000;
        CHECK(engine.on_fill(make_fill(index, 4, 1), time) == Result::Applied);
        CHECK(engine.on_fill(make_fill(index, 5, 3), time) == Result::Applied);
        CHECK(engine.on_fill(make_fill(index, 6, 3), time) == Result::Applied);
        CHECK(engine.candidate(index).state() == ComboState::VerifyingFlat);
        CHECK(engine.on_verification(index, proof(index, {0, 0, 0}), time) == Result::Applied);
    }
};

void atm_five_competitors_and_lock() {
    Harness test;
    const std::array<PriceUnits, 5> edges{50, 60, 80, 70, 50};
    for (std::size_t index = 0; index < 5; ++index) { test.market(index, edges[index]); }
    CHECK(test.port.orders.empty());
    CHECK(test.engine.on_future_trade(1, 40000, test.time) == Result::Applied);
    CHECK(test.engine.atm(1) == 40000);
    CHECK(test.engine.on_funds(test.funds(1, 1000), test.time) == Result::Applied);
    CHECK(test.engine.candidate(2).locked());
    CHECK(test.engine.active_count() == 1 && test.port.orders.size() == 3);
    CHECK(test.engine.on_future_trade(1, 40600, test.time) == Result::Stale);
    CHECK(test.engine.atm(1) == 40000);
    test.market(4, 100);
    CHECK(test.engine.active_count() == 1 && test.port.orders.size() == 3);
}

void atm_rounding_tie_and_missing_strikes() {
    Harness tie;
    for (std::size_t index = 0; index < 5; ++index) { tie.market(index); }
    tie.engine.on_future_trade(1, 40000, tie.time);
    tie.engine.on_funds(tie.funds(1, 1000), tie.time);
    CHECK(tie.engine.candidate(0).locked());
    Harness half;
    half.market(0, 100);
    half.engine.on_future_trade(1, 40500, half.time);
    CHECK(half.engine.atm(1) == 41000);
    half.engine.on_funds(half.funds(1, 1000), half.time);
    CHECK(half.port.orders.empty());
    half.market(4);
    CHECK(half.engine.candidate(4).locked());
    Harness missing;
    missing.market(2);
    missing.engine.on_future_trade(1, 50000, missing.time);
    missing.engine.on_funds(missing.funds(1, 1000), missing.time);
    CHECK(missing.port.orders.empty());
}

void two_indices_share_account_and_ids() {
    Harness test;
    test.activate({2, 7});
    CHECK(test.engine.active_count() == 2 && test.engine.unreflected_margin() == 6000);
    CHECK(test.port.orders.size() == 6);
    CHECK(test.port.orders[0].request.key != test.port.orders[3].request.key);
    CHECK(&test.engine.candidate(2).ledger() == &test.engine.candidate(7).ledger());
    test.holding(2);
    test.holding(7);
    CHECK(test.engine.on_funds(test.funds(2, 6000, {2, 7}), test.time) == Result::Applied);
    CHECK(test.engine.unreflected_margin() == 0 && !test.engine.reduce_only());
    auto unknown = test.make_fill(2, 1, 1);
    unknown.order.reference = 999;
    CHECK(test.engine.on_fill(unknown, test.time) == Result::Unowned);
    CHECK(test.engine.candidate(2).gate() == Gate::Halted && test.engine.candidate(7).gate() == Gate::Halted);
}

void exact_margin_boundary_and_frozen() {
    Harness exact;
    exact.market(2);
    exact.engine.on_future_trade(1, 40000, exact.time);
    exact.engine.on_funds(exact.funds(1, 5000), exact.time);
    CHECK(exact.engine.active_count() == 1);
    Harness above;
    above.market(2);
    above.engine.on_future_trade(1, 40000, above.time);
    auto funds = above.funds(1, 5000);
    funds.frozen_open = 1;
    above.engine.on_funds(funds, above.time);
    CHECK(above.port.orders.empty());
    Harness one_budget;
    one_budget.market(2);
    one_budget.market(7);
    one_budget.engine.on_future_trade(1, 40000, one_budget.time);
    one_budget.engine.on_future_trade(2, 40000, one_budget.time);
    one_budget.engine.on_funds(one_budget.funds(1, 3000), one_budget.time);
    CHECK(one_budget.engine.active_count() == 1);
}

void rank_profit_then_wait_for_new_funds() {
    Harness test;
    test.activate({2, 7});
    test.holding(2);
    test.holding(7);
    test.engine.on_book(test.quote(1004, 3050, 3060), test.time);
    test.engine.on_book(test.quote(1014, 3080, 3090), test.time);
    CHECK(test.engine.candidate(2).unrealized_minor_units(test.time.mono_ns) == 60000);
    CHECK(test.engine.candidate(7).unrealized_minor_units(test.time.mono_ns) == -30000);
    test.engine.on_funds(test.funds(2, 9000, {2, 7}), test.time);
    CHECK(test.engine.reduce_only());
    CHECK(test.engine.candidate(2).state() == ComboState::Closing);
    CHECK(test.engine.candidate(7).state() == ComboState::Holding);
    test.close_fills(2);
    CHECK(test.engine.candidate(7).state() == ComboState::Holding);
    test.engine.advance(test.time);
    CHECK(test.port.orders.size() == 9);
    test.engine.on_funds(test.funds(3, 7000, {7}), test.time);
    CHECK(test.engine.reduce_only());
    CHECK(test.engine.resume(test.time) == Result::Applied);
    CHECK(!test.engine.reduce_only());
}

void still_over_limit_closes_next_only_after_snapshot() {
    Harness test;
    test.activate({2, 7});
    test.holding(2);
    test.holding(7);
    test.engine.on_funds(test.funds(2, 9000, {2, 7}), test.time);
    CHECK(test.engine.candidate(2).state() == ComboState::Closing);
    test.close_fills(2);
    CHECK(test.engine.candidate(7).state() == ComboState::Holding);
    test.engine.on_funds(test.funds(3, 9000, {7}), test.time);
    CHECK(test.engine.candidate(7).state() == ComboState::Closing);
}

void missing_valuation_never_becomes_zero() {
    Harness test;
    test.activate({2, 7});
    test.holding(2);
    test.holding(7);
    test.engine.on_book(test.quote(1014, 3100, 3110, false), test.time);
    test.engine.on_funds(test.funds(2, 9000, {2, 7}), test.time);
    CHECK(test.engine.reduce_only());
    CHECK(test.port.orders.size() == 6);
    CHECK(test.engine.candidate(2).state() == ComboState::Holding);
    CHECK(!test.port.alerts.empty());
}

void weekend_rollover_and_mixed_account_offsets() {
    Harness test;
    test.activate({2});
    auto old_fill = test.make_fill(2, 1, 1);
    CHECK(test.engine.on_fill(old_fill, test.time) == Result::Applied);
    CHECK(test.engine.on_fill(test.make_fill(2, 2, 3), test.time) == Result::Applied);
    CHECK(test.engine.on_fill(test.make_fill(2, 3, 3), test.time) == Result::Applied);
    CHECK(test.engine.on_verification(2, test.proof(2, {1, -3, 3}), test.time) == Result::Applied);
    test.roll({2});
    CHECK(test.engine.time().trading_day == 20261123 && test.engine.atm(1) == 0);
    CHECK(test.engine.on_fill(old_fill, test.time) == Result::Duplicate);
    CHECK(test.engine.gate() == Gate::Trading);
    test.market(2);
    test.market(7);
    test.engine.on_future_trade(2, 40000, test.time);
    test.engine.on_funds(test.funds(1, 3000, {2}), test.time);
    CHECK(test.engine.active_count() == 2);
    test.holding(7);
    test.engine.stop(test.time);
    CHECK(test.port.orders.size() == 12);
    for (std::size_t order = 6; order < 12; ++order) {
        const auto strategy = test.port.contexts[order].strategy_id;
        CHECK(test.port.orders[order].open_close == (strategy == 3 ? OpenClose::CloseYesterday : OpenClose::CloseToday));
    }
    test.close_fills(2);
    test.close_fills(7);
    CHECK(test.engine.candidate(2).fees() == 32);
    CHECK(test.engine.candidate(7).fees() == 53);
    CHECK(test.engine.active_count() == 0);
}

void second_day_threshold_boundaries() {
    const std::array<unsigned, 3> boundaries{37800, 48600, 52200};
    const std::array<PriceUnits, 3> thresholds{-10, -15, -20};
    for (std::size_t stage = 0; stage < boundaries.size(); ++stage) {
        Harness test;
        test.activate({2});
        test.holding(2);
        test.roll({2});
        test.time.second_of_day = boundaries[stage] - 1;
        test.time.mono_ns += 20'000'000'000;
        test.engine.on_funds(test.funds(1, 3000, {2}), test.time);
        test.market(2);
        const auto ask = 3030 - thresholds[stage] + 1;
        test.engine.on_book(test.quote(1004, ask - 10, ask), test.time);
        CHECK(test.engine.candidate(2).state() == ComboState::Holding);
        test.time.second_of_day = boundaries[stage];
        test.time.mono_ns += 1'000'000'000;
        test.engine.advance(test.time);
        CHECK(test.engine.candidate(2).state() == ComboState::Holding);
        // 时间跨过1秒后，旧F/P与新C不满足100ms配对；必须由输入更新全部腿。
        test.market(2);
        test.engine.on_book(test.quote(1004, ask - 11, ask - 1), test.time);
        CHECK(test.engine.candidate(2).state() == ComboState::Closing);
        CHECK(test.port.orders.back().open_close == OpenClose::CloseYesterday);
    }
}

void first_day_never_uses_second_day_schedule() {
    Harness test;
    test.activate({2});
    test.holding(2);
    test.time.second_of_day = 52200;
    test.time.mono_ns += 20'000'000'000;
    test.engine.on_funds(test.funds(2, 3000, {2}), test.time);
    test.market(2);
    test.engine.on_book(test.quote(1004, 3040, 3050), test.time);
    CHECK(test.engine.candidate(2).state() == ComboState::Holding);
}

void force_and_final_deadline_preserve_exposure() {
    Harness test;
    test.activate({2});
    test.holding(2);
    test.roll({2});
    test.time.second_of_day = 53400;
    test.time.mono_ns += 20'000'000'000;
    test.engine.advance(test.time);
    CHECK(test.engine.candidate(2).state() == ComboState::Closing);
    CHECK(test.port.orders.size() == 3);
    test.time.second_of_day = 53700;
    test.time.mono_ns += 300'000'000'000;
    test.engine.advance(test.time);
    CHECK(test.engine.final_exit_incomplete() && test.engine.reduce_only());
    CHECK(test.engine.candidate(2).positions() == Quantities({1, -3, 3}));
    CHECK(test.engine.active_count() == 1 && test.engine.gate() == Gate::Recovering);
}

void rollover_requires_all_evidence_and_two_day_limit() {
    Harness test;
    test.activate({2});
    test.holding(2);
    auto proofs = test.rollover_proofs({2});
    proofs[2].funds_complete = false;
    const SessionTime next{20261123, 34200, 100'000'000'000};
    CHECK(test.engine.roll_day(next, proofs, 2) == Result::Blocked);
    CHECK(test.engine.candidate(0).quotes().spec().trading_day == 20261120);
    CHECK(test.engine.candidate(2).quotes().spec().trading_day == 20261120);
    test.roll({2});
    auto third = test.rollover_proofs({2}, 20261124);
    CHECK(test.engine.roll_day({20261124, 34200, test.time.mono_ns + 100'000'000'000}, third, 3) == Result::Blocked);
}

void shared_budget_and_stale_funds() {
    auto profile = synthetic_portfolio_v1();
    profile.policy.submit_budget_per_day = 5;
    Harness test(profile);
    test.activate({2, 7});
    CHECK(test.engine.active_count() == 1 && test.port.orders.size() == 3);
    Harness stale;
    stale.market(2);
    stale.engine.on_funds(stale.funds(1, 1000), stale.time);
    stale.time.mono_ns += 11'000'000'000;
    stale.engine.on_future_trade(1, 40000, stale.time);
    stale.market(2);
    CHECK(stale.port.orders.empty());
}

void invalid_funds_and_old_snapshot() {
    Harness test;
    auto funds = test.funds(1, 1000);
    CHECK(test.engine.on_funds(funds, test.time) == Result::Applied);
    CHECK(test.engine.on_funds(funds, test.time) == Result::Stale);
    funds.sequence = 2;
    funds.reflected_count = 1;
    funds.reflected_cycles[0] = (3ULL << 32) | 1;
    CHECK(test.engine.on_funds(funds, test.time) == Result::Invalid);
    CHECK(test.engine.gate() == Gate::Recovering);
}

void no_trading_at_lunch_or_without_atm() {
    Harness missing;
    missing.market(2);
    missing.engine.on_funds(missing.funds(1, 1000), missing.time);
    CHECK(missing.port.orders.empty());
    Harness lunch;
    lunch.time.second_of_day = 41400;
    lunch.market(2);
    lunch.engine.on_funds(lunch.funds(1, 1000), lunch.time);
    CHECK(lunch.engine.on_future_trade(1, 40000, lunch.time) == Result::Invalid);
    CHECK(lunch.port.orders.empty());
}

void shared_unknown_gate_blocks_other_index() {
    Harness test;
    test.port.results = {SubmitResult::OutcomeUnknown};
    test.activate({2, 7});
    CHECK(test.engine.gate() == Gate::Recovering);
    CHECK(test.port.orders.size() == 1);
    CHECK(test.engine.active_count() == 1);
    CHECK(test.engine.candidate(7).state() == ComboState::Idle);
}

void account_reentry_and_rollover_overflow() {
    Harness test;
    unsigned blocked = 0;
    test.port.during_submit = [&] {
        try { test.engine.advance(test.time); }
        catch (const std::logic_error&) { ++blocked; }
    };
    test.activate({2, 7});
    CHECK(blocked == 6);
    CHECK(test.engine.gate() == Gate::Trading);
    test.holding(2);
    test.holding(7);
    const auto proofs = test.rollover_proofs({2, 7});
    CHECK(test.engine.roll_day({20261123, 34200, std::numeric_limits<MonoNs>::max()}, proofs, 2) == Result::Blocked);
    CHECK(test.engine.candidate(0).quotes().spec().trading_day == 20261120);
    CHECK(test.engine.candidate(7).quotes().spec().trading_day == 20261120);
    Harness invalid;
    CHECK(invalid.engine.on_future_trade(1, 100001, invalid.time) == Result::Invalid);
    CHECK(invalid.engine.atm(1) == 0);
}

void third_index_cap_and_one_two_two_ratio() {
    const auto profile = synthetic_portfolio_v1();
    std::array<CandidateConfig, 11> configs;
    std::copy(profile.candidates.begin(), profile.candidates.end(), configs.begin());
    configs[10] = profile.candidates[2];
    configs[10].spec.target = {1, 2, 2};
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        configs[10].spec.contracts[leg].underlying = 3;
        configs[10].spec.contracts[leg].spec.instrument = static_cast<InstrumentId>(3000 + leg);
    }
    configs[10].spec.contracts[0].spec.multiplier = 200;
    Port port;
    PortfolioEngine engine(profile.policy, configs, port);
    const SessionTime time{20261120, 34200, 1'000'000};
    auto feed = [&](PortfolioEngine& target, const CandidateConfig& config) {
        for (std::size_t leg = 0; leg < leg_count; ++leg) {
            Book value;
            value.instrument = config.spec.contracts[leg].spec.instrument;
            value.sequence = 1;
            value.clock_epoch = 1;
            value.received_ns = time.mono_ns;
            value.exchange_ns = static_cast<std::int64_t>(time.mono_ns);
            value.resolution_ns = 1;
            value.trading_day = time.trading_day;
            value.continuous = true;
            value.bid_count = 1;
            value.ask_count = 1;
            value.bids[0] = {leg == 0 ? 40040 : leg == 1 ? 3100 : 2990, 10};
            value.asks[0] = {leg == 0 ? 40050 : leg == 1 ? 3110 : 3000, 10};
            target.on_book(value, time);
        }
        target.on_future_trade(config.spec.contracts[0].underlying, 40000, time);
    };
    for (const auto index : {2, 7, 10}) { feed(engine, configs[index]); }
    AccountFunds funds;
    funds.trading_day = time.trading_day;
    funds.sequence = 1;
    funds.received_ns = time.mono_ns;
    funds.equity = 100000;
    funds.complete = true;
    engine.on_funds(funds, time);
    CHECK(engine.active_count() == 2 && port.orders.size() == 6);
    CHECK(!engine.candidate(10).locked());
    Port ratio_port;
    PortfolioEngine ratio(profile.policy, {&configs[10], 1}, ratio_port);
    feed(ratio, configs[10]);
    ratio.on_funds(funds, time);
    CHECK(ratio_port.orders.size() == 3);
    CHECK(ratio_port.orders[0].request.quantity == 1);
    CHECK(ratio_port.orders[1].request.quantity == 2 && ratio_port.orders[2].request.quantity == 2);
}
}

int main() {
    const std::vector<std::pair<const char*, std::function<void()>>> tests{
        {"ATM five candidates and lock", atm_five_competitors_and_lock},
        {"ATM rounding ties and missing strikes", atm_rounding_tie_and_missing_strikes},
        {"shared ledger identities and funds reflection", two_indices_share_account_and_ids},
        {"margin boundary and frozen reservation", exact_margin_boundary_and_frozen},
        {"profit ranking and new-funds barrier", rank_profit_then_wait_for_new_funds},
        {"continued overlimit reduction", still_over_limit_closes_next_only_after_snapshot},
        {"missing mark is not zero", missing_valuation_never_becomes_zero},
        {"weekend rollover mixed today/yesterday offsets", weekend_rollover_and_mixed_account_offsets},
        {"second-day threshold boundaries", second_day_threshold_boundaries},
        {"first-day schedule", first_day_never_uses_second_day_schedule},
        {"force and final incomplete exit", force_and_final_deadline_preserve_exposure},
        {"rollover evidence and maximum holding days", rollover_requires_all_evidence_and_two_day_limit},
        {"shared send budget and stale funds", shared_budget_and_stale_funds},
        {"invalid or duplicate funds", invalid_funds_and_old_snapshot},
        {"session and ATM gates", no_trading_at_lunch_or_without_atm},
        {"unknown outcome blocks entire account", shared_unknown_gate_blocks_other_index},
        {"account reentry and atomic rollover range", account_reentry_and_rollover_overflow},
        {"third index cap and 1:2:2 ratio", third_index_cap_and_one_two_two_ratio},
    };
    unsigned failures = 0;
    for (const auto& [label, test] : tests) {
        try { test(); std::cout << "PASS " << label << '\n'; }
        catch (const std::exception& error) { ++failures; std::cerr << "FAIL " << label << ": " << error.what() << '\n'; }
    }
    std::cout << "portfolio_tests=" << tests.size() << " failed=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}
