#pragma once
#include "option_arb/application/combo_engine.hpp"
#include "option_arb/runtime/management.hpp"
#include "option_arb/runtime/session.hpp"
#include <functional>
namespace option_arb::runtime {
using RuntimeLog = std::function<void(const std::string &)>;
struct TradingStatus {
    unsigned orders{}, cancels{}, fills{}, verifications{};
    bool startup_verified{}, complete{};
};
// 自动测试控制与真实三腿核心共用同一对账、路由和回报入口；不触碰仿真证明。
class LiveTrading final : private TradingPort {
  public:
    LiveTrading(const RuntimeConfig &config, Session &session, ExecutionRouter &router, RuntimeLog log, MonoNs started);
    void on_book(const Book &book, MonoNs now);
    void on_execution(const ExecutionEvent &event, MonoNs now);
    void on_snapshot(const BrokerSnapshot &snapshot, MonoNs now);
    void advance(MonoNs now);
    void cancel_known_orders();
    ControlReply control(const ControlCommand &command, MonoNs now);
    std::optional<ControlReply> control_progress();
    ManagementSnapshot management_snapshot() const;
    void publish_terminal(ManagementBridge &bridge);
    const TradingStatus &status() const { return status_; }

  private:
    enum class Phase { Startup, Passive, Canceling, Canceled, Opening, Holding, Closing, Flat, Complete };
    const OrderLedger &ledger() const;
    Quantities positions() const;
    std::uint64_t cycle() const;
    std::uint64_t revision() const;
    bool needs_snapshot() const;
    void request_snapshot(MonoNs now);
    bool funds_ready(MonoNs now) const;
    void advance_execution(MonoNs now);
    void place(Side side, OpenClose offset, PriceUnits desired, MonoNs now);
    void cancel_active(MonoNs now);
    void trace(const std::string &detail);
    bool can_submit(std::size_t count, const ActionContext &context) noexcept override;
    SubmitResult submit(const OutboundOrder &order, const ActionContext &context) override;
    SubmitResult cancel(OrderKey key, const ActionContext &context) override;
    void verify(ComboState, const ActionContext &) noexcept override { verification_requested_ = true; }
    void transition(ComboState, const ActionContext &) noexcept override {}
    void alert(const char *, const ActionContext &) noexcept override { failed_ = true; }
    std::array<OrderRecord, order_capacity> published_orders_{};
    std::size_t published_order_count_{}, published_fill_count_{};
    ManagementSnapshot funds_snapshot_{};
    ControlCommand pending_control_{};
    std::array<OrderKey, order_capacity> control_targets_{};
    std::size_t control_target_count_{};
    bool openings_paused_{};
    RuntimeConfig config_;
    Session &session_;
    ExecutionRouter &router_;
    RuntimeLog log_;
    std::unique_ptr<OrderLedger> execution_ledger_;
    std::unique_ptr<ComboEngine> engine_;
    TradingStatus status_;
    std::array<InstrumentId, 3> instruments_{};
    std::optional<Book> quote_;
    Phase phase_{Phase::Startup};
    OrderKey active_{};
    std::uint64_t revision_{}, next_snapshot_{1}, pending_snapshot_{}, verified_generation_{};
    MonoNs started_{}, phase_started_{}, requested_at_{}, verified_at_{}, next_snapshot_time_{};
    double available_{}, required_funds_{};
    unsigned batch_remaining_{};
    bool proof_ready_{}, verification_requested_{}, stopping_{}, failed_{};
};
} // namespace option_arb::runtime
