#include "option_arb/adapters/yd/execution_channel.hpp"
#include "option_arb/adapters/yd/market_channel.hpp"
#include "option_arb/adapters/numeric.hpp"
#include "option_arb/domain/order_ledger.hpp"
#include "option_arb/infrastructure/gateway.hpp"
#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <set>
#include <thread>

using namespace option_arb;
namespace {
MonoNs now_ns() {
    return static_cast<MonoNs>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}
constexpr MonoNs second = 1'000'000'000;
enum class NativeKind { Order, Trade, CancelError, Quote, Position };
struct NativeEvent {
    NativeKind kind{};
    int instrument_ref{};
    int account_ref{};
    YDOrder order{};
    YDTrade trade{};
    YDFailedCancelOrder cancel{};
    YDMarketData quote{};
    int position_date{};
    int position_direction{};
    int position{};
};
class Listener final : public YDListener, public YDExtendedListener {
  public:
    YDExtendedApi *api{};
    std::string auth;
    CallbackQueue<NativeEvent, 1024> events;
    std::atomic<bool> attempted{}, login_ok{}, initialized{}, caught_up{}, disconnected{}, destroyed{};
    std::atomic<int> login_error{}, max_reference{};
    std::array<const YDInstrument *, 6> instruments{};
    std::size_t count{};
    void notifyReadyForLogin(bool failed) override {
        if (failed || attempted.exchange(true) || !api->login("001", "001", "yd_dev_1.0", auth.c_str())) {
            disconnected = true;
        }
    }
    void notifyLogin(int error, int maximum, bool monitor) override {
        login_error = error;
        max_reference = maximum;
        login_ok = error == 0 && !monitor;
        if (error || monitor)
            disconnected = true;
    }
    void notifyEvent(int event) override {
        if (event == YD_AE_TCPTradeDisconnected || event == YD_AE_ServerRestarted || event == YD_AE_ServerSwitched) {
            disconnected = true;
        }
    }
    void notifyFinishInit() override {
        for (int index = 0; index < api->getInstrumentCount() && count < instruments.size(); ++index) {
            const auto *item = api->getInstrument(index);
            if (item->ProductClass == YD_PC_Futures && std::string_view(item->InstrumentID).starts_with("cu")) {
                instruments[count++] = item;
            }
        }
        initialized = true;
    }
    void position(const YDExtendedPosition *value) {
        if (!value || !value->getAccount() || !value->getInstrument())
            return;
        NativeEvent event{};
        event.kind = NativeKind::Position;
        event.instrument_ref = value->getInstrument()->InstrumentRef;
        event.account_ref = value->getAccount()->AccountRef;
        event.position_date = value->PositionDate;
        event.position_direction = value->PositionDirection;
        event.position = value->Position;
        events.push(event);
    }
    void notifyCaughtUp() override {
        // 基线在流水追赶完成后建立；不把初始化时的空持仓当作真实基线。
        for (std::size_t index = 0; index < count; ++index) {
            for (const int date : {YD_PSD_Today, YD_PSD_History}) {
                for (const int side : {YD_PD_Long, YD_PD_Short}) {
                    position(
                        api->getExtendedPosition(date, side, YD_HF_Speculation, instruments[index], nullptr, true));
                }
            }
        }
        caught_up = true;
    }
    void notifyExtendedPosition(const YDExtendedPosition *value) override {
        position(value);
    }
    void notifyOrder(const YDOrder *row, const YDInstrument *instrument, const YDAccount *account) override {
        NativeEvent event{};
        event.kind = NativeKind::Order;
        event.order = *row;
        event.instrument_ref = instrument->InstrumentRef;
        event.account_ref = account->AccountRef;
        events.push(event);
    }
    void notifyTrade(const YDTrade *row, const YDInstrument *instrument, const YDAccount *account) override {
        NativeEvent event{};
        event.kind = NativeKind::Trade;
        event.trade = *row;
        event.instrument_ref = instrument->InstrumentRef;
        event.account_ref = account->AccountRef;
        events.push(event);
    }
    void notifyFailedCancelOrder(const YDFailedCancelOrder *row, const YDExchange *, const YDAccount *) override {
        NativeEvent event{};
        event.kind = NativeKind::CancelError;
        event.cancel = *row;
        events.push(event);
    }
    void notifyMarketData(const YDMarketData *row) override {
        NativeEvent event{};
        event.kind = NativeKind::Quote;
        event.instrument_ref = row->InstrumentRef;
        event.quote = *row;
        events.push(event);
    }
    void notifyAfterApiDestroy() override {
        destroyed = true;
    }
};
class Observer final : public TradingPort {
  public:
    SubmitResult submit(const OutboundOrder &, const ActionContext &) override {
        return SubmitResult::NotSent;
    }
    SubmitResult cancel(OrderKey, const ActionContext &) override {
        return SubmitResult::NotSent;
    }
    void verify(ComboState, const ActionContext &) noexcept override {}
    void transition(ComboState, const ActionContext &) noexcept override {}
    void alert(const char *, const ActionContext &) noexcept override {}
};
struct Candidate {
    const YDInstrument *instrument{};
    InstrumentSpec spec{};
    YDMarketData quote{};
    std::array<int, 4> positions{};
    std::array<bool, 4> observed{};
    std::set<std::pair<int, int>> pending;
    MonoNs quote_received{};
    bool empty() const {
        if (!pending.empty())
            return false;
        for (std::size_t index = 0; index < positions.size(); ++index) {
            if (!observed[index] || positions[index] != 0)
                return false;
        }
        return true;
    }
};
class Exercise final {
  public:
    explicit Exercise(Listener &listener)
        : listener_(listener), transport_(*listener.api), adapter_(1, 1, 1, transport_), router_(1, observer_),
          market_transport_(*listener.api), market_({2, 1}, 1, market_transport_) {
        for (std::size_t index = 0; index < listener_.count; ++index) {
            auto &candidate = candidates_[index];
            candidate.instrument = listener_.instruments[index];
            const auto tick = adapter::price_units(candidate.instrument->Tick, 10);
            if (!tick)
                throw std::runtime_error("测试合约价格尺度不支持");
            candidate.spec = {static_cast<InstrumentId>(index + 1), 10, *tick,
                              static_cast<std::uint32_t>(candidate.instrument->Multiple), 1};
            market_.add_instrument(candidate.spec, *candidate.instrument);
            if (!market_.subscribe(candidate.spec.instrument))
                throw std::runtime_error("测试行情订阅未发出");
        }
    }
    ~Exercise() noexcept {
        if (!complete_ && !cleaned_) {
            try {
                cleanup();
            } catch (...) {
                std::cout << "EXECUTION_CLEANUP unresolved=1\n";
            }
        }
    }
    bool run() {
        const auto deadline = now_ns() + 70 * second;
        while (now_ns() < deadline && !listener_.disconnected && !listener_.events.dropped()) {
            drain();
            if (!selected_)
                choose();
            else
                advance();
            if (complete_ || failed_)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!complete_)
            cleanup();
        std::cout << "EXECUTION_RESULT completed=" << complete_ << " cancel_verified=" << cancel_verified_
                  << " own_fills=" << ledger_.fill_count() << " own_net=" << net()
                  << " broker_flat=" << (selected_ && selected_->empty()) << " orders=" << ledger_.order_count()
                  << " cancels=" << cancels_ << " dropped=" << listener_.events.dropped()
                  << " disconnected=" << listener_.disconnected << '\n';
        return complete_ && cancel_verified_ && net() == 0 && selected_->empty();
    }

