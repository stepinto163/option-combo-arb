#include "option_arb/adapters/ctp/ctp_gateway.hpp"
#include "option_arb/monitoring/price_monitor.hpp"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <thread>
#include <unistd.h>
#include <sys/stat.h>

using namespace option_arb;
using namespace option_arb::ctp;

namespace {
constexpr MonoNs second = 1'000'000'000;

template<class T>
struct ReleaseApi {
    void operator()(T* api) const {
        if (api) {
            api->Release();
        }
    }
};

void local_result(int code) {
    if (code != 0) {
        throw std::runtime_error("CTP请求未获本地接受，返回码=" + std::to_string(code));
    }
}

void report(const char* component, const char* state, MonoNs started, std::string_view detail = {}) {
    std::cout << "INFO service=option_arb_ctp_probe component=" << component << " state=" << state
              << " mode=read-only implementation=CTP-" << OPTION_ARB_CTP_SDK_VERSION << " target=configured-endpoint elapsed_ms="
              << (monotonic_now() - started) / 1'000'000 << ' ' << detail << std::endl;
}

class Probe final {
public:
    Probe(Config config, std::array<std::string, 3> symbols, bool watch = false)
        : config_(std::move(config)), symbols_(std::move(symbols)), trader_callbacks_(trader_queue_),
          market_callbacks_(market_queue_), watch_(watch) {}

