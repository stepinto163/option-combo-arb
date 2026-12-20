#pragma once
#include "option_arb/application/channels.hpp"
#include <ydApi.h>

namespace option_arb::yd {
class OrderTransport {
  public:
    virtual ~OrderTransport() = default;
    virtual bool insert(YDInputOrder &order, const YDInstrument *instrument) = 0;
    virtual bool cancel(YDCancelOrder &order, const YDExchange *exchange) = 0;
};
class ApiTransport final : public OrderTransport {
  public:
    explicit ApiTransport(YDApi &api) : api_(api) {}
    bool insert(YDInputOrder &order, const YDInstrument *instrument) override {
        return api_.insertOrder(&order, instrument);
    }
    bool cancel(YDCancelOrder &order, const YDExchange *exchange) override {
        return api_.cancelOrder(&order, exchange);
    }

  private:
    YDApi &api_;
};
// 仅在所属交易核心线程调用。SDK监听器复制原始回报入队，再由核心调用on_*。
class ExecutionAdapter final : public ExecutionChannel {
  public:
    ExecutionAdapter(ChannelId channel, std::uint32_t account, std::uint64_t logical_session,
                     OrderTransport &transport);
    void add_instrument(InstrumentSpec spec, const YDInstrument &instrument);
    void activate(int native_session, int max_order_ref, int account_ref, std::uint32_t day, int user_ref);
    void disconnect() noexcept {
        ready_ = false;
    }
    ChannelId id() const noexcept override {
        return id_;
    }
    std::uint32_t account() const noexcept override {
        return account_;
    }
    bool ready() const noexcept override {
        return ready_;
    }
    SubmitResult submit(const OutboundOrder &order) override;
    SubmitResult cancel(OrderKey order) override;
    std::optional<ExecutionEvent> on_order(const YDOrder &order, int instrument_ref, int account_ref);
    std::optional<ExecutionEvent> on_trade(const YDTrade &trade);
    std::optional<ExecutionEvent> on_cancel_error(const YDFailedCancelOrder &error);

  private:
    struct Instrument {
        InstrumentSpec spec{};
        const YDInstrument *native{};
        std::uint32_t exchange{};
    };
    struct Binding {
        OutboundOrder order{};
        const Instrument *instrument{};
        int native_ref{};
        YDSysOrderID system_id{};
        YDLongOrderSysID long_system_id{};
        bool terminal{};
    };
    Binding *find(int native_ref);
    const Instrument *instrument(InstrumentId id) const;
    ExecutionEvent fault(OrderKey key, int code);
    void check_owner() const;
    ChannelId id_;
    std::uint32_t account_;
    std::uint64_t session_;
    OrderTransport &transport_;
    std::thread::id owner_;
    std::array<Instrument, 64> instruments_{};
    std::array<Binding, order_capacity> orders_{};
    std::size_t instrument_count_{};
    std::size_t order_count_{};
    int native_session_{};
    int next_ref_{};
    int account_ref_{};
    int user_ref_{};
    std::uint32_t day_{};
    bool ready_{};
};
// SDK前置行情确为一档；只填一档，不对其声明Level-2能力。
Book market_book(const YDMarketData &source, InstrumentSpec spec, FeedIdentity identity, std::uint64_t sequence,
                 std::uint64_t clock_epoch, MonoNs received);
} // namespace option_arb::yd
