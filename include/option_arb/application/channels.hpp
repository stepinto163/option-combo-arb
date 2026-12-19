#pragma once
#include "option_arb/application/trading_port.hpp"
#include <thread>

namespace option_arb {
using ChannelId = std::uint32_t;
// 下单接口与行情接口独立；SDK对象和协议字段不进入策略引擎。
class ExecutionChannel {
  public:
    virtual ~ExecutionChannel() = default;
    virtual ChannelId id() const noexcept = 0;
    virtual std::uint32_t account() const noexcept = 0;
    virtual bool ready() const noexcept = 0;
    virtual SubmitResult submit(const OutboundOrder &order) = 0;
    virtual SubmitResult cancel(OrderKey order) = 0;
};
// 订阅与下单是两种端口，行情对象可以来自另一柜台或独立行情服务。
class MarketDataChannel {
  public:
    virtual ~MarketDataChannel() = default;
    virtual ChannelId id() const noexcept = 0;
    virtual bool subscribe(InstrumentId instrument) = 0;
};
enum class ExecutionEventKind { Order, Fill, CancelRejected, Fault };
struct ExecutionEvent {
    ChannelId channel{};
    ExecutionEventKind kind{ExecutionEventKind::Fault};
    OrderKey order{};
    OrderUpdate update{};
    TradeFill fill{};
    int error{};
};
// 与PortfolioEngine共用一个账户写者；本类不另造资金余额或账本。
class ExecutionRouter final : public TradingPort {
  public:
    ExecutionRouter(std::uint32_t account, TradingPort &observer);
    void add(ExecutionChannel &channel);
    void bind(std::uint32_t strategy_id, ChannelId channel);
    bool can_submit(std::size_t count, const ActionContext &context) noexcept override;
    SubmitResult submit(const OutboundOrder &order, const ActionContext &context) override;
    SubmitResult cancel(OrderKey order, const ActionContext &context) override;
    bool accepts(ChannelId source, OrderKey order) const noexcept;
    bool halted() const noexcept {
        return halted_;
    }
    void decision(const Decision &value, const ActionContext &context) noexcept override;
    void verify(ComboState state, const ActionContext &context) noexcept override;
    void transition(ComboState state, const ActionContext &context) noexcept override;
    void alert(const char *reason, const ActionContext &context) noexcept override;

  private:
    struct Pin {
        OrderKey key{};
        ExecutionChannel *channel{};
    };
    ExecutionChannel *channel(ChannelId id) const noexcept;
    const Pin *pin(OrderKey key) const noexcept;
    bool owner() const noexcept;
    std::thread::id owner_;
    std::uint32_t account_;
    TradingPort &observer_;
    std::array<ExecutionChannel *, 8> channels_{};
    std::array<ExecutionChannel *, 16> routes_{};
    std::array<Pin, order_capacity> pins_{};
    std::size_t used_{};
    bool halted_{};
};
// 行情选择器只接收完整Book；不把不同来源的档位拼起来。
class MarketDataMux final {
  public:
    static constexpr std::size_t instrument_capacity = 4096;
    MarketDataMux();
    Book select(InstrumentId instrument, FeedIdentity feed, std::uint32_t day, std::uint64_t clock_epoch, MonoNs now);
    std::optional<Book> accept(const Book &source);

  private:
    struct Slot {
        FeedIdentity feed{};
        std::uint64_t source_sequence{};
        std::uint64_t output_sequence{};
        std::int64_t exchange_ns{};
        MonoNs selected_ns{};
        MonoNs received_ns{};
        std::uint32_t day{};
        std::uint64_t clock_epoch{};
    };
    std::thread::id owner_;
    std::array<Slot, instrument_capacity> slots_{};
};
} // namespace option_arb
