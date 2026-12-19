#include "option_arb/adapters/ctp/ctp_gateway.hpp"
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>

namespace option_arb::ctp {

MonoNs monotonic_now() {
    return static_cast<MonoNs>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

void CallbackSink::connected() {
    const auto epoch = ++epoch_;
    queue_.push({channel_, EventKind::Connected, epoch, monotonic_now(), 0, 0, true, {}});
}

void CallbackSink::disconnected(int reason) {
    queue_.push({channel_, EventKind::Disconnected, epoch_.load(), monotonic_now(), 0, reason, true, {}});
}

void CallbackSink::signal(EventKind kind, const CThostFtdcRspInfoField* info, int request, bool last) {
    queue_.push({channel_, kind, epoch_.load(), monotonic_now(), request, info ? info->ErrorID : 0, last, {}});
}

void TraderCallbacks::OnFrontConnected() { connected(); }
void TraderCallbacks::OnFrontDisconnected(int reason) { disconnected(reason); }
void TraderCallbacks::OnRspAuthenticate(CThostFtdcRspAuthenticateField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    if (!row && (!info || info->ErrorID == 0)) {
        CThostFtdcRspInfoField invalid{};
        invalid.ErrorID = -9001;
        signal(EventKind::Authenticated, &invalid, request, last);
        return;
    }
    signal(EventKind::Authenticated, info, request, last);
}
void TraderCallbacks::OnRspUserLogin(CThostFtdcRspUserLoginField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    response(EventKind::Login, row, info, request, last);
}
void TraderCallbacks::OnRspError(CThostFtdcRspInfoField* info, int request, bool last) {
    signal(EventKind::Error, info, request, last);
}
void TraderCallbacks::OnRspQryInstrument(CThostFtdcInstrumentField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    response(EventKind::Instruments, row, info, request, last);
}
void TraderCallbacks::OnRspQryOrder(CThostFtdcOrderField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    response(EventKind::Orders, row, info, request, last);
}
void TraderCallbacks::OnRspQryTrade(CThostFtdcTradeField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    response(EventKind::Trades, row, info, request, last);
}
void TraderCallbacks::OnRspQryInvestorPosition(CThostFtdcInvestorPositionField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    response(EventKind::Positions, row, info, request, last);
}
void TraderCallbacks::OnRspQryTradingAccount(CThostFtdcTradingAccountField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    response(EventKind::Funds, row, info, request, last);
}
// 报单拒绝和撤单失败同样复制入队，不能在SDK线程直接修改策略账本。
void TraderCallbacks::OnRspOrderInsert(CThostFtdcInputOrderField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    response(EventKind::InsertResponse, row, info, request, last);
}
void TraderCallbacks::OnErrRtnOrderInsert(CThostFtdcInputOrderField* row, CThostFtdcRspInfoField* info) {
    response(EventKind::InsertResponse, row, info, 0, true);
}
void TraderCallbacks::OnRspOrderAction(CThostFtdcInputOrderActionField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    response(EventKind::CancelResponse, row, info, request, last);
}
void TraderCallbacks::OnErrRtnOrderAction(CThostFtdcOrderActionField* row, CThostFtdcRspInfoField* info) {
    response(EventKind::CancelResponse, row, info, 0, true);
}
void TraderCallbacks::OnRtnOrder(CThostFtdcOrderField* row) {
    response(EventKind::LiveOrder, row, nullptr, 0, false);
}
void TraderCallbacks::OnRtnTrade(CThostFtdcTradeField* row) {
    response(EventKind::LiveTrade, row, nullptr, 0, false);
}
void MarketCallbacks::OnFrontConnected() { connected(); }
void MarketCallbacks::OnFrontDisconnected(int reason) { disconnected(reason); }
void MarketCallbacks::OnRspUserLogin(CThostFtdcRspUserLoginField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    response(EventKind::Login, row, info, request, last);
}
void MarketCallbacks::OnRspError(CThostFtdcRspInfoField* info, int request, bool last) {
    signal(EventKind::Error, info, request, last);
}
void MarketCallbacks::OnRspSubMarketData(CThostFtdcSpecificInstrumentField* row, CThostFtdcRspInfoField* info, int request, bool last) {
    response(EventKind::Subscription, row, info, request, last);
}
void MarketCallbacks::OnRtnDepthMarketData(CThostFtdcDepthMarketDataField* row) {
    response(EventKind::Quote, row, nullptr, 0, false);
}

std::optional<std::uint32_t> date(std::string_view value) {
    if (value.size() != 8 || value.find_first_not_of("0123456789") != std::string_view::npos) {
        return std::nullopt;
    }
    std::uint32_t number{};
    const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
    if (result.ec != std::errc{} || number < 20000101 || number > 20991231) {
        return std::nullopt;
    }
    const std::chrono::year_month_day day{std::chrono::year(static_cast<int>(number / 10000)),
        std::chrono::month(number / 100 % 100), std::chrono::day(number % 100)};
    return day.ok() ? std::optional{number} : std::nullopt;
}

std::optional<PriceUnits> price(double value, std::uint32_t scale) {
    if (!std::isfinite(value) || value <= 0 || scale == 0 || value > static_cast<double>(max_price) / scale) {
        return std::nullopt;
    }
    const double scaled = value * scale;
    const double rounded = std::round(scaled);
    if (rounded < 1 || rounded > max_price || std::abs(scaled - rounded) > 0.00001) {
        return std::nullopt;
    }
    return static_cast<PriceUnits>(rounded);
}

std::optional<Instrument> instrument(const CThostFtdcInstrumentField& row, InstrumentId id) {
    const auto symbol = text(row.InstrumentID);
    const auto tick = price(row.PriceTick, 10000);
    const auto expiry = date(text(row.ExpireDate));
    if (id == 0 || symbol.empty() || text(row.ExchangeID) != "CFFEX" || !tick || !expiry ||
        row.VolumeMultiple <= 0 || row.MinLimitOrderVolume != 1 || !row.IsTrading) {
        return std::nullopt;
    }
    const auto product = text(row.ProductID);
    Instrument result{std::string(symbol), std::string(product), {id, 10000, *tick, static_cast<std::uint32_t>(row.VolumeMultiple), 1},
        ContractKind::Future, *expiry, 0};
    if (row.ProductClass == THOST_FTDC_PC_Options) {
        const auto strike = price(row.StrikePrice, 10000);
        if (!strike || (product != "IO" && product != "HO" && product != "MO") ||
            (row.OptionsType != THOST_FTDC_CP_CallOptions && row.OptionsType != THOST_FTDC_CP_PutOptions)) {
            return std::nullopt;
        }
        result.kind = row.OptionsType == THOST_FTDC_CP_CallOptions ? ContractKind::Call : ContractKind::Put;
        result.strike = *strike;
    } else if (row.ProductClass != THOST_FTDC_PC_Futures || (product != "IF" && product != "IH" && product != "IM")) {
        return std::nullopt;
    }
    return result;
}

bool matching_combo(const std::array<Instrument, 3>& contracts) {
    const auto& future = contracts[0];
    const auto& call = contracts[1];
    const auto& put = contracts[2];
    const bool product_matches = (future.product == "IF" && call.product == "IO") ||
        (future.product == "IH" && call.product == "HO") || (future.product == "IM" && call.product == "MO");
    return product_matches && call.product == put.product && future.kind == ContractKind::Future &&
        call.kind == ContractKind::Call && put.kind == ContractKind::Put && future.expiry == call.expiry &&
        call.expiry == put.expiry && call.strike == put.strike && call.strike > 0;
}

std::optional<Book> book(const CThostFtdcDepthMarketDataField& row, const Instrument& contract,
                         std::uint32_t trading_day, std::uint64_t epoch, std::uint64_t sequence, MonoNs received) {
    const auto day = date(text(row.TradingDay));
    const auto action_day = date(text(row.ActionDay));
    const auto time = text(row.UpdateTime);
    if (contract.spec.tick_size <= 0 || contract.spec.price_scale == 0 ||
        text(row.InstrumentID) != contract.symbol || text(row.ExchangeID) != "CFFEX" ||
        !day || *day != trading_day || !action_day || *action_day != *day || epoch == 0 || sequence == 0 ||
        time.size() != 8 || time[2] != ':' || time[5] != ':' || row.UpdateMillisec < 0 || row.UpdateMillisec > 999) {
        return std::nullopt;
    }
    for (std::size_t i : {0U, 1U, 3U, 4U, 6U, 7U}) {
        if (time[i] < '0' || time[i] > '9') {
            return std::nullopt;
        }
    }
    const int hours = (time[0] - '0') * 10 + time[1] - '0';
    const int minutes = (time[3] - '0') * 10 + time[4] - '0';
    const int seconds = (time[6] - '0') * 10 + time[7] - '0';
    if (hours > 23 || minutes > 59 || seconds > 59) {
        return std::nullopt;
    }
    const auto lower = price(row.LowerLimitPrice, contract.spec.price_scale);
    const auto upper = price(row.UpperLimitPrice, contract.spec.price_scale);
    if (!lower || !upper || *lower > *upper) {
        return std::nullopt;
    }
    const std::array bids{row.BidPrice1, row.BidPrice2, row.BidPrice3, row.BidPrice4, row.BidPrice5};
    const std::array asks{row.AskPrice1, row.AskPrice2, row.AskPrice3, row.AskPrice4, row.AskPrice5};
    const std::array bid_sizes{row.BidVolume1, row.BidVolume2, row.BidVolume3, row.BidVolume4, row.BidVolume5};
    const std::array ask_sizes{row.AskVolume1, row.AskVolume2, row.AskVolume3, row.AskVolume4, row.AskVolume5};
    Book result{};
    // 标准CTP结构具有五档字段，不代表当前账户订阅了已验证的高频Level-2服务。
    // 保留默认Unknown；不得在此手填能力以通过策略门禁。
    result.instrument = contract.spec.instrument;
    result.sequence = sequence;
    result.clock_epoch = epoch;
    result.received_ns = received;
    result.trading_day = *day;
    // 精度未知：最大值明确禁止通过原策略100ms时间配对检查。
    result.resolution_ns = std::numeric_limits<std::uint64_t>::max();
    const std::chrono::year_month_day calendar{std::chrono::year(static_cast<int>(*day / 10000)),
        std::chrono::month(*day / 100 % 100), std::chrono::day(*day % 100)};
    const auto days = std::chrono::sys_days(calendar).time_since_epoch().count();
    result.exchange_ns = ((days * 86400 + hours * 3600 + minutes * 60 + seconds - 8 * 3600) * 1000 + row.UpdateMillisec) * 1'000'000;
    for (std::size_t side = 0; side < 2; ++side) {
        const auto& prices = side == 0 ? bids : asks;
        const auto& sizes = side == 0 ? bid_sizes : ask_sizes;
        auto& levels = side == 0 ? result.bids : result.asks;
        auto& count = side == 0 ? result.bid_count : result.ask_count;
        bool ended = false;
        for (std::size_t level = 0; level < book_depth; ++level) {
            if (sizes[level] == 0) {
                ended = true;
                continue;
            }
            const auto converted = price(prices[level], contract.spec.price_scale);
            if (ended || sizes[level] < 0 || sizes[level] > max_quantity || !converted ||
                *converted < *lower || *converted > *upper || *converted % contract.spec.tick_size != 0) {
                return std::nullopt;
            }
            if (level > 0 && (side == 0 ? *converted >= levels[level - 1].price : *converted <= levels[level - 1].price)) {
                return std::nullopt;
            }
            levels[level] = {*converted, sizes[level]};
            ++count;
        }
        if (count == 0) {
            return std::nullopt;
        }
    }
    if (result.bids[0].price >= result.asks[0].price) {
        return std::nullopt;
    }
    return result;
}

namespace {
std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

bool valid_front(std::string_view front) {
    if (!front.starts_with("tcp://") || front.find_first_of(" \t\r\n") != std::string_view::npos) {
        return false;
    }
    const auto colon = front.rfind(':');
    if (colon == std::string_view::npos || colon <= 6) {
        return false;
    }
    unsigned port{};
    const auto parsed = std::from_chars(front.data() + colon + 1, front.data() + front.size(), port);
    return parsed.ec == std::errc{} && parsed.ptr == front.data() + front.size() && port > 0 && port <= 65535;
}
}

Config read_config(const std::string& path, bool use_backup) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("无法读取CTP连接配置");
    }
    std::map<std::string, std::string> values;
    const std::string trader_key = use_backup ? "CTP_TD_BACKUP" : "CTP_TD_FRONT";
    const std::string market_key = use_backup ? "CTP_MD_BACKUP" : "CTP_MD_FRONT";
    const std::array<std::string_view, 8> allowed{"CTP_USER", "CTP_PASSWORD", "CTP_BROKER_ID", "CTP_APPID",
        "CTP_AUTHCODE", trader_key, market_key, "CTP_PRODUCTION_MODE"};
    std::string line;
    std::size_t total{};
    while (std::getline(input, line)) {
        total += line.size();
        if (total > 65536 || line.find('\0') != std::string::npos) {
            throw std::runtime_error("连接配置格式或大小非法");
        }
        line = trim(line);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const auto equal = line.find('=');
        if (equal == std::string::npos) {
            throw std::runtime_error("连接配置缺少等号");
        }
        const auto key = trim(line.substr(0, equal));
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
            continue; // 仅读取本次选择的连接字段，不读取策略、通知或另一套账户，也不执行外部文件。
        }
        auto value = trim(line.substr(equal + 1));
        if (!value.empty() && (value.front() == '\'' || value.front() == '"')) {
            if (value.size() < 2 || value.back() != value.front()) {
                throw std::runtime_error("连接配置引号不匹配");
            }
            value = value.substr(1, value.size() - 2);
        }
        if (value.empty() || !values.emplace(key, value).second) {
            throw std::runtime_error("连接配置存在空值或重复键");
        }
    }
    if (input.bad() || values.size() != allowed.size()) {
        throw std::runtime_error("连接配置读取失败或缺少必需字段");
    }
    if (values.at("CTP_PRODUCTION_MODE") != "true" && values.at("CTP_PRODUCTION_MODE") != "True" && values.at("CTP_PRODUCTION_MODE") != "1") {
        throw std::runtime_error("当前探针只启用生产模式SDK，评测模式未验收；此模式不代表账户为实盘");
    }
    Config result{values.at("CTP_USER"), values.at("CTP_PASSWORD"), values.at("CTP_BROKER_ID"),
        values.at("CTP_APPID"), values.at("CTP_AUTHCODE"), values.at(trader_key), values.at(market_key)};
    CThostFtdcReqUserLoginField login{};
    CThostFtdcReqAuthenticateField auth{};
    assign(login.UserID, result.user);
    assign(login.Password, result.password);
    assign(login.BrokerID, result.broker);
    assign(auth.AppID, result.app_id);
    assign(auth.AuthCode, result.auth_code);
    if (!valid_front(result.trader_front) || !valid_front(result.market_front)) {
        throw std::runtime_error("CTP前置必须为有效tcp地址和端口");
    }
    return result;
}

bool query_scope_matches(const Payload& payload, const Config& config, std::uint32_t trading_day) {
    return std::visit([&](const auto& row) {
        if constexpr (requires { row.TradingDay; }) {
            if (date(text(row.TradingDay)) != trading_day) {
                return false;
            }
        }
        if constexpr (requires { row.BrokerID; }) {
            if (text(row.BrokerID) != config.broker) {
                return false;
            }
        }
        if constexpr (requires { row.InvestorID; }) {
            if (text(row.InvestorID) != config.user) {
                return false;
            }
        }
        if constexpr (std::is_same_v<std::decay_t<decltype(row)>, CThostFtdcTradingAccountField>) {
            if (text(row.AccountID) != config.user || text(row.CurrencyID) != "CNY" ||
                !std::isfinite(row.Balance) || !std::isfinite(row.CurrMargin) || !std::isfinite(row.FrozenMargin)) {
                return false;
            }
        }
        return true;
    }, payload);
}

}
