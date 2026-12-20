#pragma once

#include "option_arb/domain/pricing.hpp"

namespace option_arb {

// 应用层输出契约：适配器依赖此接口，不依赖ComboEngine的状态实现。
enum class ComboState { Idle, Opening, RepairingOpen, CancelingOpen, VerifyingOpen, Holding, Closing, VerifyingFlat };
const char* name(ComboState state);
struct ActionContext {
    MonoNs time{};
    std::uint64_t event_sequence{};
    std::uint64_t cycle{};
    std::uint64_t policy_version{};
    std::uint64_t ledger_revision{};
    QuoteVector quotes{};
    std::uint32_t strategy_id{};
    std::uint64_t fee_version{};
};

struct OutboundOrder {
    OrderRequest request;
    InstrumentId instrument{};
    Side side{};
    OpenClose open_close{};
};

enum class DecisionKind { OpenCheck, CloseCheck, RepairCheck, RepairSubmit, Exit, ThresholdChanged, AccountEntry, AccountReduction };
enum class ExitReason {
    Manual, Spread, OpeningTimeout, RepairSpread, RepairLimit, RepairQuotes, RepairExecution,
    OrderBudget, SubmissionFailure, OrderRejected, RiskPermission, AccountRisk, AccountStop, Schedule
};

// 定长决策证据：复用触发分支的估值与参数，核心不格式化文本、不分配报告内存。
struct Decision {
    DecisionKind kind{};
    Direction direction{};
    Valuation valuation{};
    PriceUnits threshold{};
    PriceUnits previous_threshold{};
    ExitReason exit_reason{ExitReason::Manual};
    MonoNs deadline{};
    unsigned schedule_second{};
    unsigned observations{};
    unsigned repairs{};
    unsigned repair_limit{};
    // 已用、冻结、本地预占、新增预占、权益、上限基点；账户金额单位为分。
    std::array<std::int64_t, 6> account{};
};

// 同步调用只返回提交结果；回报必须在调用结束后作为独立事件进入核心。
class TradingPort {
public:
    virtual ~TradingPort() = default;
    virtual bool can_submit(std::size_t, const ActionContext&) noexcept { return true; }
    virtual void decision(const Decision&, const ActionContext&) noexcept {}
    virtual SubmitResult submit(const OutboundOrder& order, const ActionContext& context) = 0;
    virtual SubmitResult cancel(OrderKey order, const ActionContext& context) = 0;
    virtual void verify(ComboState phase, const ActionContext& context) noexcept = 0;
    virtual void transition(ComboState state, const ActionContext& context) noexcept = 0;
    virtual void alert(const char* reason, const ActionContext& context) noexcept = 0;
};

}
