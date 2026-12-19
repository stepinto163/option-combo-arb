#include "option_arb/domain/order_ledger.hpp"
#include "option_arb/infrastructure/virtual_clock.hpp"
#include <algorithm>
#include <array>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace option_arb;

// 不使用assert，Release构建也必须执行所有断言。
#define CHECK(expression) do { if (!(expression)) { throw std::runtime_error( \
    std::string("检查失败: ") + #expression + " 行=" + std::to_string(__LINE__)); } } while (false)

namespace {

constexpr OrderKey first_order{1, 10, 1};

void setup(OrderLedger& ledger, Quantity quantity = 3) {
    CHECK(ledger.add_intent({1, 1, 1, 101, Side::Buy, OpenClose::Open, quantity}) == Result::Applied);
    CHECK(ledger.reserve({first_order, 1, 1000, quantity}) == Result::Applied);
}

TradeFill trade(std::uint64_t id, Quantity quantity = 1, OrderKey order = first_order) {
    return {{order.account, 1, 20261123, 1, id}, order, 101, Side::Buy, OpenClose::Open, quantity, 1000};
}

void totals(const OrderLedger& ledger, Quantity filled, Quantity reserved, Quantity remaining) {
    const auto actual = ledger.exposure(1);
    CHECK(actual.filled == filled);
    CHECK(actual.reserved == reserved);
    CHECK(actual.remaining == remaining);
}

void cancel_race() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.fill(trade(1)) == Result::Applied);
    CHECK(ledger.request_cancel(first_order) == Result::Applied);
    CHECK(ledger.order(first_order)->cancel_pending);
    totals(ledger, 1, 2, 0);
    CHECK(ledger.fill(trade(2)) == Result::Applied);
    CHECK(ledger.update({first_order, OrderState::Canceled, 3, 2, 1}) == Result::Applied);
    totals(ledger, 2, 0, 1);
    CHECK(ledger.reserve({{1, 10, 2}, 1, 1000, 2}) == Result::Blocked);
    CHECK(ledger.reserve({{1, 10, 2}, 1, 1000, 1}) == Result::Applied);
}

void terminal_before_fill() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.fill(trade(1)) == Result::Applied);
    CHECK(ledger.update({first_order, OrderState::Canceled, 3, 2, 1}) == Result::Applied);
    CHECK(ledger.gate() == Gate::Recovering);
    totals(ledger, 1, 2, 0);
    CHECK(ledger.reserve({{1, 10, 2}, 1, 1000, 1}) == Result::Blocked);
    CHECK(ledger.fill(trade(2)) == Result::Applied);
    CHECK(ledger.gate() == Gate::Trading);
    totals(ledger, 2, 0, 1);
}

void duplicate_fill() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.fill(trade(1)) == Result::Applied);
    CHECK(ledger.fill(trade(1)) == Result::Duplicate);
    CHECK(ledger.fill(trade(1)) == Result::Duplicate);
    CHECK(ledger.fill_count() == 1);
    CHECK(ledger.order(first_order)->fill_value == 1000);
    totals(ledger, 1, 2, 0);
}

void duplicate_conflict() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.fill(trade(1)) == Result::Applied);
    auto changed = trade(1);
    changed.price = 999;
    CHECK(ledger.fill(changed) == Result::Conflict);
    CHECK(ledger.fill_count() == 1);
    CHECK(ledger.gate() == Gate::Recovering);
    totals(ledger, 1, 2, 0);
}

void cumulative_not_position() {
    for (const bool update_first : {true, false}) {
        OrderLedger ledger;
        setup(ledger);
        if (update_first) {
            CHECK(ledger.update({first_order, OrderState::PartFilled, 3, 1, {}}) == Result::Applied);
            totals(ledger, 0, 3, 0);
            CHECK(ledger.gate() == Gate::Recovering);
        }
        CHECK(ledger.fill(trade(1)) == Result::Applied);
        if (!update_first) {
            CHECK(ledger.update({first_order, OrderState::PartFilled, 3, 1, {}}) == Result::Applied);
        }
        totals(ledger, 1, 2, 0);
        CHECK(ledger.gate() == Gate::Trading);
    }
}

