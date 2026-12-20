#pragma once
#include "option_arb/application/channels.hpp"
#include <ThostFtdcTraderApi.h>
#include <string>

namespace option_arb::ctp {
struct Event;
class OrderTransport {
  public:
    virtual ~OrderTransport() = default;
    virtual int insert(CThostFtdcInputOrderField &order, int request) = 0;
    virtual int cancel(CThostFtdcInputOrderActionField &order, int request) = 0;
};
class ApiTransport final : public OrderTransport {
  public:
    explicit ApiTransport(CThostFtdcTraderApi &api) : api_(api) {}
    int insert(CThostFtdcInputOrderField &order, int request) override {
        return api_.ReqOrderInsert(&order, request);
    }
    int cancel(CThostFtdcInputOrderActionField &order, int request) override {
        return api_.ReqOrderAction(&order, request);
    }

  private:
    CThostFtdcTraderApi &api_;
};
struct ExecutionIdentity {
    ChannelId channel{};
    std::uint32_t account{};
    std::uint64_t logical_session{};
    std::string broker;
    std::string investor;
    std::string user;
};
class ExecutionAdapter final : public ExecutionChannel {
  public:
    ExecutionAdapter(ExecutionIdentity identity, OrderTransport &transport);
    void add_instrument(InstrumentSpec spec, std::string_view symbol, std::string_view exchange);
    void activate(int front, int native_session, std::uint64_t max_reference, std::uint32_t day,
                  std::uint64_t connection_epoch = 1);
    std::optional<ExecutionEvent> consume(const Event &event);
    void disconnect() noexcept {
        ready_ = false;
    }
    ChannelId id() const noexcept override {
        return identity_.channel;
    }
    std::uint32_t account() const noexcept override {
        return identity_.account;
    }
    bool ready() const noexcept override {
        return ready_;
    }
    SubmitResult submit(const OutboundOrder &order) override;
    SubmitResult cancel(OrderKey order) override;
    std::optional<ExecutionEvent> on_order(const CThostFtdcOrderField &order);
    std::optional<ExecutionEvent> on_trade(const CThostFtdcTradeField &trade);
    std::optional<ExecutionEvent> on_insert_error(const CThostFtdcInputOrderField &input, int error);
    std::optional<ExecutionEvent> on_cancel_error(std::string_view reference, int front, int session, int error);

  private:
    struct Instrument {
        InstrumentSpec spec{};
        char symbol[81]{};
        char exchange[9]{};
        std::uint32_t exchange_id{};
    };
    struct Binding {
        OutboundOrder order{};
        const Instrument *instrument{};
        char reference[13]{};
        char system_id[21]{};
        bool terminal{};
    };
    void check_owner() const;
    Binding *find(std::string_view reference);
    const Instrument *instrument(InstrumentId id) const;
    ExecutionEvent fault(OrderKey key, int error);
    ExecutionIdentity identity_;
    OrderTransport &transport_;
    std::thread::id owner_;
    std::array<Instrument, 64> instruments_{};
    std::array<Binding, order_capacity> orders_{};
    std::size_t instrument_count_{};
    std::size_t order_count_{};
    std::uint64_t connection_epoch_{};
    int front_{};
    int session_{};
    int request_{};
    std::uint64_t next_ref_{};
    std::uint32_t day_{};
    bool ready_{};
};
} // namespace option_arb::ctp
