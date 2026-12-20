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
// 工厂符号按 C++ ABI 修饰名硬编码，对应本工程 CTP 6.7.7 原生 SDK。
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
// CTP 请求返回 0 仅是本地接受，不代表柜台受理或交易所受理。
// CTP 的 -1/-2/-3 等返回值只说明本地请求被拒，不能推断柜台状态。
void accepted(int result) {
    if (result != 0) {
        throw std::runtime_error("CTP启动请求本地拒绝，错误码=" + std::to_string(result));
    }
}
// CTP 会话按角色分离：行情与交易必须建两个会话，不能共用同一实例。
// 会话回调统一进入有界队列，SPI 线程不改策略状态。
class CtpSession final : public Session {
  public:
    explicit CtpSession(SessionRequest request)
        : request_(std::move(request)), market_callbacks_(queue_), trader_callbacks_(queue_) {}
    ~CtpSession() override {
        stop();
    }
    // 先校验 SDK 版本再创建 API；版本不匹配直接拒绝，避免混用兼容柜台同名库。
    void start() override {
        if (library_ || request_.market == request_.execution) {
            throw std::logic_error("CTP会话须绑定唯一角色且只能启动一次");
        }
        library_ = std::make_unique<SdkLibrary>(request_.connection.library);
        auto version =
            reinterpret_cast<const char *(*)()>(library_->symbol(request_.market ? market_version : trader_version));
        // 流文件目录按会话独立创建，避免行情与交易共用 .con 文件。
        const char *value = version();
        if (!value || (std::string_view(value) != "6.7.7" && !std::string_view(value).starts_with("6.7.7_"))) {
            throw std::runtime_error("CTP SDK版本不匹配，要求原生6.7.7");
        }
        // 行情 API 用 CreateFtdcMdApi(flow, false, false)：不启用 UDP、不启用组播。
        std::filesystem::create_directories(request_.flow_directory);
        const auto flow = request_.flow_directory.string() + '/';
        if (request_.market) {
            auto create =
                reinterpret_cast<CThostFtdcMdApi *(*)(const char *, bool, bool)>(library_->symbol(market_create));
            market_api_ = create(flow.c_str(), false, false);
            if (!market_api_) {
                // 交易 API 用 THOST_TERT_QUICK 订阅私有与公有流，减少重连时的流水回放量。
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
    // 单写者出队，每轮最多 32 条，让其他会话与超时检查也有机会执行。
    void poll(EventSink &sink) override {
        // 回调队列溢出即判观察失效，不静默丢弃回报。
        if (queue_.dropped()) {
            throw std::runtime_error("CTP回调队列溢出，会话观察失效");
        }
        for (unsigned count = 0; count < 32; ++count) {
            auto event = queue_.pop();
            if (!event) {
                break;
            }
            handle(*event, sink);
        // 登录完成且为交易会话时，按节流间隔发起查询。
        }
        if (logged_in_ && request_.execution && !ready_ && !query_pending_ && now_ns() >= next_query_) {
            query();
        }
    }
    // ready_ 只有查询与订阅都完成后才置位。
    // initialized 是运行器的启动门禁之一，与资金门禁是两回事。
    bool initialized() const override {
        return ready_;
    }
    std::uint32_t trading_day() const override {
        return day_;
    }
    ExecutionChannel *execution() override {
        return execution_.get();
    }
    // Release 会等待 SDK 线程结束；外部启动脚本另设独立进程总超时。
    void stop() override {
        ready_ = false;
        if (execution_) {
            execution_->disconnect();
        }
        // 先注销 SPI 再 Release，避免 SDK 在销毁过程中继续回调。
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
    // 登录字段按 BrokerID、UserID、Password 填充，认证由柜台完成。
    // 登录请求只在连接确认后发出，失败由异常传播而非重试循环。
    void login() {
        CThostFtdcReqUserLoginField row{};
        ctp::assign(row.BrokerID, request_.connection.broker);
        ctp::assign(row.UserID, request_.connection.user);
        ctp::assign(row.Password, request_.connection.password);
        accepted(request_.market ? market_api_->ReqUserLogin(&row, 2) : trader_api_->ReqUserLogin(&row, 2));
    }
    // 前台连接建立后才发登录请求，不能把连接成功当作已登录。
    // 连接事件区分行情前台与交易前台，角色在构造时已固定。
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
    // 登录应答里取交易日、会话号与最大报单引用，供后续报单与对账使用。
    // 登录应答携带 TradingDay、FrontID、SessionID 与 MaxOrderRef。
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
    // 行情会话登录后按合约订阅；交易会话则进入查询流程。
    // 行情订阅按合约逐个发出，订阅回复未到前不把行情计入有效来源。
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
    // 交易会话的查询按阶段推进，避免一次发出大量查询触发流控。
    // 查询节流避免触发柜台流控；查询失败不自动降级为本地推断。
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
    // 分阶段查询资金、持仓与合约，回复统一走 query_response。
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
    // 查询回复先校验请求标识与错误码，再交给 check_account。
    // 查询回复按请求序号匹配，过期回复忽略而不改账户状态。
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
    // 账户核对只建立观察证据，不据此自动开仓或报单。
    // 账户核对只校验字段完整性与有限性，不产生报单或撤单动作。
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
    // 订阅回复确认合约后才把行情纳入有效来源。
    // 订阅回复确认后行情才进入 mux，避免把未确认合约当有效盘口。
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
    // 事件分发：登录、连接、查询、订阅与行情/回报分别落到对应处理函数。
    // 事件分发保持先连接、再登录、再查询/订阅、最后行情回报的顺序。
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
// 工厂返回 Session 接口，上层不感知 CTP 类型。
// 与易达会话并列的可选通道：只改配置切换，不改变上层事件契约。
std::unique_ptr<Session> make_ctp_session(const SessionRequest &request) {
    return std::make_unique<CtpSession>(request);
}
} // namespace option_arb::runtime