void fill_before_status() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.fill(trade(1, 3)) == Result::Applied);
    CHECK(ledger.order(first_order)->state == OrderState::Filled);
    CHECK(ledger.update({first_order, OrderState::Working, 3, 0, {}}) == Result::Stale);
    CHECK(ledger.order(first_order)->state == OrderState::Filled);
    totals(ledger, 3, 0, 0);
}

void failed_cancel_stays_reserved() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.request_cancel(first_order) == Result::Applied);
    CHECK(ledger.cancel_failed(first_order) == Result::Applied);
    totals(ledger, 0, 3, 0);
    CHECK(ledger.reserve({{1, 10, 2}, 1, 1000, 3}) == Result::Blocked);
    CHECK(ledger.fill(trade(1, 3)) == Result::Applied);
    totals(ledger, 3, 0, 0);
    CHECK(ledger.gate() == Gate::Recovering);
}

void late_fill_after_cancel() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.fill(trade(1)) == Result::Applied);
    CHECK(ledger.update({first_order, OrderState::Canceled, 3, 1, 2}) == Result::Applied);
    CHECK(ledger.update({first_order, OrderState::Working, 3, 0, {}}) == Result::Stale);
    CHECK(ledger.fill(trade(2)) == Result::Conflict);
    CHECK(ledger.order(first_order)->state == OrderState::Canceled);
    CHECK(ledger.gate() == Gate::Recovering);
    totals(ledger, 2, 1, 0);
}

void distinct_trade_scopes() {
    OrderLedger ledger;
    setup(ledger, 10);
    auto value = trade(1);
    CHECK(ledger.fill(value) == Result::Applied);
    ++value.key.trading_day;
    CHECK(ledger.fill(value) == Result::Applied);
    ++value.key.exchange;
    CHECK(ledger.fill(value) == Result::Applied);
    ++value.key.scope;
    CHECK(ledger.fill(value) == Result::Applied);
    CHECK(ledger.fill_count() == 4);
    totals(ledger, 4, 6, 0);
}

void overfill_is_visible() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.fill(trade(1, 4)) == Result::Conflict);
    totals(ledger, 4, 0, -1);
    CHECK(ledger.order(first_order)->fill_value == 4000);
    CHECK(ledger.gate() == Gate::Recovering);
}

void submission_semantics() {
    for (const auto result : {SubmitResult::AcceptedLocally, SubmitResult::NotSent, SubmitResult::OutcomeUnknown}) {
        OrderLedger ledger;
        setup(ledger);
        CHECK(ledger.submit_result(first_order, result) == Result::Applied);
        CHECK(ledger.submit_result(first_order, result) == Result::Duplicate);
        if (result == SubmitResult::NotSent) {
            totals(ledger, 0, 0, 3);
            CHECK(ledger.reserve({{1, 10, 2}, 1, 1000, 3}) == Result::Applied);
        } else {
            totals(ledger, 0, 3, 0);
            CHECK(ledger.reserve({{1, 10, 2}, 1, 1000, 3}) == Result::Blocked);
            if (result == SubmitResult::AcceptedLocally) {
                CHECK(ledger.order(first_order)->state == OrderState::PendingSubmit);
                CHECK(ledger.gate() == Gate::Trading);
            } else {
                CHECK(ledger.gate() == Gate::Recovering);
                CHECK(ledger.update({first_order, OrderState::Canceled, 3, 0, 3}) == Result::Applied);
                totals(ledger, 0, 3, 0);
            }
        }
    }
}

void contradicted_not_sent() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.submit_result(first_order, SubmitResult::NotSent) == Result::Applied);
    CHECK(ledger.fill(trade(1)) == Result::Conflict);
    totals(ledger, 1, 2, 0);
    CHECK(ledger.gate() == Gate::Recovering);
}

