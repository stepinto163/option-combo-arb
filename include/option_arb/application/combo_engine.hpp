#pragma once

#include "option_arb/domain/order_ledger.hpp"
#include "option_arb/application/trading_port.hpp"
#include "option_arb/application/reconciliation.hpp"
#include <memory>

namespace option_arb {

enum class SimulationChoice { Unspecified, ExplicitSimulationOnly, BrokerReconciled };
enum class LimitPolicy { Unspecified, TopOfBookOnly, ConfiguredDepth };

struct ExecutionPolicy {
    SimulationChoice acknowledgement{};
    LimitPolicy limit_policy{};
    std::uint64_t version{};
    PriceUnits open_threshold{};
    PriceUnits repair_threshold{};
    PriceUnits exit_threshold{};
    MonoNs opening_timeout{};
    MonoNs observation_timeout{};
    MonoNs cancel_timeout{};
    MonoNs exit_timeout{};
    MonoNs verification_timeout{};
    unsigned max_repairs{};
    unsigned max_close_rounds{};
    unsigned submit_budget{};
    unsigned cancel_budget{};
    // 退出锁定、零成交也可撤改：仅仿真假设，不代表D05已获生产确认。
    bool reprice_zero_fill{};
    Prices open_fee_per_lot{};
    Prices close_fee_per_lot{};
};

// 明确为脚本化仿真证据；四类查询分别标记完整，不能用于证明真实CTP的原子快照。
struct SimulatedVerification {
    std::uint64_t cycle{};
    std::uint64_t ledger_revision{};
    std::uint32_t trading_day{};
    bool orders_complete{};
    bool trades_complete{};
    bool positions_complete{};
    bool funds_complete{};
    Quantities signed_positions{};
    std::size_t active_orders{};
    bool unknown_orders{};
};

class ComboEngine final {
public:
    ComboEngine(ComboSpec spec, QuotePolicy quotes, ExecutionPolicy execution,
                std::uint32_t account, std::uint64_t session, TradingPort& port,
                OrderLedger* shared_ledger = nullptr, std::uint32_t strategy_id = 0);
    Result on_book(const Book& book, MonoNs now);
    // 离线同时间标签批次：所有相关盘口写入后仅驱动一次，不伪造批次内顺序。
    Result on_books(std::span<const Book> books, MonoNs now);
    Result on_fill(const TradeFill& fill, MonoNs now);
    Result on_update(const OrderUpdate& update, MonoNs now);
    Result on_cancel_failure(OrderKey order, MonoNs now);
    Result on_verification(const SimulatedVerification& proof, MonoNs now);
    // 真实接入禁止调用仿真证明；只有独立柜台校验成功才能启动或释放组合锁。
    Result on_broker_verification(const BrokerVerification& proof, MonoNs now);
    void on_risk(bool allow_open, MonoNs now, ExitReason reason = ExitReason::RiskPermission);
    void request_exit(MonoNs now, ExitReason reason = ExitReason::Manual, unsigned schedule_second = 0);
    void advance(MonoNs now);
    // 内部开仓门禁仅限制新组合；用户暂停使用独立的观察模式。
    void pause_openings(bool paused) {
        openings_paused_ = paused;
    }
    // 观察模式继续记账和核对，但不自动报单、撤单；人工撤平仍可执行。
    void set_observing(bool observing) { observing_ = observing; }
    bool observing() const { return observing_; }
    void cancel_active_orders(MonoNs now);
    void authorize_open(bool allowed, MonoNs now);
    void evaluate_open(MonoNs now);
    // 动态选优指定方向，避免获准方向与核心再次选向不一致；目标在开仓时固定。
    void evaluate_selected_open(Direction direction, PriceUnits open_threshold, PriceUnits exit_threshold, MonoNs now);
    Result set_idle_target(Quantities target);
    void set_exit_threshold(PriceUnits threshold, MonoNs now);
    Result roll_simulated_day(std::uint32_t next_day, const SimulatedVerification& proof,
                              Prices close_yesterday_fees, std::uint64_t fee_version, MonoNs now);
    std::optional<std::int64_t> unrealized_minor_units(MonoNs now) const;
    ComboState state() const { return state_; }
    Gate gate() const { return ledger_.gate(); }
    bool locked() const { return locked_; }
    bool exit_requested() const { return exit_requested_; }
    bool opening_permitted() const { return risk_permitted_; }
    std::uint64_t cycle() const { return cycle_; }
    std::uint64_t revision() const { return revision_; }
    std::int64_t fees() const { return fees_; }
    Quantities positions() const;
    Quantities reservations(bool closing) const;
    const OrderLedger& ledger() const { return ledger_; }
    const QuoteCalculator& quotes() const { return quotes_; }
    ActionContext context() const;

private:
    class EventGuard {
    public:
        EventGuard(ComboEngine& engine, MonoNs now);
        ~EventGuard();
    private:
        ComboEngine& engine_;
    };
    void tick(MonoNs now);
    MonoNs deadline(MonoNs duration) const;
    void set_state(ComboState state);
    void fail(const char* reason);
    // 事件入口只负责分派；各阶段保持原有回报、撤单及对账顺序。
    void drive(bool new_quote);
    void observe_execution();
    void evaluate_idle(bool new_quote);
    void advance_opening(bool new_quote);
    void submit_repair_after_cancel();
    void observe_incomplete_opening();
    void refresh_verification();
    void evaluate_holding_exit();
    void advance_closing(bool new_quote);
    void begin_open(Direction direction);
    void begin_exit(ExitReason reason = ExitReason::Manual, MonoNs trigger_deadline = 0, unsigned schedule_second = 0);
    void explain_check(DecisionKind kind, Direction direction, const Valuation& valuation, PriceUnits threshold);
    void begin_close();
    void verify_state(ComboState state);
    void send_orders(bool closing, const Quantities& quantity, const Prices& prices);
    void cancel_orders(bool closing);
    bool outstanding(bool closing) const;
    Quantity fills(bool closing, std::size_t leg) const;
    bool targets_filled() const;
    bool any_position() const;
    bool current_order(const OrderRecord& order, bool closing) const;

