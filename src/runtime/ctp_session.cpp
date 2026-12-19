#include "option_arb/runtime/session.hpp"
#include "option_arb/runtime/sdk_library.hpp"
#include "option_arb/adapters/ctp/execution_channel.hpp"
#include "option_arb/adapters/ctp/market_channel.hpp"
#include "option_arb/adapters/numeric.hpp"
#include <charconv>
#include <type_traits>
namespace option_arb::runtime {
namespace {
// 工厂符号对应本工程6.7.7原生C++ ABI；先检查版本，不能混用兼容柜台的同名库。
#ifdef _WIN32
constexpr auto market_create = "?CreateFtdcMdApi@CThostFtdcMdApi@@SAPEAV1@PEBD_N1@Z";
constexpr auto trader_create = "?CreateFtdcTraderApi@CThostFtdcTraderApi@@SAPEAV1@PEBD@Z";
constexpr auto market_version = "?GetApiVersion@CThostFtdcMdApi@@SAPEBDXZ";
constexpr auto trader_version = "?GetApiVersion@CThostFtdcTraderApi@@SAPEBDXZ";
#else
constexpr auto market_create = "_ZN15CThostFtdcMdApi15CreateFtdcMdApiEPKcbb";
constexpr auto trader_create = "_ZN19CThostFtdcTraderApi19CreateFtdcTraderApiEPKc";
constexpr auto market_version = "_ZN15CThostFtdcMdApi13GetApiVersionEv";
constexpr auto trader_version = "_ZN19CThostFtdcTraderApi13GetApiVersionEv";
#endif
void accepted(int result) {
    if (result != 0) {
        throw std::runtime_error("CTP启动请求本地拒绝，错误码=" + std::to_string(result));
    }
}
class CtpSession final : public Session {
  public:
    explicit CtpSession(SessionRequest request)
        : request_(std::move(request)), market_callbacks_(queue_), trader_callbacks_(queue_) {}
    ~CtpSession() override {
        stop();
    }
    void start() override {
        if (library_ || request_.market == request_.execution) {
            throw std::logic_error("CTP会话须绑定唯一角色且只能启动一次");
        }
        library_ = std::make_unique<SdkLibrary>(request_.connection.library);
        auto version =
            reinterpret_cast<const char *(*)()>(library_->symbol(request_.market ? market_version : trader_version));
        const char *value = version();
        if (!value || (std::string_view(value) != "6.7.7" && !std::string_view(value).starts_with("6.7.7_"))) {
            throw std::runtime_error("CTP SDK版本不匹配，要求原生6.7.7");
        }
        std::filesystem::create_directories(request_.flow_directory);
        const auto flow = request_.flow_directory.string() + '/';
        if (request_.market) {
            auto create =
                reinterpret_cast<CThostFtdcMdApi *(*)(const char *, bool, bool)>(library_->symbol(market_create));
            market_api_ = create(flow.c_str(), false, false);
            if (!market_api_) {
                throw std::runtime_error("CTP行情API创建失败");
            }
            market_api_->RegisterSpi(&market_callbacks_);
            market_api_->RegisterFront(request_.connection.endpoint.data());
            market_api_->Init();
        } else {
            auto create = reinterpret_cast<CThostFtdcTraderApi *(*)(const char *)>(library_->symbol(trader_create));
            trader_api_ = create(flow.c_str());
            if (!trader_api_) {
                throw std::runtime_error("CTP交易API创建失败");
            }
            trader_api_->RegisterSpi(&trader_callbacks_);
            trader_api_->RegisterFront(request_.connection.endpoint.data());
            trader_api_->SubscribePrivateTopic(THOST_TERT_QUICK);
            trader_api_->SubscribePublicTopic(THOST_TERT_QUICK);
            trader_api_->Init();
        }
    }
    void poll(EventSink &sink) override {
        if (queue_.dropped()) {
            throw std::runtime_error("CTP回调队列溢出，会话观察失效");
        }
        for (unsigned count = 0; count < 32; ++count) {
            auto event = queue_.pop();
            if (!event) {
                break;
            }
            handle(*event, sink);
        }
        if (logged_in_ && request_.execution && !ready_ && !query_pending_ && now_ns() >= next_query_) {
            query();
        }
    }
    bool initialized() const override {
        return ready_;
    }
    std::uint32_t trading_day() const override {
        return day_;
    }
    ExecutionChannel *execution() override {
        return execution_.get();
    }
    void stop() override {
        ready_ = false;
        if (execution_) {
            execution_->disconnect();
        }
        // Release等待SDK线程结束；外部启动脚本另设独立进程总超时，覆盖SDK卡死。
        if (market_api_) {
            market_api_->RegisterSpi(nullptr);
            market_api_->Release();
            market_api_ = nullptr;
        }
        if (trader_api_) {
            trader_api_->RegisterSpi(nullptr);
            trader_api_->Release();
            trader_api_ = nullptr;
        }
    }

