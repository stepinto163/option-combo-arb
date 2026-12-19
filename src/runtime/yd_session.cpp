#include "option_arb/runtime/session.hpp"
#include "option_arb/runtime/sdk_library.hpp"
#include "option_arb/adapters/yd/execution_channel.hpp"
#include "option_arb/adapters/yd/market_channel.hpp"
#include "option_arb/adapters/numeric.hpp"
#include "option_arb/infrastructure/gateway.hpp"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
namespace option_arb::runtime {
namespace {
enum class Kind { Quote, Order, Trade, CancelError };
struct Message {
    Kind kind{};
    MonoNs received{};
    int instrument{}, account{};
    YDMarketData quote{};
    YDOrder order{};
    YDTrade trade{};
    YDFailedCancelOrder cancel{};
};
class Listener final : public YDListener {
  public:
    explicit Listener(const ConnectionConfig &connection) : config(connection) {}
    ConnectionConfig config;
    YDApi *api{};
    CallbackQueue<Message, 1024> queue;
    std::atomic<bool> attempted{}, logged_in{}, initialized{}, caught_up{}, destroyed{}, failed{};
    std::atomic<int> error{}, maximum_reference{};
    // 登录请求由SDK要求的回调启动；其余回调只复制数据，不改策略状态。
    void notifyReadyForLogin(bool previous_failure) override {
        if (previous_failure || attempted.exchange(true) ||
            !api->login(config.user.c_str(), config.password.c_str(), config.app_id.c_str(),
                        config.auth_code.c_str())) {
            failed = true;
        }
    }
    void notifyLogin(int code, int maximum, bool monitor) override {
        error = code;
        maximum_reference = maximum;
        logged_in = code == 0 && !monitor;
        if (code || monitor) {
            failed = true;
        }
    }
    void notifyFinishInit() override {
        initialized = true;
    }
    void notifyCaughtUp() override {
        caught_up = true;
    }
    void notifyAfterApiDestroy() override {
        destroyed = true;
    }
    void notifyEvent(int event) override {
        if (event == YD_AE_TCPTradeDisconnected || event == YD_AE_TCPMarketDataDisconnected ||
            event == YD_AE_ServerRestarted || event == YD_AE_ServerSwitched) {
            error = event;
            failed = true;
        }
    }
    void notifyMarketData(const YDMarketData *row) override {
        if (!row) {
            failed = true;
            return;
        }
        Message event{};
        event.kind = Kind::Quote;
        event.received = now_ns();
        event.quote = *row;
        queue.push(event);
    }
    void notifyOrder(const YDOrder *row, const YDInstrument *instrument, const YDAccount *account) override {
        if (!row || !instrument || !account) {
            failed = true;
            return;
        }
        Message event{};
        event.kind = Kind::Order;
        event.order = *row;
        event.instrument = instrument->InstrumentRef;
        event.account = account->AccountRef;
        queue.push(event);
    }
    void notifyTrade(const YDTrade *row, const YDInstrument *, const YDAccount *) override {
        if (!row) {
            failed = true;
            return;
        }
        Message event{};
        event.kind = Kind::Trade;
        event.trade = *row;
        queue.push(event);
    }
    void notifyFailedCancelOrder(const YDFailedCancelOrder *row, const YDExchange *, const YDAccount *) override {
        if (!row) {
            failed = true;
            return;
        }
        Message event{};
        event.kind = Kind::CancelError;
        event.cancel = *row;
        queue.push(event);
    }
};
class YdSession final : public Session {
  public:
    explicit YdSession(SessionRequest request) : request_(std::move(request)), listener_(request_.connection) {}
    ~YdSession() override {
        stop();
    }
    void start() override {
        if (library_) {
            throw std::logic_error("会话不能重复启动");
        }
        library_ = std::make_unique<SdkLibrary>(request_.connection.library);
        auto version = reinterpret_cast<const char *(*)()>(library_->symbol("getYDVersion"));
        const char *sdk_version = version();
        if (!sdk_version || std::string_view(sdk_version) != "1.502.53.98") {
            throw std::runtime_error("易达SDK版本不匹配，要求1.502.53.98");
        }
        auto create = reinterpret_cast<YDApi *(*)(const char *)>(library_->symbol("makeYDApiFromConfig"));
        const auto config = sdk_config();
        listener_.api = create(config.c_str());
        if (!listener_.api || !listener_.api->start(&listener_)) {
            throw std::runtime_error("易达本地初始化失败");
        }
    }
    void poll(EventSink &sink) override {
        if (listener_.failed || listener_.queue.dropped()) {
            if (execution_) {
                execution_->disconnect();
            }
            throw std::runtime_error("易达登录/连接/回调失败，错误码=" + std::to_string(listener_.error.load()));
        }
        if (!ready_ && listener_.logged_in && listener_.initialized && listener_.caught_up) {
            bind();
        }
        // 每次最多处理32条，让另一个通道及超时检查也有执行机会。
        for (unsigned count = 0; count < 32; ++count) {
            auto event = listener_.queue.pop();
            if (!event) {
                break;
            }
            if (!ready_) {
                continue;
            } // 追赶期不作为当前策略持仓/成交证据。
            std::optional<ExecutionEvent> translated;
            if (event->kind == Kind::Quote && market_) {
                if (auto book = market_->on_quote(event->quote, event->received)) {
                    sink.on_book(*book);
                }
            } else if (execution_) {
                if (event->kind == Kind::Order) {
                    translated = execution_->on_order(event->order, event->instrument, event->account);
                }
                if (event->kind == Kind::Trade) {
                    translated = execution_->on_trade(event->trade);
                }
                if (event->kind == Kind::CancelError) {
                    translated = execution_->on_cancel_error(event->cancel);
                }
                if (translated) {
                    sink.on_execution(*translated);
                }
            }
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
        if (!listener_.api) {
            return;
        }
        ready_ = false;
        if (execution_) {
            execution_->disconnect();
        }
        listener_.api->startDestroy();
        const auto deadline = now_ns() + 5'000'000'000ULL;
        while (!listener_.destroyed && now_ns() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!listener_.destroyed) {
            // 不允许销毁仍被SDK线程引用的监听器；启动器仅观察，退出不会留下本次委托。
            std::fputs("ERROR service=option_arb_live component=yd state=shutdown_timeout orders_sent=0\n", stderr);
            std::fflush(stderr);
            std::_Exit(5);
        }
        listener_.api = nullptr;
    }

  private:
    std::string sdk_config() const {
        const auto &connection = request_.connection;
        return "TradingServerIP=" + connection.endpoint + "\nTradingServerPort=" + std::to_string(connection.port) +
               "\nTradingProtocol=TCP\nTradingServerTimeout=10\nTCPTradingCPUID=-1\nConnectTCPMarketData=" +
               (request_.market ? "yes" : "no") +
               "\nTCPMarketDataTimeout=10\nTCPMarketDataCPUID=-1\nReceiveUDPMarketData=no\nRecalcMode=off\nTimerCPUID=-"
               "1\n";
    }
    void bind() {
        auto &api = *listener_.api;
        const auto *account = api.getAccountByID(request_.connection.investor.c_str());
        if (!account || api.getAccountCount() < 1 || account != api.getAccount(0)) {
            throw std::runtime_error("易达当前适配器要求显式配置默认资金账户，账户不匹配");
        }
        const auto day = api.getTradingDay();
        if (day < 20000101 || day > 20991231) {
            throw std::runtime_error("易达交易日无效");
        }
        day_ = static_cast<std::uint32_t>(day);
        if (request_.market) {
            market_transport_ = std::make_unique<yd::ApiMarketTransport>(api);
            market_ = std::make_unique<yd::MarketAdapter>(FeedIdentity{101, 1}, 1, *market_transport_);
        }
        if (request_.execution) {
            transport_ = std::make_unique<yd::ApiTransport>(api);
            execution_ = std::make_unique<yd::ExecutionAdapter>(201, request_.account, 1, *transport_);
        }
        for (const auto &item : request_.instruments) {
            const auto *native = api.getInstrumentByID(item.symbol.c_str());
            if (!native || !native->m_pExchange || item.exchange != native->m_pExchange->ExchangeID ||
                native->Multiple != static_cast<int>(item.spec.multiplier) ||
                adapter::price_units(native->Tick, item.spec.price_scale) != item.spec.tick_size) {
                throw std::runtime_error("易达合约不存在或配置与服务器合约元数据不一致：" + item.symbol);
            }
            if (market_) {
                market_->add_instrument(item.spec, *native);
            }
            if (execution_) {
                execution_->add_instrument(item.spec, *native);
            }
        }
        if (execution_) {
            execution_->activate(api.getSessionID(), listener_.maximum_reference, account->AccountRef, day_, 718);
        }
        if (market_) {
            for (const auto &item : request_.instruments) {
                if (!market_->subscribe(item.spec.instrument)) {
                    throw std::runtime_error("易达行情订阅本地拒绝");
                }
            }
        }
        ready_ = true;
    }
    SessionRequest request_;
    // 反向析构：先结束API与适配器使用，再卸载动态库。
    std::unique_ptr<SdkLibrary> library_;
    Listener listener_;
    std::unique_ptr<yd::ApiTransport> transport_;
    std::unique_ptr<yd::ExecutionAdapter> execution_;
    std::unique_ptr<yd::ApiMarketTransport> market_transport_;
    std::unique_ptr<yd::MarketAdapter> market_;
    std::uint32_t day_{};
    bool ready_{};
};
} // namespace
std::unique_ptr<Session> make_yd_session(const SessionRequest &request) {
    return std::make_unique<YdSession>(request);
}
} // namespace option_arb::runtime