    // 单组合离线模式自有账本；账户模式共享账本，仍由同一事件线程修改。
    std::unique_ptr<OrderLedger> owned_ledger_;
    OrderLedger& ledger_;
    QuoteCalculator quotes_;
    ExecutionPolicy policy_;
    TradingPort& port_;
    std::uint32_t account_;
    std::uint64_t session_;
    std::uint32_t strategy_id_{};
    std::uint64_t identity_base_{};
    OpenClose close_offset_{OpenClose::CloseToday};
    Prices yesterday_fees_{};
    std::uint64_t fee_version_{};
    ComboState state_{ComboState::Idle};
    Direction direction_{Direction::SellSynthetic};
    // 一轮组合各有三条开/平意图；重报属于原意图，不另建目标数量。
    std::array<IntentId, leg_count> open_intents_{};
    std::array<IntentId, leg_count> close_intents_{};
    // 三腿序号向量用于识别新的有效观察，不以回调次数代替快照次数。
    QuoteVector observed_{};
    MonoNs now_{};
    // 阶段超时与整个退出超时分别管理；对账等待不能冒充平仓完成。
    MonoNs phase_deadline_{};
    MonoNs close_deadline_{};
    std::uint64_t sequence_{};
    std::uint64_t cycle_{};
    // 账本版本改变后，旧版本对账证明失效。
    std::uint64_t revision_{};
    std::uint64_t requested_revision_{};
    std::uint64_t next_order_{1};
    unsigned observations_{};
    unsigned repairs_{};
    unsigned close_rounds_{};
    unsigned submits_{};
    unsigned cancels_{};
    std::int64_t fees_{};
    bool risk_permitted_{};
    bool broker_startup_verified_{};
    // 组合锁表示该生命周期尚未核对结束，并非线程互斥锁或保证金。
    bool locked_{};
    bool openings_paused_{};
    bool observing_{};
    bool manual_exit_{};
    bool manual_cancel_{};
    bool exit_requested_{};
    bool closing_cancel_{};
    bool processing_{};
};

}