void scoped_order_identity() {
    OrderLedger ledger;
    setup(ledger, 6);
    CHECK(ledger.submit_result(first_order, SubmitResult::NotSent) == Result::Applied);
    const OrderKey new_session{1, 11, 1};
    CHECK(ledger.reserve({new_session, 1, 1000, 3}) == Result::Applied);
    CHECK(ledger.fill(trade(1, 1, new_session)) == Result::Applied);
    CHECK(ledger.fill(trade(2, 1, first_order)) == Result::Conflict);
    CHECK(ledger.order(first_order)->filled == 1);
    CHECK(ledger.order(new_session)->filled == 1);
}

void unowned_fill_preserved() {
    OrderLedger ledger;
    CHECK(ledger.fill(trade(1)) == Result::Unowned);
    CHECK(ledger.fill(trade(1)) == Result::Duplicate);
    CHECK(ledger.gate() == Gate::Halted);
    CHECK(ledger.fill_count() == 1);
    CHECK(ledger.orphan_count() == 1);
    CHECK(ledger.order_count() == 0);
    CHECK(ledger.fill_at(0) == trade(1));
}

void mismatched_fill_not_assigned() {
    OrderLedger ledger;
    setup(ledger);
    auto value = trade(1);
    value.open_close = OpenClose::CloseToday;
    CHECK(ledger.fill(value) == Result::Unowned);
    CHECK(ledger.gate() == Gate::Halted);
    totals(ledger, 0, 3, 0);
}

void quantity_budget_and_opposite_side() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.reserve({{1, 10, 2}, 1, 1000, 1}) == Result::Blocked);
    CHECK(ledger.add_intent({2, 2, 1, 101, Side::Sell, OpenClose::Open, 3}) == Result::Applied);
    CHECK(ledger.reserve({{1, 10, 2}, 2, 1000, 3}) == Result::Blocked);
    CHECK(ledger.update({first_order, OrderState::Canceled, 3, 0, 3}) == Result::Applied);
    CHECK(ledger.reserve({{1, 10, 2}, 2, 1000, 3}) == Result::Applied);
}

void malformed_status_blocks() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.update({first_order, OrderState::Canceled, 3, 2, 2}) == Result::Conflict);
    totals(ledger, 0, 3, 0);
    CHECK(ledger.gate() == Gate::Recovering);
}

void conflicting_terminal() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.update({first_order, OrderState::Canceled, 3, 0, 3}) == Result::Applied);
    CHECK(ledger.update({first_order, OrderState::Filled, 3, 3, 0}) == Result::Conflict);
    totals(ledger, 0, 3, 0);
    CHECK(ledger.gate() == Gate::Recovering);
}

void quantity_and_price_bounds() {
    OrderLedger ledger;
    CHECK(ledger.add_intent({1, 1, 1, 101, Side::Buy, OpenClose::Open, max_quantity + 1}) == Result::Invalid);
    CHECK(ledger.add_intent({1, 1, 1, 101, Side::Buy, OpenClose::Open, max_quantity}) == Result::Applied);
    CHECK(ledger.reserve({first_order, 1, max_price + 1, 1}) == Result::Invalid);
    CHECK(ledger.reserve({first_order, 1, max_price, -1}) == Result::Invalid);
    CHECK(ledger.reserve({first_order, 1, max_price, max_quantity}) == Result::Applied);
    auto value = trade(1, max_quantity);
    value.price = max_price;
    CHECK(ledger.fill(value) == Result::Applied);
    CHECK(ledger.order(first_order)->fill_value == max_price * max_quantity);
    value.key.reference = 2;
    value.quantity = std::numeric_limits<Quantity>::max();
    CHECK(ledger.fill(value) == Result::Invalid);
    CHECK(ledger.fill_count() == 1);
}

