#include "option_arb/runtime/session.hpp"
#include "option_arb/runtime/yd_snapshot.hpp"
#include "option_arb/domain/product_family.hpp"
#include "option_arb/runtime/sdk_library.hpp"
#include "option_arb/adapters/yd/execution_channel.hpp"
#include "option_arb/adapters/yd/market_channel.hpp"
#include "option_arb/adapters/numeric.hpp"
#include "option_arb/infrastructure/gateway.hpp"
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
namespace option_arb::runtime {
namespace {
// 回调线程只投递四种消息到有界队列，策略状态一律在 poll 的单写者线程里改。
enum class Kind { Quote, Order, Trade, CancelError };
// Message 按值复制 SDK 结构，避免回调返回后指针失效；队列容量 1024。
struct Message {
    Kind kind{};
    MonoNs received{};
    int instrument{}, account{};
    YDMarketData quote{};
    YDOrder order{};
    YDTrade trade{};
    YDFailedCancelOrder cancel{};
};
// 同时继承 YDListener 与 YDExtendedListener：前者收行情/订单/成交，后者用于账户代际递增。
class Listener final : public YDListener, public YDExtendedListener {
  public:
    explicit Listener(const ConnectionConfig &connection) : config(connection) {}
    ConnectionConfig config;
    YDExtendedApi *api{};
    // generation 是账户、持仓、订单变化的代际号，快照必须与之匹配才算稳定。
    std::atomic<std::uint64_t> generation{1};
    // 有界队列 1024；溢出会置 dropped，poll 中升级为连接失败，不静默丢弃回报。
    CallbackQueue<Message, 1024> queue;
    // 登录、初始化、追赶、销毁都用原子标志从 SDK 回调线程传回主线程。
    std::atomic<bool> attempted{}, logged_in{}, initialized{}, caught_up{}, destroyed{}, failed{};
    std::atomic<int> error{}, maximum_reference{};
    // 登录请求由SDK要求的回调启动；其余回调只复制数据，不改策略状态。
    void notifyReadyForLogin(bool previous_failure) override {
        // previous_failure 或已有登录尝试时不再重复 login，避免重连风暴。
        if (previous_failure || attempted.exchange(true) ||
            !api->login(config.user.c_str(), config.password.c_str(), config.app_id.c_str(),
                        config.auth_code.c_str())) {
            failed = true;
        }
    }
    // maximum 是柜台给出的最大 OrderRef 上界，适配器从它之后开始分配原生委托号。
    void notifyLogin(int code, int maximum, bool monitor) override {
        error = code;
        maximum_reference = maximum;
        // monitor=true 表示监控会话而非交易会话，本项目不接受。
        logged_in = code == 0 && !monitor;
        if (code || monitor) {
            failed = true;
        }
    }
    // 静态数据（合约、账户、费率）只在此处完成一次；重连不重传静态数据。
    void notifyFinishInit() override {
        initialized = true;
    }
    // 每次登录或重连各触发一次，代表当日流水已追平，此后回报才可作当前证据。
    void notifyCaughtUp() override {
        caught_up = true;
    }
    // startDestroy 两阶段异步销毁的确认点；析构函数是 protected，禁止 delete。
    void notifyAfterApiDestroy() override {
        destroyed = true;
    }
    // 只把交易/行情 TCP 断连、服务器重启与切换视为致命事件，其余事件不误判。
    void notifyEvent(int event) override {
        if (event == YD_AE_TCPTradeDisconnected || event == YD_AE_TCPMarketDataDisconnected ||
            event == YD_AE_ServerRestarted || event == YD_AE_ServerSwitched) {
            error = event;
            failed = true;
        }
    }
    // 扩展持仓变化只推进代际，数值由快照线程主动查询，不在回调里算资金或盈亏。
    void notifyExtendedPosition(const YDExtendedPosition *) override {
        ++generation;
    }
    // 扩展账户结构地址固定、字段变化即回调，这里同样只记代际。
    void notifyExtendedAccount(const YDExtendedAccount *) override {
        ++generation;
    }
    // 行情回调由独立的 TCP 行情线程发起，必须尽快返回，否则可能心跳超时断线。
    void notifyMarketData(const YDMarketData *row) override {
        if (!row) {
            failed = true;
            return;
        }
        // 用 now_ns() 记本地到达时刻；TimeStamp 是交易所切片毫秒，两种时间口径不可混用。
        Message event{};
        event.kind = Kind::Quote;
        event.received = now_ns();
        event.quote = *row;
        queue.push(event);
    }
    // 只复制 YDOrder 与 instrument/account 的 Ref，字段映射在适配器里完成。
    void notifyOrder(const YDOrder *row, const YDInstrument *instrument, const YDAccount *account) override {
        if (!row || !instrument || !account) {
            failed = true;
            return;
        }
        Message event{};
        ++generation;
        event.kind = Kind::Order;
        event.order = *row;
        event.instrument = instrument->InstrumentRef;
        event.account = account->AccountRef;
        queue.push(event);
    }
    // 成交回报可能先于订单回报到达，适配器需允许先建立 OrderRef 映射。
    void notifyTrade(const YDTrade *row, const YDInstrument *, const YDAccount *) override {
        if (!row) {
            failed = true;
            return;
        }
        Message event{};
        ++generation;
        event.kind = Kind::Trade;
        event.trade = *row;
        queue.push(event);
    }
    // 撤单失败回报不可作为策略依赖，仅用于保留预占并转入对账流程。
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
// 一套会话对应一个 SDK 实例；行情与执行可共享同一实例，也可分成两个会话。
class YdSession final : public Session {
  public:
    explicit YdSession(SessionRequest request) : request_(std::move(request)), listener_(request_.connection) {}
    ~YdSession() override {
        stop();
    }
    // 动态加载 yd.so / yd.dll，不把易达头文件口径硬编进编译期，便于换补丁版本。
    void start() override {
        if (library_) {
            throw std::logic_error("会话不能重复启动");
        }
        // SdkLibrary 必须先于监听器与适配器构造，反向析构时最后卸载（成员声明顺序保证）。
        library_ = std::make_unique<SdkLibrary>(request_.connection.library);
        auto version = reinterpret_cast<const char *(*)()>(library_->symbol("getYDVersion"));
        const char *sdk_version = version();
        // 版本四段式 a.b.c.d 中 a 段不同即协议不兼容，这里强校验 1.502.53.98。
        if (!sdk_version || std::string_view(sdk_version) != "1.502.53.98") {
            throw std::runtime_error("易达SDK版本不匹配，要求1.502.53.98");
        }
        // makeYDExtendedApiFromConfig 取扩展接口：本地维护 order/trade/position/account 结构。
        auto create =
            reinterpret_cast<YDExtendedApi *(*)(const char *)>(library_->symbol("makeYDExtendedApiFromConfig"));
        const auto config = sdk_config();
        listener_.api = create(config.c_str());
        // startExtended 同时注册 YDListener 与 YDExtendedListener，之后回调发生在 SDK 线程上。
        if (!listener_.api || !listener_.api->startExtended(&listener_, &listener_)) {
            throw std::runtime_error("易达本地初始化失败");
        }
    }
    // 单写者入口：所有 SDK 回报先出队再翻译成内部事件，避免回调线程改策略状态。
    void poll(EventSink &sink) override {
        // failed 或队列溢出立即断执行通道并抛出，不尝试自动重连或重发。
        if (listener_.failed || listener_.queue.dropped()) {
            if (execution_) {
                execution_->disconnect();
            }
            throw std::runtime_error("易达登录/连接/回调失败，错误码=" + std::to_string(listener_.error.load()));
        }
        // 登录、静态数据完成、流水追平三个标志齐备才 bind；notifyCaughtUp 之后才能安全交易。
        if (!ready_ && listener_.logged_in && listener_.initialized && listener_.caught_up) {
            bind();
        }
        // 每次最多处理32条，让另一个通道及超时检查也有执行机会。
        for (unsigned count = 0; count < 32; ++count) {
            auto event = listener_.queue.pop();
            if (!event) {
                break;
            }
            // 追赶期（ready_ 之前）的消息直接丢弃：历史回报不能当作当前策略持仓或成交证据。
            if (!ready_) {
                continue;
            } // 追赶期不作为当前策略持仓/成交证据。
            std::optional<ExecutionEvent> translated;
            // 行情走行情适配器；易达转发的是交易所前置一档行情，只用于门禁与资金刷新。
            if (event->kind == Kind::Quote && market_) {
                if (auto book = market_->on_quote(event->quote, event->received)) {
                    sink.on_book(*book);
                }
            // 订单/成交/撤单失败统一由执行适配器翻译，保持与 CTP 通道相同的内部事件契约。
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
        // 快照只在回调队列排空后发布，避免回放回报与查询快照交错造成版本错配。
        publish_snapshot(sink);
    }
    // 用柜台 m_pMarketData 的涨跌停价把策略价夹到有效区间；缺行情时返回 nullopt 而不猜边界。
    std::optional<PriceUnits> bounded_price(InstrumentId id, PriceUnits desired) override {
        for (const auto &item : request_.instruments) {
            if (item.spec.instrument != id)
                continue;
            const auto *native = listener_.api->getInstrumentByID(item.symbol.c_str());
            if (!native || !native->m_pMarketData)
                return std::nullopt;
            // 易达用 double 价格，内部换算成 price_scale 尺度下的整数 PriceUnits，避免浮点比较。
            auto lower = adapter::price_units(native->m_pMarketData->LowerLimitPrice, item.spec.price_scale);
            auto upper = adapter::price_units(native->m_pMarketData->UpperLimitPrice, item.spec.price_scale);
            if (!lower || !upper || *lower > *upper)
                return std::nullopt;
            return std::clamp(desired, *lower, *upper);
        }
        return std::nullopt;
    }
    // 从静态数据构造三腿组合规格：期货 + 认购 + 认沽，两腿期权必须同一标的。
    std::optional<ComboSpec> combo_spec() override {
        if (!ready_ || request_.instruments.size() != 3)
            return std::nullopt;
        std::array<ListedContract, 3> contracts{};
        std::array<const YDInstrument *, 3> native{};
        for (std::size_t i = 0; i < 3; ++i) {
            // 第 0 腿必须是期货，第 1/2 腿必须是认购/认沽期权；ProductClass 与 OptionsType 都要核对。
            native[i] = listener_.api->getInstrumentByID(request_.instruments[i].symbol.c_str());
            auto *item = native[i];
            // 涨跌停与行权价都从柜台静态数据换算，不用配置里的历史数值。
            if (!item || !item->m_pProduct || !item->m_pExchange || !item->m_pMarketData ||
                (i == 0 ? item->ProductClass != YD_PC_Futures : item->ProductClass != YD_PC_Options) ||
                (i == 1 && item->OptionsType != YD_OT_CallOption) || (i == 2 && item->OptionsType != YD_OT_PutOption))
                return std::nullopt;
            auto &contract = contracts[i];
            contract.product = item->m_pProduct->ProductID;
            contract.exchange = item->m_pExchange->ExchangeID;
            const auto spec = request_.instruments[i].spec;
            const auto lower = adapter::price_units(item->m_pMarketData->LowerLimitPrice, spec.price_scale);
            const auto upper = adapter::price_units(item->m_pMarketData->UpperLimitPrice, spec.price_scale);
            const auto strike =
                i ? adapter::price_units(item->StrikePrice, spec.price_scale) : std::optional<PriceUnits>(0);
            if (!lower || !upper || !strike)
                return std::nullopt;
            contract.contract = {
                spec,  static_cast<ContractKind>(i), 1, static_cast<std::uint32_t>(item->ExpireDate), *strike, *lower,
                *upper};
        }
        // 认购与认沽的 UnderlyingInstrumentRef 必须一致，否则不构成同一标的的组合。
        if (native[1]->UnderlyingInstrumentRef != native[2]->UnderlyingInstrumentRef)
            return std::nullopt;
        // make_combo 仅生成策略侧规格；未调用 insertCombPositionOrder 或 autoCreateCombPosition。
        return make_combo(product_family(contracts[0].product, contracts[1].product), contracts, day_, 1);
    }
    // 快照请求带 (id, cycle, revision)，回复必须三者匹配才被采纳。
    bool request_snapshot(std::uint64_t id, std::uint64_t cycle, std::uint64_t revision) override {
        if (!ready_ || !snapshot_worker_)
            return false;
        return snapshot_worker_->request({id, cycle, revision});
    }
    // 账户代际由扩展回调递增，用于判定对账证明是否过期。
    std::uint64_t account_generation() const override {
        return listener_.generation.load();
    }
    bool initialized() const override {
        return ready_;
    }
    // 交易日取自柜台 getTradingDay()，日界切换以柜台口径为准。
    std::uint32_t trading_day() const override {
        return day_;
    }
    ExecutionChannel *execution() override {
        return execution_.get();
    }
    // 销毁分两阶段：startDestroy 后等待 notifyAfterApiDestroy，最多 5 秒。
    void stop() override {
        if (!listener_.api) {
            return;
        }
        ready_ = false;
        if (execution_) {
            execution_->disconnect();
        }
        if (snapshot_worker_)
            snapshot_worker_->stop();
        listener_.api->startDestroy();
        // 超时仍未被销毁时强制 _Exit(5)：监听器还被 SDK 线程引用，不能带着未决订单正常退出。
        const auto deadline = now_ns() + 5'000'000'000ULL;
        while (!listener_.destroyed && now_ns() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!listener_.destroyed) {
            // 不允许销毁仍被SDK线程引用的监听器；异常退出不能声明订单已归零。
            std::fputs("ERROR service=option_arb_live component=yd state=shutdown_timeout positions_unverified=true\n",
                       stderr);
            std::fflush(stderr);
            std::_Exit(5);
        }
        listener_.api = nullptr;
    }

  private:
    // 快照先让队列排空，再把查询到的订单/成交翻译成事件，最后交给账户核对。
    void publish_snapshot(EventSink &sink) {
        if (!snapshot_worker_ || !listener_.queue.empty())
            return;
        auto raw = snapshot_worker_->pop();
        if (!raw)
            return;
        if (!raw->error.empty())
            throw std::runtime_error("柜台快照查询失败：" + raw->error);
        auto &snapshot = raw->account;
        // stable 还要叠加代际一致与非失败状态：期间任何账户或订单变化都使证明失效。
        snapshot.stable = snapshot.stable && snapshot.generation == listener_.generation.load() && !listener_.failed;
        for (std::size_t i = 0; i < raw->orders_count; ++i) {
            if (auto event = execution_->on_order(raw->orders[i], raw->instruments[i], raw->account_ref)) {
                if (event->kind != ExecutionEventKind::Order) {
                    snapshot.stable = false;
                    continue;
                }
                snapshot.orders[snapshot.order_count++] = event->update;
            }
        }
        // 查询到的成交若翻译不出 Fill 事件，说明映射冲突，快照判为不稳定。
        for (std::size_t i = 0; i < raw->trades_count; ++i) {
            if (auto event = execution_->on_trade(raw->trades[i])) {
                if (event->kind != ExecutionEventKind::Fill) {
                    snapshot.stable = false;
                    continue;
                }
                snapshot.trades[snapshot.trade_count++] = event->fill;
            }
        }
        sink.on_snapshot(snapshot);
    }
    // 上行协议当前硬编码 TCP；UDP/XTCP 分支未实现，改动需同时处理「无回报不可重发」。
    std::string sdk_config() const {
        const auto &connection = request_.connection;
        // ConnectTCPMarketData 与 ReceiveUDPMarketData 互斥：UDP 组播口在所有易达柜台均关闭，必须为 no。
        return "TradingServerIP=" + connection.endpoint + "\nTradingServerPort=" + std::to_string(connection.port) +
               "\nTradingProtocol=TCP\nTradingServerTimeout=10\nTCPTradingCPUID=-1\nConnectTCPMarketData=" +
               // RecalcMode=off 表示不让 API 本地重算保证金与盈亏，账户口径完全依赖主动快照查询。
               (request_.market ? "yes" : "no") +
               // TCPMarketDataTimeout=10 走 select 模式、CPU 近零；CPUID=-1 表示不绑核，席位也用 YD_CS_Any。
               "\nTCPMarketDataTimeout=10\nTCPMarketDataCPUID=-1\nReceiveUDPMarketData=no\nRecalcMode=off\nTimerCPUID=-"
               "1\n";
    }
    // bind 只在三标志齐备后执行一次：校验账户、交易日、合约元数据，再建适配器与快照线程。
    void bind() {
        auto &api = *listener_.api;
        // 当前实现要求显式配置的默认资金账户且必须是 getAccount(0)，不隐式选择账户。
        const auto *account = api.getAccountByID(request_.connection.investor.c_str());
        if (!account || api.getAccountCount() < 1 || account != api.getAccount(0)) {
            throw std::runtime_error("易达当前适配器要求显式配置默认资金账户，账户不匹配");
        }
        const auto day = api.getTradingDay();
        if (day < 20000101 || day > 20991231) {
            throw std::runtime_error("易达交易日无效");
        }
        day_ = static_cast<std::uint32_t>(day);
        // 行情与执行可指向同一 API 实例，但各自有独立的适配器与通道身份。
        if (request_.market) {
            market_transport_ = std::make_unique<yd::ApiMarketTransport>(api);
            market_ = std::make_unique<yd::MarketAdapter>(FeedIdentity{101, 1}, 1, *market_transport_);
        }
        if (request_.execution) {
            transport_ = std::make_unique<yd::ApiTransport>(api);
            execution_ = std::make_unique<yd::ExecutionAdapter>(201, request_.account, 1, *transport_);
        }
        // 合约元数据必须与本地配置一致：交易所、乘数、最小变动价位，任一不符即拒绝启动。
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
        // activate 传入柜台 SessionID、最大 OrderRef、账户 Ref、交易日与固定 UserRef=718。
        if (execution_) {
            execution_->activate(api.getSessionID(), listener_.maximum_reference, account->AccountRef, day_, 718);
        }
        // 逐合约订阅；易达 RecalcMode 自动订阅不推 notifyMarketData，显式订阅才能收行情回调。
        if (market_) {
            for (const auto &item : request_.instruments) {
                if (!market_->subscribe(item.spec.instrument)) {
                    throw std::runtime_error("易达行情订阅本地拒绝");
                }
            }
        }
        // 快照线程仅覆盖 3 腿以内的合约集合，用于订单、成交、持仓与资金核对。
        if (execution_ && request_.instruments.size() <= 3) {
            std::vector<std::pair<InstrumentId, const YDInstrument *>> bindings;
            for (const auto &item : request_.instruments)
                bindings.emplace_back(item.spec.instrument, api.getInstrumentByID(item.symbol.c_str()));
            snapshot_worker_ = std::make_unique<YdSnapshotWorker>(api, *account, std::move(bindings), request_.account,
                                                                  listener_.generation);
        }
        // ready_ 置位后才把回调队列里的消息当作当前证据。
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
    std::unique_ptr<YdSnapshotWorker> snapshot_worker_;
    std::uint32_t day_{};
    bool ready_{};
};
} // namespace
// 工厂返回 Session 接口，上层不感知易达 SDK 的具体类型。
std::unique_ptr<Session> make_yd_session(const SessionRequest &request) {
    return std::make_unique<YdSession>(request);
}
} // namespace option_arb::runtime