  private:
    void drain() {
        while (const auto event = listener_.events.pop()) {
            for (auto &candidate : candidates_) {
                if (!candidate.instrument || candidate.instrument->InstrumentRef != event->instrument_ref)
                    continue;
                if (event->kind == NativeKind::Quote) {
                    const auto normalized = market_.on_quote(event->quote, now_ns());
                    if (!normalized || normalized->bid_count == 0 || normalized->ask_count == 0)
                        continue;
                    candidate.quote = event->quote;
                    candidate.quote_received = now_ns();
                } else if (event->kind == NativeKind::Order) {
                    if (event->account_ref != listener_.api->getMyAccount()->AccountRef)
                        continue;
                    const auto key = std::make_pair(event->order.SessionID, event->order.OrderRef);
                    if (event->order.OrderStatus == YD_OS_Accepted || event->order.OrderStatus == YD_OS_Queuing)
                        candidate.pending.insert(key);
                    else
                        candidate.pending.erase(key);
                } else if (event->kind == NativeKind::Position) {
                    if (event->account_ref != listener_.api->getMyAccount()->AccountRef)
                        continue;
                    const auto index = static_cast<std::size_t>((event->position_date == YD_PSD_History ? 2 : 0) +
                                                                (event->position_direction == YD_PD_Short ? 1 : 0));
                    candidate.positions[index] = event->position;
                    candidate.observed[index] = true;
                }
            }
            if (!selected_)
                continue;
            std::optional<ExecutionEvent> translated;
            if (event->kind == NativeKind::Order)
                translated = adapter_.on_order(event->order, event->instrument_ref, event->account_ref);
            if (event->kind == NativeKind::Trade)
                translated = adapter_.on_trade(event->trade);
            if (event->kind == NativeKind::CancelError)
                translated = adapter_.on_cancel_error(event->cancel);
            if (translated)
                apply(*translated);
        }
    }
    void choose() {
        for (auto &candidate : candidates_) {
            if (!candidate.instrument || !candidate.empty() || now_ns() - candidate.quote_received > 2 * second)
                continue;
            const auto &quote = candidate.quote;
            const auto *item = candidate.instrument;
            if (!(quote.BidPrice > 0 && quote.AskPrice > quote.BidPrice && quote.BidVolume > 0 && quote.AskVolume > 0 &&
                  item->Tick > 0 && quote.LowerLimitPrice > 0 && quote.UpperLimitPrice > quote.LowerLimitPrice))
                continue;
            const auto tick = adapter::price_units(item->Tick, 10);
            if (!tick)
                continue;
            selected_ = &candidate;
            spec_ = candidate.spec;
            adapter_.add_instrument(spec_, *item);
            const auto *account = listener_.api->getMyAccount();
            std::cout << "EXECUTION_SESSION native=" << listener_.api->getSessionID()
                      << " maximum_reference=" << listener_.max_reference << " account_ref=" << account->AccountRef
                      << " day=" << listener_.api->getTradingDay() << '\n';
            adapter_.activate(listener_.api->getSessionID(), listener_.max_reference, account->AccountRef,
                              static_cast<std::uint32_t>(listener_.api->getTradingDay()),
                              static_cast<int>(now_ns() % 1'000'000'000 + 1));
            router_.add(adapter_);
            router_.bind(0, 1);
            if (ledger_.add_intent({1, 1, 1, spec_.instrument, Side::Buy, OpenClose::Open, 1}) != Result::Applied ||
                ledger_.add_intent({2, 1, 1, spec_.instrument, Side::Sell, OpenClose::CloseToday, 1}) !=
                    Result::Applied) {
                failed_ = true;
                return;
            }
            std::cout << "EXECUTION_SELECTED instrument=" << item->InstrumentID
                      << " baseline_flat=1 trading_day=" << listener_.api->getTradingDay()
                      << " quote_day=" << quote.TradingDay << " bid=" << quote.BidPrice << " ask=" << quote.AskPrice
                      << " session=" << listener_.api->getSessionID() << '\n';
            send(Side::Buy, OpenClose::Open, quote.BidPrice - 20 * item->Tick);
            phase_ = Phase::Passive;
            return;
        }
    }
    void send(Side side, OpenClose offset, double price) {
        const auto &quote = selected_->quote;
        price = std::max(quote.LowerLimitPrice, std::min(price, quote.UpperLimitPrice));
        const auto units = adapter::price_units(price, spec_.price_scale);
        if (!units || ledger_.order_count() >= 4) {
            failed_ = true;
            return;
        }
        active_ = {1, 1, ledger_.order_count() + 1};
        OutboundOrder order{
            {active_, offset == OpenClose::Open ? 1ULL : 2ULL, *units, 1}, spec_.instrument, side, offset};
        if (ledger_.reserve(order.request) != Result::Applied) {
            failed_ = true;
            return;
        }
        const auto submitted = router_.submit(order, {});
        ledger_.submit_result(active_, submitted);
        std::cout << "EXECUTION_SUBMIT reference=" << active_.reference
                  << " side=" << (side == Side::Buy ? "buy" : "sell")
                  << " offset=" << (offset == OpenClose::Open ? "open" : "close_today") << " quantity=1 price=" << price
                  << " local_result=" << static_cast<int>(submitted) << '\n';
        if (submitted != SubmitResult::AcceptedLocally)
            failed_ = true;
        phase_started_ = now_ns();
    }
    void cancel(OrderKey key) {
        if (ledger_.request_cancel(key) != Result::Applied)
            return;
        const auto result = router_.cancel(key, {});
        ++cancels_;
        std::cout << "EXECUTION_CANCEL reference=" << key.reference << " local_result=" << static_cast<int>(result)
                  << '\n';
        if (result != SubmitResult::AcceptedLocally)
            failed_ = true;
    }
    void apply(const ExecutionEvent &event) {
        if (!router_.accepts(event.channel, event.order)) {
            failed_ = true;
            return;
        }
        Result result = Result::Invalid;
        if (event.kind == ExecutionEventKind::Order) {
            result = ledger_.update(event.update);
            std::cout << "EXECUTION_ORDER reference=" << event.order.reference << " state=" << name(event.update.state)
                      << " cumulative=" << event.update.cumulative_fill << " error=" << event.error << '\n';
        } else if (event.kind == ExecutionEventKind::Fill) {
            result = ledger_.fill(event.fill);
            std::cout << "EXECUTION_TRADE reference=" << event.order.reference
                      << " trade_id=" << event.fill.key.reference << " quantity=" << event.fill.quantity
                      << " price=" << event.fill.price / 10.0 << '\n';
        } else if (event.kind == ExecutionEventKind::CancelRejected) {
            result = ledger_.cancel_failed(event.order);
            std::cout << "EXECUTION_CANCEL_ERROR reference=" << event.order.reference << " error=" << event.error
                      << '\n';
        }
        if (result != Result::Applied && result != Result::Duplicate && result != Result::Stale)
            failed_ = true;
        // 订单累计成交可先到；等待独立成交回报补齐期间门禁为Recovering，不能误判永久失败。
        if (ledger_.gate() == Gate::Halted)
            failed_ = true;
    }
    Quantity net() const {
        Quantity quantity{};
        for (std::size_t index = 0; index < ledger_.fill_count(); ++index) {
            const auto &fill = ledger_.fill_at(index);
            quantity += fill.side == Side::Buy ? fill.quantity : -fill.quantity;
        }
        return quantity;
    }
    void close() {
        send(Side::Sell, OpenClose::CloseToday, selected_->quote.BidPrice - 2 * selected_->instrument->Tick);
        phase_ = Phase::Closing;
    }
    void advance() {
        const auto *order = ledger_.order(active_);
        if (!order || now_ns() - phase_started_ > 18 * second) {
            failed_ = true;
            return;
        }
        if (ledger_.gate() != Gate::Trading)
            return;
        if (phase_ == Phase::Passive) {
            if (order->filled == 1)
                close();
            else if (order->state == OrderState::Working) {
                cancel(active_);
                phase_ = Phase::Canceling;
            }
        } else if (phase_ == Phase::Canceling) {
            if (order->filled == 1)
                close();
            else if (order->state == OrderState::Canceled && order->reported_fill == 0 &&
                     now_ns() - phase_started_ > second) {
                cancel_verified_ = true;
                send(Side::Buy, OpenClose::Open, selected_->quote.AskPrice + 2 * selected_->instrument->Tick);
                phase_ = Phase::Opening;
            }
        } else if (phase_ == Phase::Opening && order->filled == 1) {
            close();
        } else if (phase_ == Phase::Closing && order->filled == 1 && net() == 0 && selected_->empty()) {
            complete_ = true;
        }
        if (order->state == OrderState::Rejected)
            failed_ = true;
    }
    void cleanup() {
        cleaned_ = true;
        // 只处理本次映射中的订单，不使用全账户撤单；未知状态不重复开仓。
        for (std::size_t index = 0; index < ledger_.order_count(); ++index) {
            const auto &order = ledger_.order_at(index);
            if (order.state == OrderState::Working || order.state == OrderState::PartFilled ||
                order.state == OrderState::PendingSubmit) {
                cancel(order.request.key);
            }
        }
        const auto deadline = now_ns() + 10 * second;
        bool closing_sent = phase_ == Phase::Closing;
        while (selected_ && !listener_.disconnected && now_ns() < deadline) {
            drain();
            bool outstanding = false;
            for (std::size_t index = 0; index < ledger_.order_count(); ++index)
                outstanding |= ledger_.reserved(ledger_.order_at(index)) != 0;
            if (!outstanding && net() == 1 && !closing_sent && ledger_.gate() == Gate::Trading) {
                close();
                closing_sent = true;
            }
            if (!outstanding && net() == 0 && selected_->empty())
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    enum class Phase { Passive, Canceling, Opening, Closing };
    Listener &listener_;
    yd::ApiTransport transport_;
    yd::ExecutionAdapter adapter_;
    Observer observer_;
    ExecutionRouter router_;
    yd::ApiMarketTransport market_transport_;
    yd::MarketAdapter market_;
    OrderLedger ledger_;
    std::array<Candidate, 6> candidates_{};
    Candidate *selected_{};
    InstrumentSpec spec_{};
    OrderKey active_{};
    Phase phase_{Phase::Passive};
    MonoNs phase_started_{};
    unsigned cancels_{};
    bool cancel_verified_{};
    bool complete_{};
    bool failed_{};
    bool cleaned_{};
};
} // namespace
int main(int argc, char **argv) {
    if (argc != 2 || std::string_view(argv[1]) != "--execute-public-demo") {
        std::cerr << "仅用于公开测试环境：显式传入 --execute-public-demo；最多一手铜合约。\n";
        return 2;
    }
    std::cout << std::unitbuf;
    auto listener = std::make_unique<Listener>();
    if (!std::getline(std::cin, listener->auth) || listener->auth.empty())
        return 2;
    // 固定供应商公开端点和账号；不接受私人账户或生产服务器参数。
    const char *config =
        "TradingServerIP=118.190.175.212\nTradingServerPort=41600\nTradingProtocol=TCP\n"
        "TradingServerTimeout=10\nTCPTradingCPUID=-1\nConnectTCPMarketData=yes\nTCPMarketDataTimeout=10\n"
        "TCPMarketDataCPUID=-1\nReceiveUDPMarketData=no\nRecalcMode=off\nTimerCPUID=-1\n";
    listener->api = makeYDExtendedApiFromConfig(config);
    if (!listener->api || !listener->api->startExtended(listener.get(), listener.get()))
        return 3;
    const auto deadline = now_ns() + 35 * second;
    while (!listener->caught_up && !listener->disconnected && now_ns() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::cout << "EXECUTION_INIT login=" << listener->login_ok << " error=" << listener->login_error
              << " initialized=" << listener->initialized << " caught_up=" << listener->caught_up << '\n';
    bool success = false;
    try {
        if (listener->login_ok && listener->caught_up && !listener->disconnected && !listener->events.dropped()) {
            Exercise exercise(*listener);
            success = exercise.run();
        }
    } catch (const std::exception &error) {
        std::cout << "EXECUTION_FAILURE " << error.what() << '\n';
    }
    listener->api->startDestroy();
    const auto destroy_deadline = now_ns() + 5 * second;
    while (!listener->destroyed && now_ns() < destroy_deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::cout << "EXECUTION_DESTROY completed=" << listener->destroyed << '\n';
    if (!listener->destroyed)
        std::_Exit(5);
    return success ? 0 : 4;
}
