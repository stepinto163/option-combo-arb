#include "option_arb/csv_replay.hpp"
#include "option_arb/p3_simulation.hpp"
#include <iostream>
#include <stdexcept>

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

void batch_selection() {
    auto profile = synthetic_p3_v1();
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
}

int main() {
    try {
        matching();
        batch_selection();
        std::cout << "PASS next_quote_latency_limit_depth_cancel_and_auction\nPASS atomic_batch_best_candidate\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
