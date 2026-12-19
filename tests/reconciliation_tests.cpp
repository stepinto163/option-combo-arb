#include "option_arb/application/combo_engine.hpp"
#include <deque>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace option_arb;
#define CHECK(expression)                                                                                              \
    do {                                                                                                               \
        if (!(expression)) {                                                                                           \
            throw std::runtime_error(std::string("检查失败: ") + #expression + " 行=" + std::to_string(__LINE__));     \
        }                                                                                                              \
    } while (false)

namespace {

ComboSpec specification() {
    ComboSpec spec;
    spec.trading_day = 20261123;
    spec.clock_epoch = 1;
    spec.target = {1, 3, 3};
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        spec.contracts[leg] = {{static_cast<InstrumentId>(101 + leg), 10, 1, leg == 0 ? 300U : 100U, 1},
                               static_cast<ContractKind>(leg),
                               1,
                               20261218,
                               leg == 0 ? 0 : 40000,
                               1,
                               100000};
    }
    return spec;
}

QuotePolicy quote_policy() {
    return {1000, 100, 1, 1000, MarketDataMode::OfflineSimulation, 0};
}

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
    static SubmitResult next(std::deque<SubmitResult> &queue) {
        if (queue.empty()) {
            return SubmitResult::AcceptedLocally;
        }
        const auto result = queue.front();
        queue.pop_front();
        return result;
    }
    SubmitResult submit(const OutboundOrder &order, const ActionContext &context) override {
        orders.push_back(order);
        contexts.push_back(context);
        if (during_submit) {
            during_submit();
        }
        if (throw_submit) {
            throw std::runtime_error("仿真提交异常");
        }
        return next(results);
    }
    SubmitResult cancel(OrderKey order, const ActionContext &) override {
        cancels.push_back(order);
        return next(cancel_results);
    }
    void verify(ComboState, const ActionContext &context) noexcept override {
        verifications.push_back(context);
    }
    void transition(ComboState state, const ActionContext &) noexcept override {
        states.push_back(state);
    }
    void alert(const char *message, const ActionContext &) noexcept override {
        alerts.emplace_back(message);
    }
};

BrokerSnapshot snapshot(const ComboEngine &engine, MonoNs now) {
    BrokerSnapshot result{};
    result.request = 1;
    result.connection_epoch = 10;
    result.account = 1;
    result.trading_day = 20261123;
    result.cycle = engine.cycle();
    result.ledger_revision = engine.revision();
    result.captured_ns = now;
    result.orders_complete = result.trades_complete = result.positions_complete = result.funds_complete =
        result.stable = true;
    result.available = result.balance = 1000000;
    result.position_count = 3;
    for (std::size_t i = 0; i < 3; ++i)
        result.positions[i].instrument = 101 + static_cast<InstrumentId>(i);
    return result;
}
auto verify(const BrokerSnapshot &actual, const ComboEngine &engine, MonoNs now) {
    const std::array<InstrumentId, 3> instruments{101, 102, 103};
    const auto expected = engine.positions();
    return AccountReconciler::verify(actual, engine.ledger(), instruments, expected, 1, 20261123, 10, engine.cycle(),
                                     engine.revision(), now);
}
void startup_and_independent_proof() {
    auto policy = execution_policy();
    policy.acknowledgement = SimulationChoice::BrokerReconciled;
    TestPort port;
    ComboEngine engine(specification(), quote_policy(), policy, 1, 10, port);
    engine.on_risk(true, 1);
    engine.on_book(book(0, 40040, 40050), 1);
    engine.on_book(book(1, 1100, 1110), 1);
    engine.on_book(book(2, 990, 1000), 1);
    CHECK(port.orders.empty());
    CHECK(engine.on_verification({}, 1) == Result::Blocked);
    auto actual = std::make_unique<BrokerSnapshot>(snapshot(engine, 2));
    // 对冲净0不能掩盖历史双向持仓；冻结/在途或缺失任何一类查询都不能放行。
    actual->positions[0].long_today = actual->positions[0].short_today = 1;
    CHECK(!verify(*actual, engine, 2));
    actual->positions[0].long_today = actual->positions[0].short_today = 0;
    actual->positions[0].frozen = 1;
    CHECK(!verify(*actual, engine, 2));
    actual->positions[0].frozen = 0;
    actual->active_orders = 1;
    CHECK(!verify(*actual, engine, 2));
    actual->active_orders = 0;
    actual->funds_complete = false;
    CHECK(!verify(*actual, engine, 2));
    actual->funds_complete = true;
    actual->connection_epoch = 11;
    CHECK(!verify(*actual, engine, 2));
    actual->connection_epoch = 10;
    CHECK(!verify(*actual, engine, 3'000'000'003ULL));
    auto proof = verify(*actual, engine, 2);
    CHECK(proof);
    CHECK(engine.on_broker_verification(*proof, 2) == Result::Applied);
    engine.evaluate_open(3);
    CHECK(port.orders.size() == 3);
    // 明确构造外部成交与终态；资金/持仓结果独立给出，不能仅拷贝本地净仓自证。
    const std::array<Quantity, 3> quantities{1, 3, 3};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto &order = port.orders[i];
        TradeFill fill{{1, 1, 20261123, 1, i + 1}, order.request.key, order.instrument,         order.side,
                       order.open_close,           quantities[i],     order.request.limit_price};
        CHECK(engine.on_fill(fill, 4) == Result::Applied);
        OrderUpdate update{order.request.key, OrderState::Filled, quantities[i], quantities[i], 0};
        auto changed = engine.on_update(update, 4);
        CHECK(changed == Result::Applied || changed == Result::Duplicate);
        actual->trades[i] = fill;
        actual->orders[i] = update;
    }
    CHECK(engine.state() == ComboState::VerifyingOpen);
    actual->cycle = engine.cycle();
    actual->ledger_revision = engine.revision();
    actual->captured_ns = 5;
    actual->order_count = actual->trade_count = 3;
    actual->positions[0].long_today = 1;
    actual->positions[1].short_today = 3;
    actual->positions[2].long_today = 3;
    CHECK(verify(*actual, engine, 5));
    actual->trades[1].price += 1;
    CHECK(!verify(*actual, engine, 5));
    actual->trades[1].price -= 1;
    actual->orders[1].cumulative_fill = 2;
    CHECK(!verify(*actual, engine, 5));
    actual->orders[1].cumulative_fill = 3;
    actual->ledger_revision--;
    CHECK(!verify(*actual, engine, 5));
    actual->ledger_revision++;
    proof = verify(*actual, engine, 5);
    CHECK(proof);
    CHECK(engine.on_broker_verification(*proof, 5) == Result::Applied);
    CHECK(engine.state() == ComboState::Holding);
}
} // namespace
int main() {
    try {
        startup_and_independent_proof();
        std::cout << "真实对账门禁与三腿证明契约通过（本地替身）\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
