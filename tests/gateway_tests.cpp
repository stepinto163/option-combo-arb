#include "option_arb/gateway.hpp"
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace option_arb;
#define CHECK(expression) do { if (!(expression)) { throw std::runtime_error(std::string("检查失败: ") + #expression); } } while (false)

namespace {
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
        {"single_owner_and_deadline_overflow", single_owner_and_deadline_overflow}
    };
    for (const auto& [name, test] : tests) {
        try { test(); std::cout << "PASS " << name << '\n'; }
        catch (const std::exception& error) { std::cerr << "FAIL " << name << ": " << error.what() << '\n'; return 1; }
    }
}
