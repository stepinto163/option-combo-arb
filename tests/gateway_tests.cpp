#include "option_arb/infrastructure/gateway.hpp"
#include "option_arb/monitoring/price_monitor.hpp"
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <sstream>

using namespace option_arb;
#define CHECK(expression) do { if (!(expression)) { throw std::runtime_error(std::string("检查失败: ") + #expression); } } while (false)

namespace {
PriceMonitor monitor_fixture() {
    return PriceMonitor({InstrumentSpec{1, 10, 1, 300, 1}, InstrumentSpec{2, 10, 1, 100, 1},
        InstrumentSpec{3, 10, 1, 100, 1}}, 40000, 20261125);
}

Book monitor_book(std::size_t leg) {
    Book book{};
    book.instrument = static_cast<InstrumentId>(leg + 1);
    book.sequence = leg + 1;
    book.clock_epoch = 1;
    book.received_ns = 100;
    book.exchange_ns = 1000;
    book.trading_day = 20261125;
    book.resolution_ns = std::numeric_limits<std::uint64_t>::max();
    book.bid_count = book.ask_count = 1;
    const Prices bids{40040, 1100, 990};
    const Prices asks{40050, 1110, 1000};
    book.bids[0] = {bids[leg], leg == 0 ? 1 : 3};
    book.asks[0] = {asks[leg], leg == 0 ? 1 : 3};
    return book;
}

std::string monitor_report(PriceMonitor& monitor, MonoNs now = 100) {
    std::ostringstream output;
    monitor.print(output, now);
    return output.str();
}

void live_monitor_formula_and_no_execution() {
    auto monitor = monitor_fixture();
    CHECK(monitor_report(monitor).find("WAITING_FOR_PRICE") != std::string::npos);
    for (std::size_t leg = 0; leg < 3; ++leg) {
        CHECK(monitor.accept(monitor_book(leg)) == Result::Applied);
    }
    auto report = monitor_report(monitor);
    CHECK(report.find("4000.0000 + 110.0000 - 100.0000 - 4005.0000 = 5.0000 points; compare >= 5 -> MET") != std::string::npos);
    CHECK(report.find("4004.0000 - 4000.0000 - 111.0000 + 99.0000 = -8.0000") != std::string::npos);
    CHECK(report.find("orders_sent=0 fills_assumed=0") != std::string::npos);
    CHECK(report.find("level2_eligibility=not_evaluated") != std::string::npos);
    CHECK(report.find("timestamp_precision=unverified") != std::string::npos);
    auto changed = monitor_book(0);
    changed.sequence = 4;
    changed.bids[0].price = 40170;
    changed.asks[0].price = 40180;
    CHECK(monitor.accept(changed) == Result::Applied);
    report = monitor_report(monitor);
    CHECK(report.find("4017.0000 - 4000.0000 - 111.0000 + 99.0000 = 5.0000 points; compare >= 5 -> MET") != std::string::npos);
}

void live_monitor_stale_invalid_and_depth() {
    auto monitor = monitor_fixture();
    for (std::size_t leg = 0; leg < 3; ++leg) {
        CHECK(monitor.accept(monitor_book(leg)) == Result::Applied);
    }
    CHECK(monitor_report(monitor, 5'000'000'101ULL).find("SPREAD_UNAVAILABLE") != std::string::npos);
    monitor.invalidate(2);
    CHECK(monitor_report(monitor).find("INVALID_LATEST_INPUT") != std::string::npos);
    auto call = monitor_book(1);
    call.sequence = 4;
    call.bids[0].quantity = 1;
    call.bids[1] = {1095, 2};
    call.bid_count = 2;
    CHECK(monitor.accept(call) == Result::Applied);
    CHECK(monitor_report(monitor).find("4.6667 points; compare >= 5 -> NOT_MET; top_quantity=insufficient") != std::string::npos);
    call.sequence = 5;
    call.bid_count = 1;
    CHECK(monitor.accept(call) == Result::Applied);
    CHECK(monitor_report(monitor).find("SELL_SYNTHETIC INSUFFICIENT_DEPTH") != std::string::npos);
    CHECK(monitor.accept(call) == Result::Stale);
    CHECK(monitor_report(monitor).find("SPREAD_UNAVAILABLE") != std::string::npos);
    call.sequence = 6;
    call.bids[0].price = -1;
    CHECK(monitor.accept(call) == Result::Invalid);
}

void queue_copies_and_latches_overflow() {
    CallbackQueue<int, 2> queue;
    int value = 10;
    CHECK(queue.push(value));
    value = 20;
    CHECK(queue.push(value));
    CHECK(!queue.push(30));
    CHECK(queue.pop() == 10);
    CHECK(queue.pop() == 20);
    CHECK(!queue.pop());
    CHECK(queue.empty());
    CHECK(!queue.push(40));
    CHECK(queue.dropped() == 2);
}

void concurrent_callback_producers() {
    // 有限功能检查：四线程各16条，不做吞吐或延迟测量。
    CallbackQueue<int, 64> queue;
    std::array<std::thread, 4> producers;
    for (std::size_t producer = 0; producer < producers.size(); ++producer) {
        producers[producer] = std::thread([&, producer] {
            for (int sequence = 0; sequence < 16; ++sequence) {
                queue.push(static_cast<int>(producer) * 16 + sequence);
            }
        });
    }
    for (auto& producer : producers) {
        producer.join();
    }
    std::array<int, 4> next{};
    std::size_t count{};
    while (const auto value = queue.pop()) {
        const auto producer = static_cast<std::size_t>(*value / 16);
        CHECK(*value % 16 == next[producer]);
        ++next[producer];
        ++count;
    }
    CHECK(count == 64);
    CHECK(queue.dropped() == 0);
}

void complete_queries(QueryAudit& audit) {
    for (int slot = 0; slot < 5; ++slot) {
        const auto kind = static_cast<QueryKind>(slot);
        CHECK(audit.begin(kind, slot + 1, 10, 20) == Result::Applied);
        CHECK(audit.accept({kind, slot + 1, 1, 20261125, slot == 4, true, 0}, 10) == Result::Applied);
    }
}

void independent_query_completion() {
    QueryAudit audit(1, 20261125);
    CHECK(!audit.complete());
    CHECK(audit.begin(QueryKind::Orders, 1, 10, 20) == Result::Applied);
    CHECK(audit.begin(QueryKind::Funds, 2, 10, 20) == Result::Blocked);
    CHECK(audit.accept({QueryKind::Orders, 1, 1, 20261125, true, false, 0}, 11) == Result::Applied);
    CHECK(audit.pending());
    CHECK(!audit.complete());
    CHECK(audit.accept({QueryKind::Orders, 1, 1, 20261125, false, true, 0}, 12) == Result::Applied);
    CHECK(!audit.pending());
    CHECK(audit.rows(QueryKind::Orders) == 1);
    CHECK(audit.rows(QueryKind::Funds) == 0);
    CHECK(!audit.complete());
    CHECK(audit.accept({QueryKind::Orders, 1, 1, 20261125, true, true, 0}, 13) == Result::Stale);
    CHECK(audit.rows(QueryKind::Orders) == 1);
}

void complete_is_not_trading_permission() {
    QueryAudit audit(1, 20261125);
    complete_queries(audit);
    CHECK(audit.complete());
    CHECK(audit.rows(QueryKind::Orders) == 0);
    CHECK(audit.rows(QueryKind::Funds) == 1);
    audit.account_event();
    CHECK(audit.dirty());
    CHECK(!audit.complete());
    CHECK(audit.begin(QueryKind::Funds, 6, 12, 20) == Result::Applied);
    CHECK(audit.accept({QueryKind::Funds, 6, 1, 20261125, true, true, 0}, 13) == Result::Applied);
    CHECK(!audit.complete());
}

void old_epoch_and_request_cannot_complete() {
    QueryAudit audit(2, 20261125);
    CHECK(audit.begin(QueryKind::Orders, 10, 10, 20) == Result::Applied);
    CHECK(audit.accept({QueryKind::Orders, 10, 1, 20261125, false, true, 0}, 11) == Result::Stale);
    CHECK(audit.accept({QueryKind::Orders, 9, 2, 20261125, false, true, 0}, 12) == Result::Stale);
    CHECK(audit.pending());
    CHECK(audit.accept({QueryKind::Orders, 10, 2, 20261125, false, true, 0}, 13) == Result::Applied);
    CHECK(audit.begin(QueryKind::Funds, 10, 14, 20) == Result::Invalid);
}

void errors_wrong_day_and_wrong_kind_latch() {
    for (int failure = 0; failure < 3; ++failure) {
        QueryAudit audit(1, 20261125);
        CHECK(audit.begin(QueryKind::Orders, 1, 10, 20) == Result::Applied);
        QueryReceipt receipt{QueryKind::Orders, 1, 1, 20261125, false, true, 0};
        if (failure == 0) { receipt.error = 42; }
        if (failure == 1) { receipt.trading_day = 20261124; }
        if (failure == 2) { receipt.kind = QueryKind::Funds; }
        CHECK(audit.accept(receipt, 11) == Result::Conflict);
        CHECK(audit.failed());
        CHECK(!audit.complete());
        CHECK(audit.begin(QueryKind::Orders, 2, 12, 20) == Result::Blocked);
    }
}

void timeout_disconnect_and_clock_regression() {
    QueryAudit audit(1, 20261125);
    CHECK(audit.begin(QueryKind::Trades, 1, 10, 20) == Result::Applied);
    audit.advance(29);
    CHECK(!audit.failed());
    audit.advance(30);
    CHECK(audit.failed());
    CHECK(audit.accept({QueryKind::Trades, 1, 1, 20261125, false, true, 0}, 30) == Result::Blocked);
    QueryAudit regressed(1, 20261125);
    regressed.advance(10);
    regressed.advance(9);
    CHECK(regressed.failed());
    QueryAudit disconnected(1, 20261125);
    complete_queries(disconnected);
    disconnected.fail();
    CHECK(!disconnected.complete());
}

void single_owner_and_deadline_overflow() {
    QueryAudit audit(1, 20261125);
    bool blocked{};
    std::thread callback([&] {
        try { audit.account_event(); } catch (const std::logic_error&) { blocked = true; }
    });
    callback.join();
    CHECK(blocked);
    CHECK(!audit.dirty());
    CHECK(audit.begin(QueryKind::Funds, 1, 1, std::numeric_limits<MonoNs>::max()) == Result::Invalid);
}
}

int main() {
    const std::vector<std::pair<const char*, std::function<void()>>> tests{
        {"queue_copies_and_latches_overflow", queue_copies_and_latches_overflow},
        {"concurrent_callback_producers", concurrent_callback_producers},
        {"independent_query_completion", independent_query_completion},
        {"complete_is_not_trading_permission", complete_is_not_trading_permission},
        {"old_epoch_and_request_cannot_complete", old_epoch_and_request_cannot_complete},
        {"errors_wrong_day_and_wrong_kind_latch", errors_wrong_day_and_wrong_kind_latch},
        {"timeout_disconnect_and_clock_regression", timeout_disconnect_and_clock_regression},
        {"single_owner_and_deadline_overflow", single_owner_and_deadline_overflow},
        {"live_monitor_formula_and_no_execution", live_monitor_formula_and_no_execution},
        {"live_monitor_stale_invalid_and_depth", live_monitor_stale_invalid_and_depth}
    };
    for (const auto& [name, test] : tests) {
        try { test(); std::cout << "PASS " << name << '\n'; }
        catch (const std::exception& error) { std::cerr << "FAIL " << name << ": " << error.what() << '\n'; return 1; }
    }
}
