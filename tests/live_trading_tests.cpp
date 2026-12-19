#include "option_arb/runtime/live_trading.hpp"
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace option_arb;
using namespace option_arb::runtime;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x))                                                                                                      \
            throw std::runtime_error(#x);                                                                              \
    } while (false)
namespace {
struct Observer : TradingPort {
    SubmitResult submit(const OutboundOrder &, const ActionContext &) override {
        return SubmitResult::NotSent;
    }
    SubmitResult cancel(OrderKey, const ActionContext &) override {
        return SubmitResult::NotSent;
    }
    void verify(ComboState, const ActionContext &) noexcept override {}
    void transition(ComboState, const ActionContext &) noexcept override {}
    void alert(const char *, const ActionContext &) noexcept override {}
};
struct Wire : ExecutionChannel {
    std::vector<OutboundOrder> orders;
    unsigned cancels{};
    ChannelId id() const noexcept override {
        return 201;
    }
    std::uint32_t account() const noexcept override {
        return 1;
    }
    bool ready() const noexcept override {
        return true;
    }
    SubmitResult submit(const OutboundOrder &order) override {
        orders.push_back(order);
        return SubmitResult::AcceptedLocally;
    }
    SubmitResult cancel(OrderKey) override {
        ++cancels;
        return SubmitResult::AcceptedLocally;
    }
};
struct SessionStub : Session {
    Wire wire;
    std::optional<ComboSpec> specification;
    std::optional<ComboSpec> combo_spec() override {
        return specification;
    }
    std::uint64_t request{}, cycle{}, revision{};
    void start() override {}
    void poll(EventSink &) override {}
    bool initialized() const override {
        return true;
    }
    std::uint32_t trading_day() const override {
        return 20261218;
    }
    ExecutionChannel *execution() override {
        return &wire;
    }
    void stop() override {}
    bool request_snapshot(std::uint64_t r, std::uint64_t c, std::uint64_t v) override {
        request = r;
        cycle = c;
        revision = v;
        return true;
    }
    std::uint64_t account_generation() const override {
        return 1;
    }
    std::optional<PriceUnits> bounded_price(InstrumentId, PriceUnits value) override {
        return value;
    }
};
struct Test {
    Observer observer;
    SessionStub session;
    ExecutionRouter router{1, observer};
    MonoNs time{1'000'000'000};
    std::unique_ptr<LiveTrading> trading;
    std::unique_ptr<BrokerSnapshot> external = std::make_unique<BrokerSnapshot>();
    Test() {
        RuntimeConfig config;
        config.mode = RunMode::PublicExecution;
        config.trading_seconds = 60;
        config.instruments.push_back({{1, 10, 100, 5, 1}, "cu2701", "SHFE"});
        router.add(session.wire);
        router.bind(0, 201);
        trading = std::make_unique<LiveTrading>(config, session, router, RuntimeLog{}, time);
        external->account = 1;
        external->trading_day = 20261218;
        external->connection_epoch = 1;
        external->generation = 1;
        external->stable = external->orders_complete = external->trades_complete = external->positions_complete =
            external->funds_complete = true;
        external->position_count = 1;
        external->positions[0].instrument = 1;
        external->available = external->balance = 1000000;
        external->required_open_funds = 10000;
    }
    void advance() {
        time += 250'000'000;
        trading->advance(time);
    }
    void proof() {
        CHECK(session.request);
        external->request = session.request;
        external->cycle = session.cycle;
        external->ledger_revision = session.revision;
        external->captured_ns = ++time;
        trading->on_snapshot(*external, time);
    }
    void quote() {
        Book book;
        book.instrument = 1;
        book.received_ns = ++time;
        book.bid_count = book.ask_count = 1;
        book.bids[0] = {10000, 1};
        book.asks[0] = {10100, 1};
        trading->on_book(book, time);
    }
    void order(unsigned index, OrderState state, Quantity filled) {
        const auto &order = session.wire.orders.at(index);
        OrderUpdate update{order.request.key, state, 1, filled,
                           terminal(state) ? std::optional<Quantity>(1 - filled) : std::nullopt};
        ExecutionEvent event;
        event.channel = 201;
        event.kind = ExecutionEventKind::Order;
        event.order = order.request.key;
        event.update = update;
        trading->on_execution(event, ++time);
        if (terminal(state)) {
            external->orders[index] = update;
            external->order_count = index + 1;
        }
    }
    void fill(unsigned index) {
        const auto &order = session.wire.orders.at(index);
        TradeFill fill{{1, 1, 20261218, 1, external->trade_count + 1},
                       order.request.key,
                       1,
                       order.side,
                       order.open_close,
                       1,
                       order.request.limit_price};
        ExecutionEvent event;
        event.channel = 201;
        event.kind = ExecutionEventKind::Fill;
        event.order = order.request.key;
        event.fill = fill;
        trading->on_execution(event, ++time);
        external->trades[external->trade_count++] = fill;
        external->positions[0].long_today += order.side == Side::Buy ? 1 : -1;
    }
};
void complete_cycle(bool cancel_close = false) {
    Test test;
    // 构造时刻等于首次step时刻，不使用构造中重新取时导致无符号差值溢出。
    test.trading->advance(test.time);
    test.proof();
    test.quote();
    test.advance();
    CHECK(test.session.wire.orders.size() == 1);
    test.order(0, OrderState::Working, 0);
    test.advance();
    CHECK(test.session.wire.cancels == 1);
    test.order(0, OrderState::Canceled, 0);
    test.advance();
    test.proof();
    test.advance();
    CHECK(test.session.wire.orders.size() == 2);
    // 委托先报满成，独立成交后到；不可在缺成交期间按本地累计量放行平仓。
    test.order(1, OrderState::Filled, 1);
    test.advance();
    CHECK(test.session.wire.orders.size() == 2);
    test.fill(1);
    test.advance();
    test.proof();
    test.advance();
    CHECK(test.session.wire.orders.size() == 3);
    if (cancel_close) {
        test.order(2, OrderState::Canceled, 0);
        test.advance();
        test.proof();
        CHECK(!test.trading->status().complete);
        test.quote();
        test.advance();
        CHECK(test.session.wire.orders.size() == 4);
        CHECK(test.session.wire.orders[3].open_close == OpenClose::CloseToday);
        test.order(3, OrderState::Filled, 1);
        test.fill(3);
    } else {
        test.order(2, OrderState::Filled, 1);
        test.fill(2);
    }
    test.advance();
    test.proof();
    CHECK(test.trading->status().complete);
    CHECK(test.trading->status().fills == 2);
    CHECK(test.trading->status().verifications == (cancel_close ? 5U : 4U));
}
void three_leg_strategy_dispatch() {
    Observer observer;
    SessionStub session;
    ExecutionRouter router(1, observer);
    router.add(session.wire);
    router.bind(0, 201);
    RuntimeConfig config;
    config.mode = RunMode::PublicStrategy;
    config.open_threshold = 50;
    config.exit_threshold = -5;
    ComboSpec spec;
    spec.trading_day = 20261218;
    spec.clock_epoch = 1;
    spec.target = {1, 3, 3};
    for (std::size_t i = 0; i < 3; ++i) {
        InstrumentSpec instrument{static_cast<InstrumentId>(i + 1), 10, 1, i == 0 ? 300U : 100U, 1};
        config.instruments.push_back({instrument, "test", "CFFEX"});
        spec.contracts[i] = {instrument, static_cast<ContractKind>(i), 1, 20270319, i == 0 ? 0 : 40000, 1, 100000};
    }
    session.specification = spec;
    MonoNs now = 1'000'000'000;
    LiveTrading trading(config, session, router, {}, now);
    trading.advance(now);
    auto proof = std::make_unique<BrokerSnapshot>();
    proof->request = session.request;
    proof->cycle = session.cycle;
    proof->ledger_revision = session.revision;
    proof->account = 1;
    proof->connection_epoch = proof->generation = 1;
    proof->trading_day = 20261218;
    proof->captured_ns = now;
    proof->stable = proof->orders_complete = proof->trades_complete = proof->positions_complete =
        proof->funds_complete = true;
    proof->available = proof->balance = 1000000;
    proof->required_open_funds = 100000;
    proof->position_count = 3;
    for (std::size_t i = 0; i < 3; ++i)
        proof->positions[i].instrument = static_cast<InstrumentId>(i + 1);
    trading.on_snapshot(*proof, now);
    const std::array<PriceUnits, 3> bids{40040, 1100, 990};
    const std::array<PriceUnits, 3> asks{40050, 1110, 1000};
    for (std::size_t i = 0; i < 3; ++i) {
        Book quote;
        quote.instrument = static_cast<InstrumentId>(i + 1);
        quote.sequence = quote.clock_epoch = 1;
        quote.trading_day = 20261218;
        quote.received_ns = ++now;
        quote.feed = {FeedService::Level1, 101, 1, false, 500'000'000, true, false};
        quote.bid_count = quote.ask_count = 1;
        quote.bids[0] = {bids[i], 10};
        quote.asks[0] = {asks[i], 10};
        trading.on_book(quote, now);
    }
    CHECK(session.wire.orders.size() == 3);
    CHECK(session.wire.orders[0].side == Side::Buy);
    CHECK(session.wire.orders[1].side == Side::Sell);
    CHECK(session.wire.orders[2].side == Side::Buy);
    CHECK(session.wire.orders[1].request.quantity == 3);
}
void funding_and_existing_position() {
    Test funds;
    funds.advance();
    funds.external->available = 500;
    funds.proof();
    funds.quote();
    funds.advance();
    CHECK(funds.session.wire.orders.empty());
    Test old;
    old.advance();
    old.external->positions[0].long_today = 1;
    bool rejected = false;
    try {
        old.proof();
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    CHECK(rejected);
    CHECK(old.session.wire.orders.empty());
}
} // namespace
int main() {
    try {
        complete_cycle();
        complete_cycle(true);
        funding_and_existing_position();
        three_leg_strategy_dispatch();
        std::cout << "自动执行状态机替身检查通过\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
