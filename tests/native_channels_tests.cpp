#include "option_arb/adapters/ctp/execution_channel.hpp"
#include "option_arb/adapters/ctp/ctp_gateway.hpp"
#include "option_arb/adapters/yd/execution_channel.hpp"
#include "option_arb/domain/order_ledger.hpp"
#include "option_arb/adapters/ctp/market_channel.hpp"
#include "option_arb/adapters/yd/market_channel.hpp"
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
using namespace option_arb;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x))                                                                                                      \
            throw std::runtime_error(#x);                                                                              \
    } while (false)
namespace {
template <std::size_t N> void set(char (&target)[N], const char *value) {
    std::strncpy(target, value, N - 1);
}
struct CtpWire final : ctp::OrderTransport {
    CThostFtdcInputOrderField input{};
    CThostFtdcInputOrderActionField action{};
    int result{};
    int insert(CThostFtdcInputOrderField &order, int) override {
        input = order;
        return result;
    }
    int cancel(CThostFtdcInputOrderActionField &order, int) override {
        action = order;
        return result;
    }
};
struct YdWire final : yd::OrderTransport {
    YDInputOrder input{};
    YDCancelOrder action{};
    bool insert(YDInputOrder &order, const YDInstrument *) override {
        input = order;
        return true;
    }
    bool cancel(YDCancelOrder &order, const YDExchange *) override {
        action = order;
        return true;
    }
};
struct CtpMarketWire final : ctp::MarketTransport {
    std::string symbol;
    int subscribe(std::string_view value) override {
        symbol = value;
        return 0;
    }
};
struct YdMarketWire final : yd::MarketTransport {
    int reference{};
    bool subscribe(const YDInstrument &value) override {
        reference = value.InstrumentRef;
        return true;
    }
};
void market_interfaces() {
    CtpMarketWire ctp_wire;
    ctp::MarketAdapter ctp_market({10, 1}, 1, 20261120, ctp_wire);
    ctp_market.add_instrument({"IM2612", "IM", {1, 10, 2, 200, 1}, ContractKind::Future, 20261218, 0});
    MarketDataChannel &port = ctp_market;
    CHECK(port.subscribe(1) && ctp_wire.symbol == "IM2612");
    CThostFtdcDepthMarketDataField quote{};
    set(quote.InstrumentID, "IM2612");
    set(quote.ExchangeID, "CFFEX");
    set(quote.TradingDay, "20261120");
    set(quote.ActionDay, "20261120");
    set(quote.UpdateTime, "09:30:00");
    quote.UpperLimitPrice = 8800;
    quote.LowerLimitPrice = 7200;
    quote.BidPrice1 = 8000;
    quote.AskPrice1 = 8000.2;
    quote.BidVolume1 = quote.AskVolume1 = 2;
    auto book = ctp_market.on_quote(quote, 100);
    CHECK(book && book->bids[0].price == 80000 && book->feed.source_id == 10);
    const auto timestamp = book->exchange_ns;
    quote.BidVolume1 = 0;
    book = ctp_market.on_quote(quote, 101);
    CHECK(book && book->feed.loss_detected && book->exchange_ns == timestamp && book->bid_count == 0);
    YdMarketWire yd_wire;
    yd::MarketAdapter yd_market({20, 1}, 1, yd_wire);
    YDInstrument instrument{};
    instrument.InstrumentRef = 7;
    instrument.Tick = 10;
    yd_market.add_instrument({2, 10, 100, 5, 1}, instrument);
    MarketDataChannel &other_port = yd_market;
    CHECK(other_port.subscribe(2) && yd_wire.reference == 7);
    YDMarketData yd_quote{};
    yd_quote.InstrumentRef = 7;
    yd_quote.TradingDay = 20261120;
    yd_quote.BidPrice = 80000;
    yd_quote.AskPrice = 80010;
    yd_quote.BidVolume = 1;
    yd_quote.AskVolume = 1;
    book = yd_market.on_quote(yd_quote, 102);
    CHECK(book && book->instrument == 2 && book->feed.source_id == 20);
    CHECK(book->feed.service == FeedService::Level1 && book->sequence == 1);
    yd_quote.BidPrice = 0;
    CHECK(yd_market.on_quote(yd_quote, 103)->bid_count == 0);
}
void ctp_callbacks() {
    CtpWire wire;
    ctp::ExecutionAdapter channel({1, 1, 10, "9999", "tester", "tester"}, wire);
    channel.add_instrument({1, 10, 2, 200, 1}, "IM2612", "CFFEX");
    channel.activate(3, 5, 20, 20261120);
    OutboundOrder request{{{1, 10, 1}, 1, 80000, 1}, 1, Side::Buy, OpenClose::Open};
    OrderLedger ledger;
    CHECK(ledger.add_intent({1, 1, 1, 1, Side::Buy, OpenClose::Open, 1}) == Result::Applied);
    CHECK(ledger.reserve(request.request) == Result::Applied);
    CHECK(ledger.submit_result(request.request.key, channel.submit(request)) == Result::Applied);
    CHECK(wire.input.LimitPrice == 8000 && wire.input.VolumeTotalOriginal == 1);
    CHECK(std::string(wire.input.OrderRef) == "21");
    CHECK(channel.cancel(request.request.key) == SubmitResult::AcceptedLocally);
    CHECK(wire.action.FrontID == 3 && wire.action.SessionID == 5);
    auto queue = std::make_unique<ctp::Queue>();
    ctp::TraderCallbacks callbacks(*queue);
    callbacks.OnFrontConnected();
    queue->pop();
    CThostFtdcRspInfoField error{};
    error.ErrorID = 26;
    callbacks.OnRspOrderAction(&wire.action, &error, 2, true);
    auto cancel_event = queue->pop();
    CHECK(cancel_event.has_value());
    CHECK(channel.consume(*cancel_event)->kind == ExecutionEventKind::CancelRejected);
    cancel_event->epoch++;
    CHECK(!channel.consume(*cancel_event));
    CThostFtdcOrderField order{};
    set(order.BrokerID, "9999");
    set(order.InvestorID, "tester");
    set(order.InstrumentID, "IM2612");
    set(order.ExchangeID, "CFFEX");
    set(order.OrderRef, "21");
    set(order.OrderSysID, "100");
    set(order.TradingDay, "20261120");
    order.FrontID = 3;
    order.SessionID = 5;
    order.Direction = THOST_FTDC_D_Buy;
    order.CombOffsetFlag[0] = THOST_FTDC_OF_Open;
    order.VolumeTotalOriginal = 1;
    order.OrderStatus = THOST_FTDC_OST_Canceled;
    order.VolumeTraded = 1;
    auto event = channel.on_order(order);
    CHECK(event && event->update.terminal_unfilled == 0);
    CHECK(ledger.update(event->update) == Result::Applied);
    CHECK(ledger.order(request.request.key)->filled == 0);
    CHECK(ledger.gate() == Gate::Recovering);
    CThostFtdcTradeField trade{};
    set(trade.BrokerID, "9999");
    set(trade.InvestorID, "tester");
    set(trade.InstrumentID, "IM2612");
    set(trade.ExchangeID, "CFFEX");
    set(trade.OrderRef, "21");
    set(trade.OrderSysID, "100");
    set(trade.TradeID, "99");
    set(trade.TradingDay, "20261120");
    trade.Direction = THOST_FTDC_D_Buy;
    trade.OffsetFlag = THOST_FTDC_OF_Open;
    trade.Volume = 1;
    trade.Price = 7999.8;
    event = channel.on_trade(trade);
    CHECK(event && event->kind == ExecutionEventKind::Fill);
    CHECK(ledger.fill(event->fill) == Result::Applied);
    CHECK(ledger.fill(event->fill) == Result::Duplicate);
    CHECK(ledger.order(request.request.key)->filled == 1);
    CHECK(ledger.gate() == Gate::Trading);
    order.SessionID = 999;
    CHECK(!channel.on_order(order));
    set(trade.TradeID, "not-numeric");
    CHECK(channel.on_trade(trade)->kind == ExecutionEventKind::Fault);
    CHECK(!channel.ready());
}
void yd_callbacks() {
    YdWire wire;
    YDExchange exchange{};
    set(exchange.ExchangeID, "SHFE");
    YDInstrument instrument{};
    instrument.InstrumentRef = 101;
    instrument.ExchangeRef = 2;
    instrument.Tick = 10;
    instrument.Multiple = 5;
    instrument.m_pExchange = &exchange;
    yd::ExecutionAdapter channel(2, 1, 10, wire);
    channel.add_instrument({1, 10, 100, 5, 1}, instrument);
    channel.activate(0, 20, 0, 20261120, 77);
    CHECK(channel.ready());
    channel.activate(5, 20, 1, 20261120, 77);
    OutboundOrder request{{{1, 10, 1}, 1, 800000, 1}, 1, Side::Buy, OpenClose::Open};
    CHECK(channel.submit(request) == SubmitResult::AcceptedLocally);
    CHECK(wire.input.Price == 80000 && wire.input.OrderRef == 21 && wire.input.UserRef == 77);
    YDTrade trade{};
    trade.AccountRef = 1;
    trade.InstrumentRef = 101;
    trade.OrderRef = 21;
    trade.UserRef = 77;
    trade.Direction = YD_D_Buy;
    trade.OffsetFlag = YD_OF_Open;
    trade.Price = 80000;
    trade.Volume = 1;
    trade.TradeID = 99;
    trade.OrderSysID = 100;
    auto fill = channel.on_trade(trade);
    CHECK(fill && fill->kind == ExecutionEventKind::Fill && fill->fill.key.reference == 99);
    CHECK(channel.cancel(request.request.key) == SubmitResult::AcceptedLocally);
    CHECK(wire.action.OrderSysID == 100);
    YDOrder order{};
    order.OrderRef = 21;
    order.SessionID = 5;
    order.UserRef = 77;
    order.OrderSysID = 100;
    order.OrderVolume = 1;
    order.TradeVolume = 1;
    order.Direction = YD_D_Buy;
    order.OffsetFlag = YD_OF_Open;
    order.OrderStatus = YD_OS_AllTraded;
    const auto complete = channel.on_order(order, 101, 1);
    CHECK(complete && complete->update.state == OrderState::Filled);
    order.SessionID++;
    CHECK(!channel.on_order(order, 101, 1));
    YDMarketData quote{};
    quote.TradingDay = 20261120;
    quote.BidPrice = 80000;
    quote.AskPrice = 80010;
    quote.BidVolume = 1;
    quote.AskVolume = 2;
    const auto book = yd::market_book(quote, {1, 10, 100, 5, 1}, {2, 1}, 1, 1, 100);
    CHECK(book.bid_count == 1 && book.ask_count == 1 && book.feed.service == FeedService::Level1);
    CHECK(!book.continuous);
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
            {"market_interfaces", market_interfaces},
            {"ctp_callbacks", ctp_callbacks},
            {"yd_callbacks", yd_callbacks},
        };
        for (const auto &test : cases) {
            test.run();
            std::cout << "PASS " << test.name << "\n";
        }
        std::cout << "PASS CTP/YD协议映射、撤单竞态、先成交后订单、重复成交与会话隔离\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