  private:
    void login() {
        CThostFtdcReqUserLoginField row{};
        ctp::assign(row.BrokerID, request_.connection.broker);
        ctp::assign(row.UserID, request_.connection.user);
        ctp::assign(row.Password, request_.connection.password);
        accepted(request_.market ? market_api_->ReqUserLogin(&row, 2) : trader_api_->ReqUserLogin(&row, 2));
    }
    void connected(const ctp::Event &event) {
        if (epoch_ || !event.epoch) {
            throw std::runtime_error("CTP重连后必须重新启动并核对，不能沿用旧状态");
        }
        epoch_ = event.epoch;
        if (request_.market) {
            login();
            return;
        }
        CThostFtdcReqAuthenticateField row{};
        ctp::assign(row.BrokerID, request_.connection.broker);
        ctp::assign(row.UserID, request_.connection.user);
        ctp::assign(row.AppID, request_.connection.app_id);
        ctp::assign(row.AuthCode, request_.connection.auth_code);
        accepted(trader_api_->ReqAuthenticate(&row, 1));
    }
    void logged_in(const ctp::Event &event) {
        const auto *row = std::get_if<CThostFtdcRspUserLoginField>(&event.payload);
        if (logged_in_ || !row || event.request_id != 2 || !event.last ||
            ctp::text(row->BrokerID) != request_.connection.broker ||
            ctp::text(row->UserID) != request_.connection.user) {
            throw std::runtime_error("CTP登录响应身份或顺序不匹配");
        }
        auto day = ctp::date(ctp::text(row->TradingDay));
        if (!day) {
            throw std::runtime_error("CTP交易日无效");
        }
        day_ = *day;
        logged_in_ = true;
        if (request_.market) {
            subscribe();
            return;
        }
        front_ = row->FrontID;
        native_session_ = row->SessionID;
        auto ref = ctp::text(row->MaxOrderRef);
        while (!ref.empty() && ref.front() == ' ') {
            ref.remove_prefix(1);
        }
        while (!ref.empty() && ref.back() == ' ') {
            ref.remove_suffix(1);
        }
        auto parsed = std::from_chars(ref.data(), ref.data() + ref.size(), maximum_reference_);
        if (parsed.ec != std::errc{} || parsed.ptr != ref.data() + ref.size()) {
            throw std::runtime_error("CTP最大委托号无效");
        }
        transport_ = std::make_unique<ctp::ApiTransport>(*trader_api_);
        execution_ = std::make_unique<ctp::ExecutionAdapter>(
            ctp::ExecutionIdentity{201, request_.account, 1, request_.connection.broker, request_.connection.investor,
                                   request_.connection.user},
            *transport_);
    }
    void subscribe() {
        market_transport_ = std::make_unique<ctp::ApiMarketTransport>(*market_api_);
        market_ = std::make_unique<ctp::MarketAdapter>(FeedIdentity{101, 1}, 1, day_, *market_transport_);
        for (const auto &item : request_.instruments) {
            market_->add_instrument({item.symbol, "", item.spec, ContractKind::Future, 0, 0});
            if (!market_->subscribe(item.spec.instrument)) {
                throw std::runtime_error("CTP行情订阅本地拒绝");
            }
        }
    }
    // 合约逐个查询，账户四类查询逐一等待结束；查询间隔1秒，避免柜台流控。
    void query() {
        query_pending_ = true;
        query_rows_ = 0;
        query_request_ = 100 + static_cast<int>(query_index_);
        if (query_index_ < request_.instruments.size()) {
            expected_ = ctp::EventKind::Instruments;
            CThostFtdcQryInstrumentField row{};
            ctp::assign(row.InstrumentID, request_.instruments[query_index_].symbol);
            accepted(trader_api_->ReqQryInstrument(&row, query_request_));
        } else {
            query_account(query_index_ - request_.instruments.size());
        }
    }
    // 只改变查询类型，账号作用域始终来自交易通道配置。
    void query_account(std::size_t stage) {
        const auto &connection = request_.connection;
        switch (stage) {
        case 0: {
            expected_ = ctp::EventKind::Orders;
            CThostFtdcQryOrderField row{};
            ctp::assign(row.BrokerID, connection.broker);
            ctp::assign(row.InvestorID, connection.investor);
            accepted(trader_api_->ReqQryOrder(&row, query_request_));
            break;
        }
        case 1: {
            expected_ = ctp::EventKind::Trades;
            CThostFtdcQryTradeField row{};
            ctp::assign(row.BrokerID, connection.broker);
            ctp::assign(row.InvestorID, connection.investor);
            accepted(trader_api_->ReqQryTrade(&row, query_request_));
            break;
        }
        case 2: {
            expected_ = ctp::EventKind::Positions;
            CThostFtdcQryInvestorPositionField row{};
            ctp::assign(row.BrokerID, connection.broker);
            ctp::assign(row.InvestorID, connection.investor);
            accepted(trader_api_->ReqQryInvestorPosition(&row, query_request_));
            break;
        }
        case 3: {
            expected_ = ctp::EventKind::Funds;
            CThostFtdcQryTradingAccountField row{};
            ctp::assign(row.BrokerID, connection.broker);
            ctp::assign(row.InvestorID, connection.investor);
            accepted(trader_api_->ReqQryTradingAccount(&row, query_request_));
            break;
        }
        default:
            throw std::logic_error("CTP查询阶段越界");
        }
    }
    void query_response(const ctp::Event &event) {
        if (!query_pending_ || event.request_id != query_request_ || event.kind != expected_) {
            throw std::runtime_error("CTP查询响应关联失败");
        }
        if (!std::holds_alternative<std::monostate>(event.payload)) {
            ++query_rows_;
            if (event.kind == ctp::EventKind::Instruments) {
                const auto *native = std::get_if<CThostFtdcInstrumentField>(&event.payload);
                const auto &item = request_.instruments[query_index_];
                if (!native || query_rows_ != 1 || ctp::text(native->InstrumentID) != item.symbol ||
                    ctp::text(native->ExchangeID) != item.exchange || !native->IsTrading ||
                    native->VolumeMultiple != static_cast<int>(item.spec.multiplier) ||
                    adapter::price_units(native->PriceTick, item.spec.price_scale) != item.spec.tick_size) {
                    throw std::runtime_error("CTP合约元数据与配置不匹配");
                }
                execution_->add_instrument(item.spec, item.symbol, item.exchange);
            } else {
                check_account(event.payload);
            }
        }
        if (!event.last) {
            return;
        }
        if ((event.kind == ctp::EventKind::Instruments || event.kind == ctp::EventKind::Funds) && query_rows_ == 0) {
            throw std::runtime_error("CTP必需查询为空");
        }
        query_pending_ = false;
        ++query_index_;
        next_query_ = now_ns() + 1'000'000'000ULL;
        if (query_index_ == request_.instruments.size() + 4) {
            // 仅建立协议会话；查询结束不能冒充账户原子恢复证明。
            execution_->activate(front_, native_session_, maximum_reference_, day_, epoch_);
            ready_ = true;
        }
    }
    void check_account(const ctp::Payload &payload) const {
        const auto &connection = request_.connection;
        const bool valid = std::visit(
            [&](const auto &row) {
                using T = std::decay_t<decltype(row)>;
                if constexpr (std::is_same_v<T, CThostFtdcTradingAccountField>) {
                    return ctp::text(row.BrokerID) == connection.broker &&
                           ctp::text(row.AccountID) == connection.investor;
                } else if constexpr (std::is_same_v<T, CThostFtdcOrderField> ||
                                     std::is_same_v<T, CThostFtdcTradeField> ||
                                     std::is_same_v<T, CThostFtdcInvestorPositionField>) {
                    return ctp::text(row.BrokerID) == connection.broker &&
                           ctp::text(row.InvestorID) == connection.investor &&
                           ctp::date(ctp::text(row.TradingDay)) == day_;
                } else {
                    return false;
                }
            },
            payload);
        if (!valid) {
            throw std::runtime_error("CTP查询账户或交易日不匹配");
        }
    }
    // 一份合约一份订阅回执，不能用单个成功回执代表所有合约都已订阅。
    void subscription_response(const ctp::Event &event) {
        const auto *row = std::get_if<CThostFtdcSpecificInstrumentField>(&event.payload);
        if (!market_ || !row) {
            throw std::runtime_error("CTP订阅回执缺失");
        }
        bool found = false;
        for (std::size_t i = 0; i < request_.instruments.size(); ++i) {
            if (request_.instruments[i].symbol == ctp::text(row->InstrumentID)) {
                subscriptions_[i] = true;
                found = true;
            }
        }
        if (!found) {
            throw std::runtime_error("CTP订阅回执合约不匹配");
        }
        ready_ = std::all_of(subscriptions_.begin(), subscriptions_.begin() + request_.instruments.size(),
                             [](bool value) { return value; });
    }
    void handle(const ctp::Event &event, EventSink &sink) {
        if (event.kind == ctp::EventKind::Disconnected || event.kind == ctp::EventKind::Error || event.error) {
            if (execution_) {
                execution_->disconnect();
            }
            throw std::runtime_error("CTP连接或响应失败，错误码=" + std::to_string(event.error));
        }
        if (event.kind == ctp::EventKind::Connected) {
            connected(event);
            return;
        }
        if (!epoch_ || event.epoch != epoch_) {
            throw std::runtime_error("CTP连接世代错误");
        }
        if (event.kind == ctp::EventKind::Authenticated) {
            if (authenticated_ || event.request_id != 1 || !event.last) {
                throw std::runtime_error("CTP认证顺序错误");
            }
            authenticated_ = true;
            login();
        } else if (event.kind == ctp::EventKind::Login) {
            if (request_.execution && !authenticated_) {
                throw std::runtime_error("CTP未认证便登录");
            }
            logged_in(event);
        } else if (event.kind == ctp::EventKind::Subscription) {
            subscription_response(event);
        } else if (event.kind == ctp::EventKind::Quote) {
            const auto *row = std::get_if<CThostFtdcDepthMarketDataField>(&event.payload);
            if (!market_ || !row) {
                throw std::runtime_error("CTP行情回调顺序错误");
            }
            if (auto book = market_->on_quote(*row, event.received_ns)) {
                sink.on_book(*book);
            }
        } else if (event.kind == ctp::EventKind::Instruments || event.kind == ctp::EventKind::Orders ||
                   event.kind == ctp::EventKind::Trades || event.kind == ctp::EventKind::Positions ||
                   event.kind == ctp::EventKind::Funds) {
            query_response(event);
        } else if (execution_) {
            if (auto translated = execution_->consume(event)) {
                sink.on_execution(*translated);
            }
        }
    }
    SessionRequest request_;
    std::unique_ptr<SdkLibrary> library_;
    ctp::Queue queue_;
    ctp::MarketCallbacks market_callbacks_;
    ctp::TraderCallbacks trader_callbacks_;
    CThostFtdcMdApi *market_api_{};
    CThostFtdcTraderApi *trader_api_{};
    std::unique_ptr<ctp::ApiTransport> transport_;
    std::unique_ptr<ctp::ExecutionAdapter> execution_;
    std::unique_ptr<ctp::ApiMarketTransport> market_transport_;
    std::unique_ptr<ctp::MarketAdapter> market_;
    std::array<bool, 64> subscriptions_{};
    std::uint64_t epoch_{}, maximum_reference_{};
    std::uint32_t day_{};
    int front_{}, native_session_{}, query_request_{};
    std::size_t query_index_{}, query_rows_{};
    MonoNs next_query_{};
    ctp::EventKind expected_{};
    bool logged_in_{}, authenticated_{}, query_pending_{}, ready_{};
};
} // namespace
std::unique_ptr<Session> make_ctp_session(const SessionRequest &request) {
    return std::make_unique<CtpSession>(request);
}
} // namespace option_arb::runtime
