#pragma once

#include "option_arb/application/combo_engine.hpp"
#include <span>

namespace option_arb {

inline constexpr std::size_t candidate_capacity = 15;
inline constexpr std::size_t index_capacity = 3;
inline constexpr std::int64_t max_money_units = 1'000'000'000'000;

struct SessionTime {
    std::uint32_t trading_day{};
    unsigned second_of_day{};
    MonoNs mono_ns{};
};

struct PortfolioPolicy {
    SimulationChoice acknowledgement{};
    // 支持完整年度的离线日历；切日仍逐日核对，不在区间中途重置持仓。
    std::array<std::uint32_t, 366> trading_days{};
    std::size_t day_count{};
    std::uint32_t account{};
    std::uint64_t session{};
    std::uint64_t clock_epoch{};
    unsigned max_active_combos{};
    unsigned utilization_limit_bps{};
    MonoNs funds_freshness_ns{};
    unsigned submit_budget_per_day{};
    unsigned cancel_budget_per_day{};
    unsigned morning_open{};
    unsigned morning_close{};
    unsigned afternoon_open{};
    unsigned close{};
    unsigned last_open{};
    unsigned strike_step_points{};
    std::array<unsigned, 3> relaxation_seconds{};
    std::array<int, 4> exit_threshold_tenths{};
    unsigned force_exit_second{};
    unsigned final_exit_second{};
    // 默认保留第二日定时退出；离线对照可关闭，价差阈值和资金风控仍生效。
    bool scheduled_exit_enabled{true};
};

struct CandidateConfig {
    ComboSpec spec;
    QuotePolicy quotes;
    ExecutionPolicy execution;
    std::int64_t margin_reservation{};
    Prices close_yesterday_fees{};
};

// 金额采用分；margin_used及frozen_open不得包含同一份金额两次。
// reflected_cycles明确指出哪些本地预算已包含在上述柜台仿真金额中。
struct AccountFunds {
    std::uint32_t trading_day{};
    std::uint64_t sequence{};
    MonoNs received_ns{};
    std::int64_t equity{};
    std::int64_t margin_used{};
    std::int64_t frozen_open{};
    bool complete{};
    std::array<std::uint64_t, candidate_capacity> reflected_cycles{};
    std::size_t reflected_count{};
};

// 可选入场筛选只读取完整内存快照；实现不得执行I/O或等待外部服务。
struct OpeningTerms {
    PriceUnits open_threshold{};
    PriceUnits exit_threshold{};
};

class OpeningFilter {
public:
    virtual ~OpeningFilter() = default;
    // 动态模式同时提供开仓经济门槛和本笔固定退出目标；缺样本时不授权。
    virtual bool dynamic_terms_enabled() const noexcept { return false; }
    virtual std::optional<OpeningTerms> terms(const CandidateConfig&, Direction, SessionTime) const noexcept {
        return std::nullopt;
    }
    virtual bool allow(const CandidateConfig&, Direction, const Valuation&, SessionTime) const noexcept = 0;
};

class PortfolioEngine final : private TradingPort {
public:
    PortfolioEngine(PortfolioPolicy policy, std::span<const CandidateConfig> candidates, TradingPort& port, const OpeningFilter* opening_filter = nullptr);
    Result on_book(const Book& book, SessionTime time);
    // 批次全部候选更新后才选优；原单事件入口保持不变。
    Result on_books(std::span<const Book> books, SessionTime time);
    Result on_future_trade(std::uint32_t underlying, PriceUnits price, SessionTime time);
    Result on_funds(const AccountFunds& funds, SessionTime time, bool select_opening = true);
    Result on_fill(const TradeFill& fill, SessionTime time);
    Result on_update(const OrderUpdate& update, SessionTime time);
    Result on_verification(std::size_t candidate, const SimulatedVerification& proof, SessionTime time);
    Result roll_day(SessionTime time, std::span<const SimulatedVerification> proofs, std::uint64_t fee_version);
    void advance(SessionTime time);
    void stop(SessionTime time, ExitReason reason = ExitReason::AccountStop);
    // 适配层重估空闲候选预算；不覆盖已锁定周期的预占身份。
    Result update_opening_reservation(std::size_t index, std::int64_t amount, Quantities target);
    Result resume(SessionTime time);
    // 人工暂停只禁止新组合，不撤销已有仓位的补齐与风险处置权限。
    void pause_openings(bool paused);
    void set_observing(bool observing);
    void cancel_active_orders(SessionTime time);
    void request_manual_exit(SessionTime time);
    const ComboEngine& candidate(std::size_t index) const;
    std::size_t candidate_count() const { return count_; }
    std::size_t active_count() const;
    std::int64_t unreflected_margin() const;
    bool reduce_only() const { return reduce_only_; }
    bool final_exit_incomplete() const { return final_incomplete_; }
    Gate gate() const { return ledger_.gate(); }
    PriceUnits atm(std::uint32_t underlying) const;
    SessionTime time() const { return time_; }
    const OrderLedger& ledger() const { return ledger_; }
    std::uint64_t reservation_token(std::size_t index) const;

private:
    struct Entry {
        CandidateConfig config;
        std::unique_ptr<ComboEngine> engine;
        std::int64_t reserved_margin{};
        std::size_t opened_day{};
        std::optional<PriceUnits> locked_exit_threshold;
    };
    struct IndexSelection {
        std::uint32_t underlying{};
        PriceUnits atm{};
        std::uint32_t scale{};
    };
    void enter_time(SessionTime time);
    bool funds_fresh() const;
    bool over_limit(std::int64_t extra = 0) const;
    bool trading_session() const;
    void reconcile_locks();
    void apply_schedule();
    // 账户风险先阻止新增敞口，再按有效估值选择减仓对象。
    void manage_risk(bool select_liquidation = true);
    void suspend_openings();
    std::size_t select_liquidation_candidate();
    void request_account_reduction(std::size_t selected);
    // 同一标的只授予一个候选开仓权；资金预占发生在授权之前。
    void select_candidates();
    bool underlying_locked(std::uint32_t underlying) const;
    std::size_t select_opening_candidate(const IndexSelection& selection) const;
    void authorize_candidate(std::size_t index);
    std::size_t owner(OrderKey key) const;
    void fail(const char* message);
    bool can_submit(std::size_t count, const ActionContext& context) noexcept override;
    SubmitResult submit(const OutboundOrder& order, const ActionContext& context) override;
    SubmitResult cancel(OrderKey order, const ActionContext& context) override;
    void verify(ComboState phase, const ActionContext& context) noexcept override;
    void transition(ComboState state, const ActionContext& context) noexcept override;
    void alert(const char* message, const ActionContext& context) noexcept override;
    void decision(const Decision& decision, const ActionContext& context) noexcept override;
    PortfolioPolicy policy_;
    TradingPort& port_;
    const OpeningFilter* opening_filter_{};
    OrderLedger ledger_;
    std::array<Entry, candidate_capacity> entries_{};
    std::size_t count_{};
    std::array<IndexSelection, index_capacity> indices_{};
    std::size_t index_count_{};
    SessionTime time_{};
    std::size_t day_index_{};
    AccountFunds funds_{};
    std::uint64_t last_reduction_sequence_{};
    unsigned submissions_{};
    unsigned cancellations_{};
    bool openings_paused_{};
    bool observing_{};
    bool reduce_only_{};
    bool final_incomplete_{};
    bool in_port_call_{};
};

}