void order_capacity_is_explicit() {
    OrderLedger ledger;
    CHECK(ledger.add_intent({1, 1, 1, 101, Side::Buy, OpenClose::Open, 1}) == Result::Applied);
    for (std::size_t index = 0; index < order_capacity; ++index) {
        const OrderKey key{1, 10, index + 1};
        CHECK(ledger.reserve({key, 1, 1000, 1}) == Result::Applied);
        CHECK(ledger.submit_result(key, SubmitResult::NotSent) == Result::Applied);
    }
    CHECK(ledger.reserve({{1, 10, order_capacity + 1}, 1, 1000, 1}) == Result::Capacity);
    CHECK(ledger.order_count() == order_capacity);
    CHECK(ledger.overflow_count() == 1);
    CHECK(ledger.gate() == Gate::Halted);
}

void fill_capacity_is_explicit() {
    OrderLedger ledger;
    setup(ledger, max_quantity);
    for (std::size_t index = 0; index < fill_capacity; ++index) {
        CHECK(ledger.fill(trade(index + 1)) == Result::Applied);
    }
    CHECK(ledger.fill(trade(1)) == Result::Duplicate);
    CHECK(ledger.fill(trade(fill_capacity + 1)) == Result::Capacity);
    CHECK(ledger.fill_count() == fill_capacity);
    CHECK(ledger.overflow_count() == 1);
    CHECK(ledger.gate() == Gate::Halted);
}

void intent_capacity_is_explicit() {
    OrderLedger ledger;
    for (std::size_t index = 0; index < intent_capacity; ++index) {
        CHECK(ledger.add_intent({index + 1, 1, 1, 101, Side::Buy, OpenClose::Open, 1}) == Result::Applied);
    }
    CHECK(ledger.add_intent({intent_capacity + 1, 1, 1, 101, Side::Buy, OpenClose::Open, 1}) == Result::Capacity);
    CHECK(ledger.gate() == Gate::Halted);
}

void owner_thread_enforced() {
    OrderLedger ledger;
    bool rejected = false;
    std::thread other([&] {
        try { ledger.require_recovery(); }
        catch (const std::logic_error&) { rejected = true; }
    });
    other.join();
    CHECK(rejected);
    CHECK(ledger.gate() == Gate::Trading);
}

void virtual_time_generations() {
    VirtualClock clock(10);
    CHECK(clock.arm({1, 1, 10}, 10) == Result::Applied);
    CHECK(clock.arm({1, 2, 10}, 20) == Result::Applied);
    CHECK(clock.disarm({1, 1, 10}) == Result::Stale);
    CHECK(clock.arm({1, 1, 10}, 15) == Result::Stale);
    CHECK(clock.arm({2, 1, 9}, 15) == Result::Invalid);
    CHECK(clock.advance(10, 10).empty());
    CHECK(clock.arm({2, 1, 10}, 20) == Result::Applied);
    const auto due = clock.advance(10, 20);
    CHECK(due.size() == 2);
    CHECK(due[0].token.id == 1 && due[0].token.generation == 2);
    CHECK(due[1].token.id == 2);
    CHECK(clock.advance(10, 20).empty());
    CHECK(clock.arm({1, 2, 10}, 30) == Result::Stale);
    CHECK(clock.arm({1, 3, 10}, 30) == Result::Applied);
    CHECK(clock.disarm({1, 3, 10}) == Result::Applied);
    CHECK(clock.advance(10, 30).empty());
    bool backwards = false;
    bool epoch = false;
    try { (void)clock.advance(10, 29); } catch (const std::invalid_argument&) { backwards = true; }
    try { (void)clock.advance(11, 31); } catch (const std::invalid_argument&) { epoch = true; }
    CHECK(backwards && epoch);
}

void timer_capacity_is_explicit() {
    VirtualClock clock(1);
    for (std::size_t index = 0; index < timer_capacity; ++index) {
        CHECK(clock.arm({index + 1, 1, 1}, 100) == Result::Applied);
    }
    CHECK(clock.arm({timer_capacity + 1, 1, 1}, 100) == Result::Capacity);
    CHECK(clock.advance(1, 100).size() == timer_capacity);
}

