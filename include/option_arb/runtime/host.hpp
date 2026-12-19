#pragma once
#include "option_arb/runtime/live_trading.hpp"
namespace option_arb::runtime {
struct RuntimeStatus {
    bool sessions_initialized{}, route_bound{}, observed_all{}, complete{};
    TradingStatus trading;
    std::uint32_t trading_day{};
    std::uint64_t received_books{}, current_books{}, execution_events{};
};
// 单线程编排连接、行情、真实回报和对账完成事件；查询由会话后台线程执行。
class RuntimeHost final : private EventSink, private TradingPort {
  public:
    RuntimeHost(RuntimeConfig config, SessionFactory factory, RuntimeLog log = {});
    ~RuntimeHost();
    void start(MonoNs now);
    RuntimeStatus step(MonoNs now);
    void stop();
    ControlReply control(const ControlCommand &command, MonoNs now);
    std::optional<ControlReply> control_progress();
    ManagementSnapshot management_snapshot() const;
    void publish_terminal(ManagementBridge &bridge);
    const RuntimeStatus &status() const { return status_; }

  private:
    void on_book(const Book &book) override;
    void on_execution(const ExecutionEvent &event) override;
    void on_snapshot(const BrokerSnapshot &snapshot) override;
    SubmitResult submit(const OutboundOrder &, const ActionContext &) override { return SubmitResult::NotSent; }
    SubmitResult cancel(OrderKey, const ActionContext &) override { return SubmitResult::NotSent; }
    void verify(ComboState, const ActionContext &) noexcept override {}
    void transition(ComboState, const ActionContext &) noexcept override {}
    void alert(const char *, const ActionContext &) noexcept override {}
    RuntimeConfig config_;
    SessionFactory factory_;
    std::vector<std::unique_ptr<Session>> sessions_;
    Session *market_{};
    Session *execution_{};
    ExecutionRouter router_;
    MarketDataMux mux_;
    RuntimeStatus status_;
    RuntimeLog log_;
    std::unique_ptr<LiveTrading> trading_;
    std::array<MonoNs, 65> last_received_{};
    MonoNs started_{}, observation_started_{}, event_time_{};
    bool started_flag_{}, stopped_{};
};
} // namespace option_arb::runtime
