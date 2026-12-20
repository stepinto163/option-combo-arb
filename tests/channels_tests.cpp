#include "option_arb/application/channels.hpp"
#include "option_arb/domain/product_family.hpp"
#include "option_arb/simulation/portfolio_simulation.hpp"
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace option_arb;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x))                                                                                                      \
            throw std::runtime_error(#x);                                                                              \
    } while (false)
namespace {
struct Observer final : TradingPort {
    SubmitResult submit(const OutboundOrder &, const ActionContext &) override {
        throw std::logic_error("不能经观察端口下单");
    }
    SubmitResult cancel(OrderKey, const ActionContext &) override {
        throw std::logic_error("不能经观察端口撤单");
    }
    void verify(ComboState, const ActionContext &) noexcept override {}
    void transition(ComboState, const ActionContext &) noexcept override {}
    void alert(const char *, const ActionContext &) noexcept override {}
};
struct Channel final : ExecutionChannel {
    ChannelId identity;
    std::vector<OutboundOrder> orders;
    std::vector<OrderKey> cancels;
    SubmitResult result{SubmitResult::AcceptedLocally};
    explicit Channel(ChannelId id) : identity(id) {}
    ChannelId id() const noexcept override {
        return identity;
    }
    std::uint32_t account() const noexcept override {
        return 1;
    }
    bool ready() const noexcept override {
        return true;
    }
    SubmitResult submit(const OutboundOrder &order) override {
        orders.push_back(order);
        return result;
    }
    SubmitResult cancel(OrderKey key) override {
        cancels.push_back(key);
        return SubmitResult::AcceptedLocally;
    }
};
void product_engine_path() {
    for (const auto id : {ProductFamilyId::IF_IO, ProductFamilyId::IH_HO, ProductFamilyId::IM_MO}) {
        auto config = synthetic_portfolio_v1().candidates[0];
        const auto &family = product_family(id);
        config.spec.contracts[0].spec.multiplier = family.future_multiplier;
        config.spec.contracts[1].strike = config.spec.contracts[2].strike = 40000;
        std::array<ListedContract, 3> listed{{{config.spec.contracts[0], family.future_product, family.exchange},
                                              {config.spec.contracts[1], family.option_product, family.exchange},
                                              {config.spec.contracts[2], family.option_product, family.exchange}}};
        config.spec = make_combo(id, listed, 20261120, 1);
        Observer observer;
        Channel first(1), second(2);
        ExecutionRouter router(1, observer);
        router.add(first);
        router.add(second);
        router.bind(0, id == ProductFamilyId::IM_MO ? 2 : 1);
        ComboEngine engine(config.spec, config.quotes, config.execution, 1, 10, router);
        engine.on_risk(true, 1'000'000);
        const Prices bids{39998, 2000, 998};
        const Prices asks{40000, 2002, 1000};
        for (std::size_t leg = 0; leg < 3; ++leg) {
            Book book{};
            book.instrument = config.spec.contracts[leg].spec.instrument;
            book.sequence = 1;
            book.clock_epoch = 1;
            book.received_ns = book.exchange_ns = 1'000'000;
            book.resolution_ns = 1;
            book.trading_day = 20261120;
            book.continuous = true;
            book.bid_count = book.ask_count = 1;
            book.bids[0] = {bids[leg], 10};
            book.asks[0] = {asks[leg], 10};
            CHECK(engine.on_book(book, 1'000'000) == Result::Applied);
        }
        const auto &orders = id == ProductFamilyId::IM_MO ? second.orders : first.orders;
        CHECK(orders.size() == 3);
        CHECK(orders[0].request.quantity == 1);
        CHECK(orders[1].request.quantity == (id == ProductFamilyId::IM_MO ? 2 : 3));
        CHECK(orders[2].request.quantity == orders[1].request.quantity);
        CHECK(engine.state() == ComboState::Opening);
        bool rejected = false;
        listed[2].contract.expiry++;
        try {
            (void)make_combo(id, listed, 20261120, 1);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        CHECK(rejected);
        listed[2].contract.expiry--;
        listed[2].product = "WRONG";
        rejected = false;
        try {
            (void)make_combo(id, listed, 20261120, 1);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        CHECK(rejected);
    }
}
void routing() {
    Observer observer;
    Channel first(1), second(2);
    ExecutionRouter router(1, observer);
    router.add(first);
    router.add(second);
    router.bind(0, 1);
    ActionContext context{};
    OutboundOrder order{{{1, 10, 1}, 1, 100, 1}, 1, Side::Buy, OpenClose::Open};
    CHECK(router.submit(order, context) == SubmitResult::AcceptedLocally);
    router.bind(0, 2);
    CHECK(router.cancel(order.request.key, context) == SubmitResult::AcceptedLocally);
    CHECK(first.cancels.size() == 1 && second.cancels.empty());
    CHECK(router.accepts(1, order.request.key) && !router.accepts(2, order.request.key));
    CHECK(router.submit(order, context) == SubmitResult::NotSent);
    order.request.key.reference++;
    second.result = SubmitResult::OutcomeUnknown;
    CHECK(router.submit(order, context) == SubmitResult::OutcomeUnknown);
    router.bind(0, 1);
    order.request.key.reference++;
    CHECK(router.submit(order, context) == SubmitResult::NotSent);
    CHECK(first.orders.size() == 1 && second.orders.size() == 1 && router.halted());
}
void market_sources() {
    auto mux = std::make_unique<MarketDataMux>();
    auto invalid = mux->select(1, {11, 1}, 20261120, 1, 1);
    CHECK(!invalid.continuous);
    Book book{};
    book.instrument = 1;
    book.sequence = 1;
    book.clock_epoch = 1;
    book.trading_day = 20261120;
    book.exchange_ns = 500;
    book.received_ns = 10;
    book.feed = {FeedService::Level2, 11, 1, true, 500'000'000, true, false};
    book.bid_count = book.ask_count = 1;
    book.continuous = true;
    CHECK(mux->accept(book).has_value());
    CHECK(!mux->accept(book));
    invalid = mux->select(1, {12, 2}, 20261120, 1, 1000);
    CHECK(invalid.exchange_ns == 500 && invalid.sequence == 3);
    book.sequence++;
    CHECK(!mux->accept(book));
    book.sequence = 1;
    book.feed.source_id = 12;
    book.feed.session_id = 2;
    book.received_ns = 1001;
    CHECK(mux->accept(book)->sequence == 4);
    book.sequence++;
    book.feed.loss_detected = true;
    book.exchange_ns = 0;
    const auto lost = mux->accept(book);
    CHECK(lost && !lost->continuous && lost->bid_count == 0 && lost->exchange_ns == 500);
}
} // namespace
int main() {
    try {
        // 显式登记执行项，使覆盖矩阵能核对函数确实参与本次测试。
        struct TestCase {
            const char *name;
            void (*run)();
        };
        const TestCase cases[] = {
            {"product_engine_path", product_engine_path},
            {"routing", routing},
            {"market_sources", market_sources},
        };
        for (const auto &test : cases) {
            test.run();
            std::cout << "PASS " << test.name << "\n";
        }
        std::cout << "PASS 三品种行情到三腿下单、双通道绑定、未知结果停开、来源隔离与失效\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