void cancellation_report_permutations() {
    // 四个独立回报的全部24种到达顺序，应收敛到同一事实与剩余预算。
    std::array<int, 4> events{0, 1, 2, 3};
    do {
        OrderLedger ledger;
        setup(ledger);
        CHECK(ledger.request_cancel(first_order) == Result::Applied);
        for (const auto event : events) {
            if (event == 0 || event == 1) {
                CHECK(ledger.fill(trade(event + 1)) == Result::Applied);
            } else if (event == 2) {
                CHECK(ledger.update({first_order, OrderState::Canceled, 3, 2, 1}) == Result::Applied);
            } else {
                const auto result = ledger.update({first_order, OrderState::PartFilled, 3, 1, {}});
                CHECK(result == Result::Applied || result == Result::Stale);
            }
        }
        CHECK(ledger.order(first_order)->state == OrderState::Canceled);
        CHECK(ledger.gate() == Gate::Trading);
        totals(ledger, 2, 0, 1);
    } while (std::next_permutation(events.begin(), events.end()));
}

void pending_status_cannot_regress_working() {
    OrderLedger ledger;
    setup(ledger);
    CHECK(ledger.update({first_order, OrderState::Working, 3, 0, {}}) == Result::Applied);
    CHECK(ledger.update({first_order, OrderState::PendingSubmit, 3, 0, {}}) == Result::Applied);
    CHECK(ledger.order(first_order)->state == OrderState::Working);
}

}

int main() {
    const std::vector<std::pair<const char*, std::function<void()>>> tests{
        {"R01 cancel_race", cancel_race},
        {"R02 terminal_before_fill", terminal_before_fill},
        {"R03 duplicate_fill", duplicate_fill},
        {"duplicate_conflict", duplicate_conflict},
        {"R04 cumulative_not_position", cumulative_not_position},
        {"R05 fill_before_status", fill_before_status},
        {"R06 core failed_cancel_stays_reserved", failed_cancel_stays_reserved},
        {"R07 late_fill_after_cancel", late_fill_after_cancel},
        {"R10 distinct_trade_scopes", distinct_trade_scopes},
        {"R11 overfill_is_visible", overfill_is_visible},
        {"submission_semantics", submission_semantics},
        {"contradicted_not_sent", contradicted_not_sent},
        {"S05 core scoped_order_identity", scoped_order_identity},
        {"S06 core unowned_fill_preserved", unowned_fill_preserved},
        {"mismatched_fill_not_assigned", mismatched_fill_not_assigned},
        {"quantity_budget_and_opposite_side", quantity_budget_and_opposite_side},
        {"malformed_status_blocks", malformed_status_blocks},
        {"conflicting_terminal", conflicting_terminal},
        {"quantity_and_price_bounds", quantity_and_price_bounds},
        {"order_capacity_is_explicit", order_capacity_is_explicit},
        {"fill_capacity_is_explicit", fill_capacity_is_explicit},
        {"intent_capacity_is_explicit", intent_capacity_is_explicit},
        {"owner_thread_enforced", owner_thread_enforced},
        {"S09 S10 core virtual_time_generations", virtual_time_generations},
        {"timer_capacity_is_explicit", timer_capacity_is_explicit},
        {"cancellation_report_permutations", cancellation_report_permutations},
        {"pending_status_cannot_regress_working", pending_status_cannot_regress_working},
    };
    std::size_t failed = 0;
    for (const auto& [test_name, test] : tests) {
        try {
            test();
            std::cout << "PASS " << test_name << '\n';
        } catch (const std::exception& error) {
            ++failed;
            std::cerr << "FAIL " << test_name << ": " << error.what() << '\n';
        }
    }
    std::cout << "tests=" << tests.size() << " failed=" << failed << '\n';
    return failed == 0 ? 0 : 1;
}