    int run() {
        const auto flow = std::filesystem::path("build/ctp-flow") / (std::to_string(getpid()) + "-" + std::to_string(started_));
        std::filesystem::create_directories(flow / "trader");
        std::filesystem::create_directories(flow / "market");
        trader_.reset(CThostFtdcTraderApi::CreateFtdcTraderApi(((flow / "trader").string() + '/').c_str()));
        market_.reset(CThostFtdcMdApi::CreateFtdcMdApi(((flow / "market").string() + '/').c_str()));
        if (!trader_ || !market_) {
            throw std::runtime_error("CTP接口对象创建失败");
        }
        trader_->RegisterSpi(&trader_callbacks_);
        market_->RegisterSpi(&market_callbacks_);
        trader_->RegisterFront(config_.trader_front.data());
        market_->RegisterFront(config_.market_front.data());
        trader_->SubscribePrivateTopic(THOST_TERT_QUICK);
        trader_->SubscribePublicTopic(THOST_TERT_QUICK);
        report("sdk", "initialized", started_, "local_only=true trading_enabled=false");
        trader_->Init();
        market_->Init();

        while (monotonic_now() - started_ < 60 * second) {
            check_queues();
            // 每条通道每轮最多32条，避免行情/查询淹没其他通道及超时检查。
            for (auto* queue : {&trader_queue_, &market_queue_}) {
                for (unsigned count = 0; count < 32; ++count) {
                    const auto event = queue->pop();
                    if (!event) {
                        break;
                    }
                    handle(*event);
                }
            }
            const auto now = monotonic_now();
            if (watch_ && now - last_report_ >= second) {
                last_report_ = now;
                if (monitor_) {
                    monitor_->print(std::cout, now);
                } else {
                    report("signal", "waiting_for_login_and_contracts", started_, "orders_sent=0");
                }
            }
            if (audit_) {
                audit_->advance(now);
                if (audit_->failed()) {
                    throw std::runtime_error("查询失败或超时，本轮观察不完整");
                }
                if (!audit_->pending() && query_index_ < 7 && now >= next_query_) {
                    query(now);
                }
                if (query_index_ == 7 && !audit_->pending()) {
                    subscribe();
                }
                if (audit_->complete() && subscribed_ && trader_queue_.empty() && market_queue_.empty() &&
                    std::all_of(subscription_acks_.begin(), subscription_acks_.end(), [](bool value) { return value; }) &&
                    std::all_of(last_books_.begin(), last_books_.end(), [now](MonoNs time) { return time != 0 && now - time < 5 * second; })) {
                    check_queues();
                    if (!observed_) {
                        report("observation", "complete", started_, "read_only=true reconciliation_verified=false trading_enabled=false");
                        observed_ = true;
                    }
                    if (!watch_) {
                        return 0;
                    }
                }
                if (audit_->dirty() && query_index_ == 7 && !audit_->pending()) {
                    throw std::runtime_error("查询期间收到实时订单或成交，账户观察非一致；禁止作为对账证明");
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (watch_ && observed_) {
            check_queues();
            report("signal", "watch_finished", started_, "orders_sent=0 fills_assumed=0 duration_seconds=60");
            return 0;
        }
        throw std::runtime_error("60秒观察超时：连接、认证、查询或三腿新行情未完整到达");
    }

private:
    void check_queues() const {
        if (trader_queue_.dropped() != 0 || market_queue_.dropped() != 0) {
            throw std::runtime_error("CTP回调队列溢出，本轮观察失效");
        }
    }

    void login(bool market) {
        CThostFtdcReqUserLoginField request{};
        assign(request.BrokerID, config_.broker);
        assign(request.UserID, config_.user);
        assign(request.Password, config_.password);
        local_result(market ? market_->ReqUserLogin(&request, 1001) : trader_->ReqUserLogin(&request, 2));
    }

    void handle(const Event& event) {
        auto& epoch = event.channel == Channel::Trader ? trader_epoch_ : market_epoch_;
        if (event.kind == EventKind::Connected) {
            if (epoch != 0 || event.epoch == 0) {
                throw std::runtime_error("检测到重连；本探针终止，不能复用旧查询证据");
            }
            epoch = event.epoch;
            report(event.channel == Channel::Trader ? "trader" : "market", "connected", started_);
            if (event.channel == Channel::Trader) {
                CThostFtdcReqAuthenticateField request{};
                assign(request.BrokerID, config_.broker);
                assign(request.UserID, config_.user);
                assign(request.AppID, config_.app_id);
                assign(request.AuthCode, config_.auth_code);
                local_result(trader_->ReqAuthenticate(&request, 1));
            } else {
                login(true);
            }
            return;
        }
        if (event.kind == EventKind::Disconnected) {
            throw std::runtime_error("CTP连接断开，channel=" + std::string(event.channel == Channel::Trader ? "trader" : "market") +
                " stage=" + (epoch == 0 ? "before_session" : "session_established") +
                " code=" + std::to_string(event.error));
        }
        if (event.epoch != epoch || epoch == 0) {
            throw std::runtime_error("回调连接世代无效");
        }
        if (event.kind == EventKind::Disconnected || event.kind == EventKind::Error || event.error != 0) {
            // 不把SDK错误文本、账户或前置地址写入日志；保留可检索原始错误码。
            throw std::runtime_error("CTP连接或响应失败，channel=" + std::string(event.channel == Channel::Trader ? "trader" : "market") +
                " event=" + std::to_string(static_cast<int>(event.kind)) + " request=" + std::to_string(event.request_id) +
                " code=" + std::to_string(event.error));
        }
        if (event.kind == EventKind::Authenticated) {
            if (authenticated_ || event.request_id != 1 || !event.last) {
                throw std::runtime_error("CTP认证响应关联失败");
            }
            authenticated_ = true;
            report("trader", "authenticated", started_);
            login(false);
            return;
        }
        if (event.kind == EventKind::Login) {
            const auto* response = std::get_if<CThostFtdcRspUserLoginField>(&event.payload);
            if (!response || !event.last || event.request_id != (event.channel == Channel::Trader ? 2 : 1001)) {
                throw std::runtime_error("CTP登录响应缺失或关联失败");
            }
            const auto day = date(text(response->TradingDay));
            if (!day) {
                throw std::runtime_error("CTP登录交易日无效");
            }
            if (event.channel == Channel::Trader) {
                if (!authenticated_ || audit_) {
                    throw std::runtime_error("CTP交易登录顺序错误");
                }
                trading_day_ = *day;
                audit_ = std::make_unique<QueryAudit>(epoch, *day);
            } else {
                if (market_day_ != 0) {
                    throw std::runtime_error("CTP行情重复登录");
                }
                market_day_ = *day;
            }
            if (trading_day_ && market_day_ && trading_day_ != market_day_) {
                throw std::runtime_error("行情与交易通道交易日不一致");
            }
            report(event.channel == Channel::Trader ? "trader" : "market", "logged_in", started_, "trading_enabled=false");
            return;
        }
        if (event.kind == EventKind::LiveOrder || event.kind == EventKind::LiveTrade) {
            if (!audit_) {
                throw std::runtime_error("登录前收到未归属的订单或成交");
            }
            audit_->account_event();
            return;
        }
        if (event.kind == EventKind::Subscription) {
            const auto* row = std::get_if<CThostFtdcSpecificInstrumentField>(&event.payload);
            if (!subscribed_ || !row) {
                throw std::runtime_error("行情订阅响应无效");
            }
            const auto found = std::find(symbols_.begin(), symbols_.end(), text(row->InstrumentID));
            if (found == symbols_.end()) {
                throw std::runtime_error("行情订阅响应合约不匹配");
            }
            subscription_acks_[static_cast<std::size_t>(found - symbols_.begin())] = true;
            return;
        }
        if (event.kind == EventKind::Quote) {
            const auto* row = std::get_if<CThostFtdcDepthMarketDataField>(&event.payload);
            if (!subscribed_ || !row) {
                throw std::runtime_error("未订阅或空行情回调");
            }
            const auto found = std::find(symbols_.begin(), symbols_.end(), text(row->InstrumentID));
            if (found == symbols_.end()) {
                throw std::runtime_error("未知行情合约");
            }
            const auto slot = static_cast<std::size_t>(found - symbols_.begin());
            const auto normalized = book(*row, *instruments_[slot], trading_day_, epoch, ++quote_sequence_, event.received_ns);
            if (!normalized) {
                last_books_[slot] = 0;
                ++invalid_quotes_;
                if (monitor_) {
                    monitor_->invalidate(instruments_[slot]->spec.instrument);
                }
                if (invalid_quotes_ == 1 || invalid_quotes_ % 100 == 0) {
                    report("market", "quote_rejected", started_, "invalid_quotes=" + std::to_string(invalid_quotes_));
                }
                return;
            }
            if (monitor_ && monitor_->accept(*normalized) != Result::Applied) {
                last_books_[slot] = 0;
                return;
            }
            if (last_books_[slot] == 0) {
                report("market", "quote_observed", started_, symbols_[slot]);
                std::cout << "  bid=" << static_cast<double>(normalized->bids[0].price) / instruments_[slot]->spec.price_scale
                          << " ask=" << static_cast<double>(normalized->asks[0].price) / instruments_[slot]->spec.price_scale
                          << " timestamp_precision=unverified strategy_eligible=false" << std::endl;
            }
            last_books_[slot] = event.received_ns;
            return;
        }
        handle_query(event);
    }

    void handle_query(const Event& event) {
        if (!audit_ || !audit_->pending() || query_index_ == 0 || event.request_id != request_id_) {
            throw std::runtime_error("查询响应没有对应在途请求");
        }
        const auto expected = query_kind(query_index_ - 1);
        const std::array kinds{EventKind::Instruments, EventKind::Orders, EventKind::Trades, EventKind::Positions, EventKind::Funds};
        if (event.kind != kinds[static_cast<std::size_t>(expected)] || event.channel != Channel::Trader) {
            throw std::runtime_error("查询响应类别不匹配");
        }
        if (!query_scope_matches(event.payload, config_, trading_day_)) {
            throw std::runtime_error("查询行的账户、币种或交易日不匹配");
        }
        std::uint32_t row_day = trading_day_;
        std::visit([&](const auto& row) {
            if constexpr (requires { row.TradingDay; }) {
                const auto parsed = date(text(row.TradingDay));
                row_day = parsed.value_or(0);
            }
        }, event.payload);
        if (const auto* row = std::get_if<CThostFtdcInstrumentField>(&event.payload)) {
            const auto slot = query_index_ - 1;
            if (slot >= 3 || text(row->InstrumentID) != symbols_[slot] || instruments_[slot]) {
                throw std::runtime_error("合约查询重复或未精确匹配");
            }
            instruments_[slot] = instrument(*row, static_cast<InstrumentId>(slot + 1));
            if (!instruments_[slot]) {
                throw std::runtime_error("合约不满足中金所日盘期货/期权探针约束");
            }
        }
        const QueryReceipt receipt{expected, event.request_id, event.epoch, row_day,
            event.payload.index() != 0, event.last, event.error};
        if (audit_->accept(receipt, monotonic_now()) != Result::Applied) {
            throw std::runtime_error("查询响应交易日或完整性检查失败");
        }
        if (event.last) {
            if ((expected == QueryKind::Instruments && !instruments_[query_index_ - 1]) ||
                (expected == QueryKind::Funds && audit_->rows(QueryKind::Funds) != 1)) {
                throw std::runtime_error("指定合约缺失或资金查询并非单一CNY账户");
            }
            report(name(expected), "query_complete", started_, "rows=" + std::to_string(audit_->rows(expected)));
        }
    }

    static QueryKind query_kind(std::size_t index) {
        return index < 3 ? QueryKind::Instruments : static_cast<QueryKind>(index - 2);
    }

    void query(MonoNs now) {
        ++request_id_;
        const auto kind = query_kind(query_index_);
        if (audit_->begin(kind, request_id_, now, 15 * second) != Result::Applied) {
            throw std::runtime_error("无法创建查询");
        }
        switch (kind) {
        case QueryKind::Instruments: {
            CThostFtdcQryInstrumentField request{};
            assign(request.ExchangeID, "CFFEX");
            assign(request.InstrumentID, symbols_[query_index_]);
            local_result(trader_->ReqQryInstrument(&request, request_id_));
            break;
        }
        case QueryKind::Orders: {
            CThostFtdcQryOrderField request{};
            assign(request.BrokerID, config_.broker);
            assign(request.InvestorID, config_.user);
            local_result(trader_->ReqQryOrder(&request, request_id_));
            break;
        }
        case QueryKind::Trades: {
            CThostFtdcQryTradeField request{};
            assign(request.BrokerID, config_.broker);
            assign(request.InvestorID, config_.user);
            local_result(trader_->ReqQryTrade(&request, request_id_));
            break;
        }
        case QueryKind::Positions: {
            CThostFtdcQryInvestorPositionField request{};
            assign(request.BrokerID, config_.broker);
            assign(request.InvestorID, config_.user);
            local_result(trader_->ReqQryInvestorPosition(&request, request_id_));
            break;
        }
        case QueryKind::Funds: {
            CThostFtdcQryTradingAccountField request{};
            assign(request.BrokerID, config_.broker);
            assign(request.InvestorID, config_.user);
            assign(request.CurrencyID, "CNY");
            local_result(trader_->ReqQryTradingAccount(&request, request_id_));
            break;
        }
        }
        ++query_index_;
        next_query_ = now + 1100'000'000;
    }

    void subscribe() {
        if (subscribed_ || !market_day_) {
            return;
        }
        if (!instruments_[0] || !instruments_[1] || !instruments_[2] ||
            !matching_combo({*instruments_[0], *instruments_[1], *instruments_[2]})) {
            throw std::runtime_error("须依次提供同到期的期货/看涨/看跌，期权行权价相同");
        }
        std::array<char*, 3> symbols{symbols_[0].data(), symbols_[1].data(), symbols_[2].data()};
        monitor_ = std::make_unique<PriceMonitor>(
            std::array{instruments_[0]->spec, instruments_[1]->spec, instruments_[2]->spec}, instruments_[1]->strike, trading_day_);
        local_result(market_->SubscribeMarketData(symbols.data(), static_cast<int>(symbols.size())));
        subscribed_ = true;
        report("market", "subscription_requested", started_, "local_only=true");
    }

    Config config_;
    std::array<std::string, 3> symbols_;
    Queue trader_queue_;
    Queue market_queue_;
    TraderCallbacks trader_callbacks_;
    MarketCallbacks market_callbacks_;
    MonoNs started_{monotonic_now()};
    MonoNs next_query_{};
    std::uint64_t trader_epoch_{};
    std::uint64_t market_epoch_{};
    std::uint32_t trading_day_{};
    std::uint32_t market_day_{};
    std::unique_ptr<QueryAudit> audit_;
    std::array<std::optional<Instrument>, 3> instruments_;
    std::array<MonoNs, 3> last_books_{};
    std::array<bool, 3> subscription_acks_{};
    std::uint64_t quote_sequence_{};
    std::size_t invalid_quotes_{};
    std::size_t query_index_{};
    int request_id_{2};
    bool authenticated_{};
    bool subscribed_{};
    bool watch_{};
    bool observed_{};
    MonoNs last_report_{};
    std::unique_ptr<PriceMonitor> monitor_;
    // 先停止SDK并等待回调线程退出，再销毁SPI和队列；异常路径也遵守此顺序。
    std::unique_ptr<CThostFtdcTraderApi, ReleaseApi<CThostFtdcTraderApi>> trader_;
    std::unique_ptr<CThostFtdcMdApi, ReleaseApi<CThostFtdcMdApi>> market_;
};

void usage() {
    std::cout << "CTP P2 READ-ONLY CONNECTION PROBE (no order/cancel/settlement-confirm calls)\n"
        << "  option_arb_ctp_probe --version\n"
        << "  option_arb_ctp_probe --check-config PATH\n"
        << "  option_arb_ctp_probe --check-backup-config PATH\n"
        << "  option_arb_ctp_probe --connect-read-only PATH simulation|live|unverified FUTURE CALL PUT\n"
        << "  option_arb_ctp_probe --connect-backup-read-only PATH simulation|live|unverified FUTURE CALL PUT\n"
        << "  option_arb_ctp_probe --watch-read-only PATH simulation|live|unverified FUTURE CALL PUT\n"
        << "  option_arb_ctp_probe --watch-backup-read-only PATH simulation|live|unverified FUTURE CALL PUT\n"
        << "Watch: 60 seconds, one-second display samples; indicative spreads, no execution or assumed fills.\n"
        << "Motivation: verify actual SDK login, query completion and three-leg market callbacks.\n"
        << "Success is an observation, not strategy reconciliation or trading acceptance.\n";
}
}

int main(int argc, char** argv) {
    try {
        umask(0077);
        if (argc == 2 && std::string_view(argv[1]) == "--version") {
            std::cout << "Trader SDK: " << CThostFtdcTraderApi::GetApiVersion() << '\n'
                      << "Market SDK: " << CThostFtdcMdApi::GetApiVersion() << '\n';
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--help") {
            usage();
            return 0;
        }
        if (argc == 3 && (std::string_view(argv[1]) == "--check-config" || std::string_view(argv[1]) == "--check-backup-config")) {
            static_cast<void>(read_config(argv[2], std::string_view(argv[1]) == "--check-backup-config"));
            std::cout << "CONFIG VALID | connection_not_attempted | account_environment_unverified | trading_disabled\n";
            return 0;
        }
        const bool watch = argc > 1 && (std::string_view(argv[1]) == "--watch-read-only" || std::string_view(argv[1]) == "--watch-backup-read-only");
        const bool backup = argc > 1 && (std::string_view(argv[1]) == "--connect-backup-read-only" || std::string_view(argv[1]) == "--watch-backup-read-only");
        if (argc != 7 || (std::string_view(argv[1]) != "--connect-read-only" && !backup && !watch) ||
            (std::string_view(argv[3]) != "simulation" && std::string_view(argv[3]) != "live" && std::string_view(argv[3]) != "unverified")) {
            usage();
            return 2;
        }
        const std::string expected_version = "v" OPTION_ARB_CTP_SDK_VERSION "_";
        if (!std::string_view(CThostFtdcTraderApi::GetApiVersion()).starts_with(expected_version) ||
            !std::string_view(CThostFtdcMdApi::GetApiVersion()).starts_with(expected_version)) {
            throw std::runtime_error("实际动态库与构建选择的SDK版本不匹配");
        }
        std::array<std::string, 3> symbols{argv[4], argv[5], argv[6]};
        for (const auto& symbol : symbols) {
            if (symbol.empty() || symbol.size() >= sizeof(TThostFtdcInstrumentIDType) ||
                symbol.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != std::string::npos) {
                throw std::invalid_argument("合约代码格式非法");
            }
        }
        if (symbols[0] == symbols[1] || symbols[1] == symbols[2] || symbols[0] == symbols[2]) {
            throw std::invalid_argument("三个合约不能重复");
        }
        std::cout << "CTP P2 READ-ONLY PROBE | declared_account_environment=" << argv[3]
                  << " | endpoint_set=" << (backup ? "backup" : "primary") << " | trading_enabled=false\n" << std::flush;
        auto probe = std::make_unique<Probe>(read_config(argv[2], backup), std::move(symbols), watch);
        return probe->run();
    } catch (const std::exception& error) {
        std::cerr << "ERROR service=option_arb_ctp_probe state=failed trading_enabled=false reason=" << error.what() << '\n';
        return 1;
    }
}
