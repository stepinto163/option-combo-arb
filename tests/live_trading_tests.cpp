#include "option_arb/runtime/live_trading.hpp"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace option_arb;
using namespace option_arb::runtime;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x))                                                                                                      \
            throw std::runtime_error(std::to_string(__LINE__) + ": " + #x);                                            \
    } while (false)
namespace {
struct Observer : TradingPort {
    SubmitResult submit(const OutboundOrder &, const ActionContext &) override { return SubmitResult::NotSent; }
    SubmitResult cancel(OrderKey, const ActionContext &) override { return SubmitResult::NotSent; }
    void verify(ComboState, const ActionContext &) noexcept override {}
    void transition(ComboState, const ActionContext &) noexcept override {}
    void alert(const char *, const ActionContext &) noexcept override {}
};
struct Wire : ExecutionChannel {
    std::vector<OutboundOrder> orders;
    unsigned cancels{};
    ChannelId id() const noexcept override { return 201; }
    std::uint32_t account() const noexcept override { return 1; }
    bool ready() const noexcept override { return true; }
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
    std::optional<ComboSpec> combo_spec() override { return specification; }
    std::uint64_t request{}, cycle{}, revision{};
    void start() override {}
    void poll(EventSink &) override {}
    bool initialized() const override { return true; }
    std::uint32_t trading_day() const override { return 20261218; }
    ExecutionChannel *execution() override { return &wire; }
    void stop() override {}
    bool request_snapshot(std::uint64_t r, std::uint64_t c, std::uint64_t v) override {
        request = r;
        cycle = c;
        revision = v;
        return true;
    }
    std::uint64_t account_generation() const override { return 1; }
    std::optional<PriceUnits> bounded_price(InstrumentId, PriceUnits value) override { return value; }
};
struct Test {
    Observer observer;
    SessionStub session;
    ExecutionRouter router{1, observer};
    MonoNs time{1'000'000'000};
    std::unique_ptr<LiveTrading> trading;
    std::unique_ptr<BrokerSnapshot> external = std::make_unique<BrokerSnapshot>();
    explicit Test(MonoNs started = 1'000'000'000ULL, bool terminal_control = false) : time(started) {
        RuntimeConfig config;
        config.mode = RunMode::PublicExecution;
        config.trading_seconds = 300;
        config.terminal_control = terminal_control;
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
    CHECK(trading.control({10, 1, trading.management_snapshot().cycle, ControlAction::Pause, now + 1000}, now).result ==
          ControlResult::Completed);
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
    CHECK(session.wire.orders.empty());
    CHECK(
        trading.control({11, 1, trading.management_snapshot().cycle, ControlAction::Resume, now + 1000}, now).result ==
        ControlResult::Completed);
    for (std::size_t i = 0; i < 3; ++i) {
        Book quote;
        quote.instrument = static_cast<InstrumentId>(i + 1);
        quote.sequence = 2;
        quote.clock_epoch = 1;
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
// 人工管理不绕过成交身份与对账。撤单成功后仍可能有成交，退出须等外部证明。
ControlReply command(Test &test, ControlAction action, std::uint64_t id) {
    return test.trading->control({id, 1, 1, action, test.time + 1'000'000'000ULL}, test.time);
}
void manual_controls() {
    Test test;
    test.advance();
    test.proof();
    CHECK(command(test, ControlAction::Pause, 1).result == ControlResult::Completed);
    test.quote();
    test.advance();
    CHECK(test.session.wire.orders.empty());
    CHECK(test.trading->management_snapshot().paused);
    test.proof();
    CHECK(command(test, ControlAction::Resume, 2).result == ControlResult::Completed);
    test.advance();
    CHECK(test.session.wire.orders.size() == 1);
    CHECK(command(test, ControlAction::Cancel, 3).result == ControlResult::Executing);
    CHECK(test.session.wire.cancels == 1);
    CHECK(!test.trading->control_progress());
    CHECK(command(test, ControlAction::Cancel, 4).message == ControlMessage::Busy);
    CHECK(test.session.wire.cancels == 1);
    // 撤单期间全部成交：终态中缺独立成交时不可报告完成。
    test.order(0, OrderState::Filled, 1);
    CHECK(!test.trading->control_progress());
    test.fill(0);
    CHECK(test.trading->control_progress()->message == ControlMessage::OrdersTerminal);
    CHECK(test.trading->management_snapshot().positions[0] == 1);
    CHECK(command(test, ControlAction::Exit, 5).result == ControlResult::Executing);
    CHECK(!test.trading->control_progress());
    test.advance();
    test.proof();
    test.advance();
    CHECK(test.session.wire.orders.size() == 2);
    test.order(1, OrderState::Filled, 1);
    test.fill(1);
    CHECK(test.trading->management_snapshot().positions == Quantities{});
    CHECK(!test.trading->control_progress());
    test.advance();
    test.proof();
    CHECK(test.trading->control_progress()->message == ControlMessage::FlatVerified);
    CHECK(test.trading->status().complete);
    Test stale;
    stale.advance();
    stale.proof();
    CHECK(stale.trading->control({6, 1, 2, ControlAction::Exit, stale.time + 100}, stale.time).message ==
          ControlMessage::StaleCycle);
    CHECK(stale.trading->control({7, 1, 1, ControlAction::Exit, stale.time - 1}, stale.time).message ==
          ControlMessage::Expired);
    CHECK(stale.session.wire.orders.empty());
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
// 人工测试分阶段推进；不能用自动撤单和自动平仓冒充远程按钮生效。
void terminal_controls() {
    Test test(1'000'000'000ULL, true);
    test.advance();
    test.proof();
    test.quote();
    test.advance();
    CHECK(test.session.wire.orders.empty());
    test.proof(); // 回答暂停阶段已发出的独立查询，不制造悬挂的旧版本快照。
    command(test, ControlAction::Resume, 301);
    test.advance();
    CHECK(test.session.wire.orders.size() == 1);
    test.order(0, OrderState::Working, 0);
    test.advance();
    CHECK(test.session.wire.cancels == 0);
    command(test, ControlAction::Cancel, 302);
    CHECK(test.session.wire.cancels == 1);
    test.order(0, OrderState::Canceled, 0);
    test.advance();
    test.proof();
    CHECK(test.trading->control_progress()->result == ControlResult::Completed);
    test.quote();
    test.advance();
    CHECK(test.session.wire.orders.size() == 1);
    test.proof();
    command(test, ControlAction::Resume, 303);
    test.advance();
    CHECK(test.session.wire.orders.size() == 2);
    test.order(1, OrderState::Filled, 1);
    test.fill(1);
    test.advance();
    test.proof();
    test.advance();
    CHECK(test.session.wire.orders.size() == 2);
    test.proof();
    command(test, ControlAction::Exit, 304);
    test.quote();
    test.advance();
    CHECK(test.session.wire.orders.size() == 3);
    test.order(2, OrderState::Filled, 1);
    test.fill(2);
    test.advance();
    test.proof();
    CHECK(test.trading->status().complete);
    CHECK(test.trading->control_progress()->message == ControlMessage::FlatVerified);
}
// 观察模式不因挂单时长自动撤单；柜台之后送来的成交仍正常记账。
void terminal_observation_keeps_working_order() {
    Test test(1'000'000'000ULL, true);
    test.advance();
    test.proof();
    test.quote();
    command(test, ControlAction::Resume, 501);
    test.advance();
    test.order(0, OrderState::Working, 0);
    command(test, ControlAction::Pause, 502);
    test.time += 31'000'000'000ULL;
    test.quote();
    test.advance();
    CHECK(test.session.wire.cancels == 0 && test.session.wire.orders.size() == 1);
    test.order(0, OrderState::Filled, 1);
    test.fill(0);
    test.advance();
    test.proof();
    CHECK(test.trading->management_snapshot().positions[0] == 1);
    CHECK(test.trading->management_snapshot().paused);
    CHECK(test.session.wire.orders.size() == 1);
    command(test, ControlAction::Exit, 503);
    test.quote();
    test.advance();
    CHECK(test.session.wire.orders.size() == 2);
    test.order(1, OrderState::Filled, 1);
    test.fill(1);
    test.advance();
    test.proof();
    CHECK(test.trading->status().complete);
}

// 超时撤单必须另起等待时钟，否则下一次推进立即误报超时。
void terminal_timeout_cancel(bool total_timeout = false) {
    Test test(1'000'000'000ULL, true);
    test.advance();
    test.proof();
    test.quote();
    command(test, ControlAction::Resume, 401);
    test.advance();
    test.order(0, OrderState::Working, 0);
    test.time += total_timeout ? 301'000'000'000ULL : 31'000'000'000ULL;
    test.quote();
    test.advance();
    CHECK(test.session.wire.cancels == 1);
    test.advance();
    CHECK(test.session.wire.cancels == 1);
    test.order(0, OrderState::Canceled, 0);
    test.advance();
    test.proof();
    CHECK(test.trading->status().complete);
}
// GUI集成测试专用：真实管理桥和LiveTrading，柜台为内存替身，不连接外部服务。
int management_harness(const std::filesystem::path &directory) {
    Test test(now_ns());
    test.trading->advance(test.time);
    test.proof();
    command(test, ControlAction::Pause, 100);
    ManagementBridge bridge(directory, 123456789012345678ULL, "test-harness-no-broker");
    const auto deadline = now_ns() + 120'000'000'000ULL;
    std::uint64_t answered = test.session.request;
    unsigned canceled = 0;
    while (now_ns() < deadline) {
        test.time = now_ns();
        while (auto action = bridge.next())
            bridge.reply(test.trading->control(*action, test.time));
        if (test.session.wire.cancels != canceled) {
            canceled = test.session.wire.cancels;
            test.order(static_cast<unsigned>(test.session.wire.orders.size() - 1), OrderState::Canceled, 0);
        }
        test.quote();
        test.trading->advance(test.time);
        if (test.session.request != answered) {
            answered = test.session.request;
            test.proof();
        }
        if (auto reply = test.trading->control_progress())
            bridge.reply(*reply);
        bridge.publish(test.trading->management_snapshot());
        if (test.trading->status().complete)
            return 0;
        if (bridge.failed())
            throw std::runtime_error("管理桥测试失败");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    throw std::runtime_error("管理桥测试超时");
}
} // namespace
int main(int argc, char **argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--management-harness")
            return management_harness(argv[2]);
        complete_cycle();
        complete_cycle(true);
        funding_and_existing_position();
        manual_controls();
        terminal_controls();
        terminal_observation_keeps_working_order();
        terminal_timeout_cancel();
        terminal_timeout_cancel(true);
        three_leg_strategy_dispatch();
        std::cout << "自动执行状态机替身检查通过\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
