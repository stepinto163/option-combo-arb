#pragma once

#include "option_arb/infrastructure/gateway.hpp"
#include "option_arb/domain/pricing.hpp"
#include <ThostFtdcMdApi.h>
#include <ThostFtdcTraderApi.h>
#include <atomic>
#include <algorithm>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace option_arb::ctp {

enum class Channel { Market, Trader };
enum class EventKind {
    Connected, Disconnected, Authenticated, Login, Error, Instruments,
    Orders, Trades, Positions, Funds, Subscription, Quote, LiveOrder, LiveTrade, InsertResponse, CancelResponse
};

using Payload = std::variant<std::monostate, CThostFtdcRspUserLoginField,
    CThostFtdcInstrumentField, CThostFtdcOrderField, CThostFtdcTradeField,
    CThostFtdcInvestorPositionField, CThostFtdcTradingAccountField,
    CThostFtdcSpecificInstrumentField, CThostFtdcDepthMarketDataField,
    CThostFtdcInputOrderField, CThostFtdcInputOrderActionField, CThostFtdcOrderActionField>;

struct Event {
    Channel channel{};
    EventKind kind{};
    std::uint64_t epoch{};
    MonoNs received_ns{};
    int request_id{};
    int error{};
    bool last{};
    Payload payload;
};

using Queue = CallbackQueue<Event, 256>;
MonoNs monotonic_now();

// 不保留SDK的临时指针；所有数据在回调返回前复制到定容队列。
class CallbackSink {
public:
    CallbackSink(Channel channel, Queue& queue) : channel_(channel), queue_(queue) {}
protected:
    void connected();
    void disconnected(int reason);
    template<class T>
    void response(EventKind kind, const T* row, const CThostFtdcRspInfoField* info, int request, bool last) {
        Event event{channel_, kind, epoch_.load(), monotonic_now(), request, info ? info->ErrorID : 0, last, {}};
        if (row) {
            event.payload = *row;
        }
        queue_.push(event);
    }
    void signal(EventKind kind, const CThostFtdcRspInfoField* info, int request, bool last);
private:
    Channel channel_;
    Queue& queue_;
    std::atomic<std::uint64_t> epoch_{};
};

class TraderCallbacks final : public CThostFtdcTraderSpi, private CallbackSink {
public:
    explicit TraderCallbacks(Queue& queue) : CallbackSink(Channel::Trader, queue) {}
    void OnFrontConnected() override;
    void OnFrontDisconnected(int reason) override;
    void OnRspAuthenticate(CThostFtdcRspAuthenticateField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnRspUserLogin(CThostFtdcRspUserLoginField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnRspError(CThostFtdcRspInfoField*, int, bool) override;
    void OnRspQryInstrument(CThostFtdcInstrumentField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnRspQryOrder(CThostFtdcOrderField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnRspQryTrade(CThostFtdcTradeField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnRspQryInvestorPosition(CThostFtdcInvestorPositionField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnRspQryTradingAccount(CThostFtdcTradingAccountField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnRspOrderInsert(CThostFtdcInputOrderField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnErrRtnOrderInsert(CThostFtdcInputOrderField*, CThostFtdcRspInfoField*) override;
    void OnRspOrderAction(CThostFtdcInputOrderActionField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnErrRtnOrderAction(CThostFtdcOrderActionField*, CThostFtdcRspInfoField*) override;
    void OnRtnOrder(CThostFtdcOrderField*) override;
    void OnRtnTrade(CThostFtdcTradeField*) override;
};

class MarketCallbacks final : public CThostFtdcMdSpi, private CallbackSink {
public:
    explicit MarketCallbacks(Queue& queue) : CallbackSink(Channel::Market, queue) {}
    void OnFrontConnected() override;
    void OnFrontDisconnected(int reason) override;
    void OnRspUserLogin(CThostFtdcRspUserLoginField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnRspError(CThostFtdcRspInfoField*, int, bool) override;
    void OnRspSubMarketData(CThostFtdcSpecificInstrumentField*, CThostFtdcRspInfoField*, int, bool) override;
    void OnRtnDepthMarketData(CThostFtdcDepthMarketDataField*) override;
};

template<std::size_t N>
std::string_view text(const char (&value)[N]) {
    for (std::size_t length = 0; length < N; ++length) {
        if (value[length] == '\0') {
            return {value, length};
        }
    }
    return {}; // 非终止的字段不能截断后匹配另一合约或身份。
}

template<std::size_t N>
void assign(char (&target)[N], std::string_view value) {
    if (value.size() >= N || value.find('\0') != std::string_view::npos) {
        throw std::invalid_argument("CTP字段超长或含空字符");
    }
    std::fill(std::begin(target), std::end(target), '\0');
    std::copy(value.begin(), value.end(), target);
}

std::optional<std::uint32_t> date(std::string_view value);
std::optional<PriceUnits> price(double value, std::uint32_t scale);

struct Instrument {
    std::string symbol;
    std::string product;
    InstrumentSpec spec;
    ContractKind kind{};
    std::uint32_t expiry{};
    PriceUnits strike{};
};

std::optional<Instrument> instrument(const CThostFtdcInstrumentField& row, InstrumentId id);
bool matching_combo(const std::array<Instrument, 3>& contracts);
// 只转换已确认的中金所日盘数据；不猜夜盘日期，不从毫秒字段推断实际精度。
// continuous保持false，直到后续生产会话状态接入；本探针不会将Book交给交易引擎。
std::optional<Book> book(const CThostFtdcDepthMarketDataField& row, const Instrument& instrument,
                         std::uint32_t trading_day, std::uint64_t epoch, std::uint64_t sequence, MonoNs received);

struct Config {
    std::string user;
    std::string password;
    std::string broker;
    std::string app_id;
    std::string auth_code;
    std::string trader_front;
    std::string market_front;
};
Config read_config(const std::string& path, bool use_backup = false);
bool query_scope_matches(const Payload& payload, const Config& config, std::uint32_t trading_day);

}
