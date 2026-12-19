#include "option_arb/adapters/ctp/ctp_gateway.hpp"
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <vector>

using namespace option_arb;
using namespace option_arb::ctp;
#define CHECK(expression) do { if (!(expression)) { throw std::runtime_error(std::string("检查失败: ") + #expression); } } while (false)

namespace {
CThostFtdcInstrumentField future() {
    CThostFtdcInstrumentField row{};
    assign(row.InstrumentID, "IF2612");
    assign(row.ProductID, "IF");
    assign(row.ExchangeID, "CFFEX");
    assign(row.ExpireDate, "20261218");
    row.ProductClass = THOST_FTDC_PC_Futures;
    row.PriceTick = 0.2;
    row.VolumeMultiple = 300;
    row.MinLimitOrderVolume = 1;
    row.IsTrading = 1;
    return row;
}

CThostFtdcDepthMarketDataField quote() {
    CThostFtdcDepthMarketDataField row{};
    assign(row.InstrumentID, "IF2612");
    assign(row.ExchangeID, "CFFEX");
    assign(row.TradingDay, "20261125");
    assign(row.ActionDay, "20261125");
    assign(row.UpdateTime, "09:30:00");
    row.UpdateMillisec = 500;
    row.BidPrice1 = 4000.0;
    row.AskPrice1 = 4000.2;
    row.BidVolume1 = 2;
    row.AskVolume1 = 3;
    row.LowerLimitPrice = 3000;
    row.UpperLimitPrice = 5000;
    return row;
}

void actual_sdk_callbacks_copy_and_epoch() {
    auto queue = std::make_unique<Queue>();
    MarketCallbacks callback(*queue);
    callback.OnFrontConnected();
    auto row = quote();
    callback.OnRtnDepthMarketData(&row);
    row.BidPrice1 = 1;
    const auto connected = queue->pop();
    CHECK(connected->kind == EventKind::Connected && connected->epoch == 1);
    const auto event = queue->pop();
    CHECK(event->kind == EventKind::Quote && event->epoch == 1);
    CHECK(event->channel == Channel::Market);
    CHECK(std::get<CThostFtdcDepthMarketDataField>(event->payload).BidPrice1 == 4000);
    CHECK(event->received_ns > 0);
    callback.OnFrontDisconnected(4097);
    callback.OnFrontConnected();
    CHECK(queue->pop()->error == 4097);
    CHECK(queue->pop()->epoch == 2);
}

void empty_last_error_and_trade_fields_survive() {
    auto queue = std::make_unique<Queue>();
    TraderCallbacks callback(*queue);
    callback.OnFrontConnected();
    queue->pop();
    CThostFtdcRspInfoField info{};
    callback.OnRspQryOrder(nullptr, &info, 42, true);
    auto event = queue->pop();
    CHECK(event->kind == EventKind::Orders && event->request_id == 42 && event->last);
    CHECK(event->payload.index() == 0 && event->error == 0);
    info.ErrorID = 7;
    callback.OnRspQryTrade(nullptr, &info, 43, true);
    CHECK(queue->pop()->error == 7);
    CThostFtdcTradeField trade{};
    assign(trade.TradeID, "0000123");
    assign(trade.OrderSysID, "  0000456");
    assign(trade.TradingDay, "20261125");
    assign(trade.ExchangeID, "CFFEX");
    trade.Direction = THOST_FTDC_D_Sell;
    trade.OffsetFlag = THOST_FTDC_OF_CloseYesterday;
    callback.OnRtnTrade(&trade);
    callback.OnRspQryTrade(&trade, nullptr, 44, false);
    const auto live = std::get<CThostFtdcTradeField>(queue->pop()->payload);
    const auto queried = std::get<CThostFtdcTradeField>(queue->pop()->payload);
    CHECK(text(live.TradeID) == text(queried.TradeID));
    CHECK(text(live.OrderSysID) == "  0000456");
    CHECK(live.Direction == THOST_FTDC_D_Sell && live.OffsetFlag == THOST_FTDC_OF_CloseYesterday);
    callback.OnRspAuthenticate(nullptr, nullptr, 1, true);
    CHECK(queue->pop()->error != 0);
}

void exact_identity_and_contract_metadata() {
    auto raw = future();
    const auto contract = instrument(raw, 1);
    CHECK(contract && contract->spec.multiplier == 300 && contract->spec.tick_size == 2000);
    CHECK(contract->expiry == 20261218);
    assign(raw.InstrumentID, "IO2612-C-4000");
    assign(raw.ProductID, "IO");
    raw.ProductClass = THOST_FTDC_PC_Options;
    raw.OptionsType = THOST_FTDC_CP_CallOptions;
    raw.StrikePrice = 4000;
    raw.VolumeMultiple = 100;
    const auto call = instrument(raw, 2);
    CHECK(call && call->kind == ContractKind::Call && call->strike == 40'000'000);
    raw.OptionsType = THOST_FTDC_CP_PutOptions;
    CHECK(instrument(raw, 2)->kind == ContractKind::Put);
    raw.OptionsType = 'x';
    CHECK(!instrument(raw, 2));
    raw = future();
    std::fill(std::begin(raw.InstrumentID), std::end(raw.InstrumentID), 'a');
    CHECK(!instrument(raw, 1));
    char small[3]{};
    bool rejected{};
    try { assign(small, "abc"); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
}

void mismatched_combo_is_rejected() {
    const auto future_contract = *instrument(future(), 1);
    auto raw = future();
    raw.ProductClass = THOST_FTDC_PC_Options;
    assign(raw.ProductID, "IO");
    assign(raw.InstrumentID, "IO2612-C-4000");
    raw.OptionsType = THOST_FTDC_CP_CallOptions;
    raw.StrikePrice = 4000;
    raw.VolumeMultiple = 100;
    const auto call = *instrument(raw, 2);
    assign(raw.InstrumentID, "IO2612-P-4000");
    raw.OptionsType = THOST_FTDC_CP_PutOptions;
    const auto put = *instrument(raw, 3);
    CHECK(matching_combo({future_contract, call, put}));
    for (int failure = 0; failure < 4; ++failure) {
        std::array contracts{future_contract, call, put};
        if (failure == 0) { contracts[1].product = "HO"; }
        if (failure == 1) { contracts[2].strike += 1; }
        if (failure == 2) { contracts[0].expiry += 1; }
        if (failure == 3) { contracts[2].kind = ContractKind::Call; }
        CHECK(!matching_combo(contracts));
    }
}

void quote_mapping_has_no_fabricated_precision() {
    const auto contract = *instrument(future(), 1);
    const auto row = quote();
    const auto result = book(row, contract, 20261125, 1, 1, 123);
    CHECK(result && result->bids[0].price == 40'000'000 && result->asks[0].quantity == 3);
    CHECK(result->bid_count == 1 && result->ask_count == 1);
    CHECK(result->clock_epoch == 1 && result->received_ns == 123);
    CHECK(!result->continuous);
    CHECK(result->feed.service == FeedService::Unknown);
    CHECK(!result->feed.verified && result->feed.publication_interval_ns == 0);
    CHECK(result->feed.source_id == 0 && result->feed.session_id == 0);
    CHECK(result->resolution_ns == std::numeric_limits<std::uint64_t>::max());
    auto later = row;
    later.UpdateMillisec = 600;
    CHECK(book(later, contract, 20261125, 1, 2, 124)->exchange_ns - result->exchange_ns == 100'000'000);
}

void five_levels_and_fast_callbacks_do_not_certify_level2() {
    const auto contract = *instrument(future(), 1);
    auto row = quote();
    row.BidPrice2 = 3999.8;
    row.BidPrice3 = 3999.6;
    row.BidPrice4 = 3999.4;
    row.BidPrice5 = 3999.2;
    row.AskPrice2 = 4000.4;
    row.AskPrice3 = 4000.6;
    row.AskPrice4 = 4000.8;
    row.AskPrice5 = 4001.0;
    row.BidVolume2 = 2;
    row.BidVolume3 = 2;
    row.BidVolume4 = 2;
    row.BidVolume5 = 2;
    row.AskVolume2 = 2;
    row.AskVolume3 = 2;
    row.AskVolume4 = 2;
    row.AskVolume5 = 2;
    const auto normalized = book(row, contract, 20261125, 1, 1, 123);
    CHECK(normalized && normalized->bid_count == 5 && normalized->ask_count == 5);
    CHECK(normalized->feed.service == FeedService::Unknown && !normalized->feed.verified);
    auto queue = std::make_unique<Queue>();
    MarketCallbacks callbacks(*queue);
    callbacks.OnFrontConnected();
    CHECK(queue->pop()->kind == EventKind::Connected);
    // 只做两个回调的顺序/复制功能检查，不是吞吐或延迟压测。
    row.UpdateMillisec = 500;
    callbacks.OnRtnDepthMarketData(&row);
    row.UpdateMillisec = 501;
    row.BidVolume1 = 7;
    callbacks.OnRtnDepthMarketData(&row);
    row.BidVolume1 = 99;
    for (int index = 0; index < 2; ++index) {
        const auto event = queue->pop();
        CHECK(event && event->kind == EventKind::Quote);
        const auto& payload = std::get<CThostFtdcDepthMarketDataField>(event->payload);
        CHECK(payload.UpdateMillisec == 500 + index);
        if (index == 1) {
            CHECK(payload.BidVolume1 == 7);
        }
        const auto converted = book(payload, contract, 20261125, 1, index + 1, 123 + index);
        CHECK(converted && !converted->feed.verified && converted->feed.publication_interval_ns == 0);
    }
    CHECK(queue->empty() && queue->dropped() == 0);
}

void invalid_market_values_are_rejected() {
    const auto contract = *instrument(future(), 1);
    for (int failure = 0; failure < 12; ++failure) {
        auto row = quote();
        switch (failure) {
        case 0: row.BidPrice1 = std::numeric_limits<double>::max(); break;
        case 1: row.BidPrice1 = std::numeric_limits<double>::quiet_NaN(); break;
        case 2: row.AskVolume1 = 0; break;
        case 3: row.BidVolume1 = -1; break;
        case 4: row.AskPrice1 = 3999; break;
        case 5: row.BidPrice1 = 4000.1; break;
        case 6: row.BidVolume3 = 1; row.BidPrice3 = 3999; break;
        case 7: assign(row.TradingDay, "20261124"); break;
        case 8: assign(row.ActionDay, "20261124"); break;
        case 9: assign(row.UpdateTime, "25:30:00"); break;
        case 10: row.UpdateMillisec = 1000; break;
        case 11: assign(row.InstrumentID, "IF2612_other"); break;
        }
        CHECK(!book(row, contract, 20261125, 1, 1, 123));
    }
    CHECK(!date("20260229"));
    CHECK(date("20280229"));
    CHECK(!date("20261301"));
    CHECK(!price(0, 10000));
    CHECK(!price(1.23456789, 10000));
}

void callback_queue_overflow_is_observable() {
    auto queue = std::make_unique<Queue>();
    MarketCallbacks callback(*queue);
    callback.OnFrontConnected();
    auto row = quote();
    for (unsigned count = 0; count < 256; ++count) {
        callback.OnRtnDepthMarketData(&row);
    }
    CHECK(queue->dropped() == 1);
    queue->pop();
    callback.OnRtnDepthMarketData(&row);
    CHECK(queue->dropped() == 2);
}

void query_account_day_and_currency_scope() {
    Config config{};
    config.user = "test_user";
    config.broker = "test";
    CThostFtdcInvestorPositionField position{};
    assign(position.BrokerID, config.broker);
    assign(position.InvestorID, config.user);
    assign(position.TradingDay, "20261125");
    CHECK(query_scope_matches(position, config, 20261125));
    CHECK(!query_scope_matches(position, config, 20261124));
    assign(position.InvestorID, "someone");
    CHECK(!query_scope_matches(position, config, 20261125));
    CThostFtdcTradingAccountField funds{};
    assign(funds.BrokerID, config.broker);
    assign(funds.AccountID, config.user);
    assign(funds.TradingDay, "20261125");
    assign(funds.CurrencyID, "CNY");
    CHECK(query_scope_matches(funds, config, 20261125));
    assign(funds.CurrencyID, "USD");
    CHECK(!query_scope_matches(funds, config, 20261125));
    assign(funds.CurrencyID, "CNY");
    funds.Balance = std::numeric_limits<double>::quiet_NaN();
    CHECK(!query_scope_matches(funds, config, 20261125));
}
}

int main() {
    const std::vector<std::pair<const char*, std::function<void()>>> tests{
        {"actual_sdk_callbacks_copy_and_epoch", actual_sdk_callbacks_copy_and_epoch},
        {"empty_last_error_and_trade_fields_survive", empty_last_error_and_trade_fields_survive},
        {"exact_identity_and_contract_metadata", exact_identity_and_contract_metadata},
        {"mismatched_combo_is_rejected", mismatched_combo_is_rejected},
        {"quote_mapping_has_no_fabricated_precision", quote_mapping_has_no_fabricated_precision},
        {"five_levels_and_fast_callbacks_do_not_certify_level2", five_levels_and_fast_callbacks_do_not_certify_level2},
        {"invalid_market_values_are_rejected", invalid_market_values_are_rejected},
        {"callback_queue_overflow_is_observable", callback_queue_overflow_is_observable},
        {"query_account_day_and_currency_scope", query_account_day_and_currency_scope}
    };
    for (const auto& [name, test] : tests) {
        try { test(); std::cout << "PASS " << name << '\n'; }
        catch (const std::exception& error) { std::cerr << "FAIL " << name << ": " << error.what() << '\n'; return 1; }
    }
}
