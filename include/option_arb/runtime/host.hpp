#pragma once
#include "option_arb/runtime/session.hpp"
namespace option_arb::runtime {
struct RuntimeStatus {
    bool sessions_initialized{}, route_bound{}, observed_all{}, complete{};
    std::uint32_t trading_day{};
    std::uint64_t received_books{}, current_books{}, execution_events{};
};
// 编排层只拥有连接与内存观察状态；此入口不提供自动发单或模拟恢复证明。
class RuntimeHost final : private EventSink, private TradingPort {
  public:
    RuntimeHost(RuntimeConfig config, SessionFactory factory);
    ~RuntimeHost();
    void start(MonoNs now);
    RuntimeStatus step(MonoNs now);
    void stop();
    const RuntimeStatus &status() const {
        return status_;
    }

  private:
    void on_book(const Book &book) override;
    void on_execution(const ExecutionEvent &event) override;
    SubmitResult submit(const OutboundOrder &, const ActionContext &) override {
        return SubmitResult::NotSent;
    }
    SubmitResult cancel(OrderKey, const ActionContext &) override {
        return SubmitResult::NotSent;
    }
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
    std::array<MonoNs, 65> last_received_{};
    MonoNs started_{}, observation_started_{};
    bool started_flag_{}, stopped_{};
};
} // namespace option_arb::runtime
