#include "option_arb/application/combo_engine.hpp"
#include <algorithm>
#include <stdexcept>

namespace option_arb {
namespace {
// 兼容旧的一档配置，但同时限制其信号可见档数，禁止深档信号绕过执行约束。
QuotePolicy executable_quote_policy(QuotePolicy quotes, const ExecutionPolicy& execution) {
    if (execution.limit_policy == LimitPolicy::TopOfBookOnly) {
        quotes.depth_limit = 1;
    }
    return quotes;
}
}

const char* name(ComboState state) {
    switch (state) {
    case ComboState::Idle: return "idle";
    case ComboState::Opening: return "opening";
    case ComboState::RepairingOpen: return "repairing_open";
    case ComboState::CancelingOpen: return "canceling_open";
    case ComboState::VerifyingOpen: return "verifying_open";
    case ComboState::Holding: return "holding";
    case ComboState::Closing: return "closing";
    case ComboState::VerifyingFlat: return "verifying_flat";
    }
    throw std::logic_error("未知组合状态");
}

ComboEngine::ComboEngine(ComboSpec spec, QuotePolicy quotes, ExecutionPolicy execution,
                         std::uint32_t account, std::uint64_t session, TradingPort& port,
                         OrderLedger* shared_ledger, std::uint32_t strategy_id)
    : owned_ledger_(shared_ledger == nullptr ? std::make_unique<OrderLedger>() : nullptr),
      ledger_(shared_ledger == nullptr ? *owned_ledger_ : *shared_ledger),
      quotes_(spec, executable_quote_policy(quotes, execution)), policy_(execution), port_(port), account_(account), session_(session),
      strategy_id_(strategy_id), identity_base_(static_cast<std::uint64_t>(strategy_id) << 32) {
    if (strategy_id > 15 || (shared_ledger != nullptr && strategy_id == 0)) {
        throw std::invalid_argument("共享账本必须使用1到15的独立策略身份");
    }
    next_order_ = identity_base_ + 1;
    fee_version_ = execution.version;
    if (account == 0 || session == 0 || (execution.acknowledgement != SimulationChoice::ExplicitSimulationOnly &&
         execution.acknowledgement != SimulationChoice::BrokerReconciled) ||
        (execution.limit_policy != LimitPolicy::TopOfBookOnly && execution.limit_policy != LimitPolicy::ConfiguredDepth) ||
        execution.version == 0 ||
        execution.open_threshold < 0 || execution.open_threshold > max_price ||
        execution.repair_threshold < 0 || execution.repair_threshold > max_price ||
        execution.exit_threshold < -max_price || execution.exit_threshold > max_price ||
        execution.max_repairs > 16 || execution.max_close_rounds == 0 || execution.max_close_rounds > 16 ||
        execution.submit_budget < 3 || execution.submit_budget > 96 ||
        execution.cancel_budget == 0 || execution.cancel_budget > 96) {
        throw std::invalid_argument("必须显式提供有效的组合执行策略配置");
    }
    for (const auto timeout : {execution.opening_timeout, execution.observation_timeout, execution.cancel_timeout,
                               execution.exit_timeout, execution.verification_timeout}) {
        if (timeout == 0 || timeout > std::numeric_limits<MonoNs>::max() / 4) {
            throw std::invalid_argument("仿真等待时间必须有限且非零");
        }
    }
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        if (execution.open_fee_per_lot[leg] < 0 || execution.open_fee_per_lot[leg] > 1'000'000 ||
            execution.close_fee_per_lot[leg] < 0 || execution.close_fee_per_lot[leg] > 1'000'000) {
            throw std::invalid_argument("仿真费用超出有界整数范围");
        }
    }
}

ComboEngine::EventGuard::EventGuard(ComboEngine& engine, MonoNs now) : engine_(engine) {
    (void)engine.ledger_.gate();
    if (engine.processing_) {
        throw std::logic_error("同步提交期间不得重入组合核心，适配器必须排队回报");
    }
    if (now < engine.now_) {
        throw std::invalid_argument("组合单调时钟不能倒退");
    }
    const auto longest_wait = std::max({engine.policy_.opening_timeout, engine.policy_.observation_timeout,
                                       engine.policy_.cancel_timeout, engine.policy_.exit_timeout,
                                       engine.policy_.verification_timeout});
    if (now > std::numeric_limits<MonoNs>::max() - longest_wait) {
        throw std::invalid_argument("虚拟时间没有足够范围容纳配置的截止时间");
    }
    engine.processing_ = true;
    ++engine.sequence_;
    try {
        engine.tick(now);
    } catch (...) {
        engine.processing_ = false;
        throw;
    }
}

ComboEngine::EventGuard::~EventGuard() { engine_.processing_ = false; }

ActionContext ComboEngine::context() const {
    return {now_, sequence_, cycle_, policy_.version, revision_, quotes_.vector(), strategy_id_, fee_version_};
}

MonoNs ComboEngine::deadline(MonoNs duration) const {
    if (duration > std::numeric_limits<MonoNs>::max() - now_) {
        throw std::overflow_error("虚拟截止时间溢出");
    }
    return now_ + duration;
}

void ComboEngine::set_state(ComboState state) {
    if (state_ != state) {
        state_ = state;
        port_.transition(state_, context());
    }
}

void ComboEngine::fail(const char* reason) {
    ledger_.require_recovery();
    phase_deadline_ = 0;
    close_deadline_ = 0;
    port_.alert(reason, context());
}

Quantity ComboEngine::fills(bool closing, std::size_t leg) const {
    const auto id = closing ? close_intents_[leg] : open_intents_[leg];
    return id == 0 ? 0 : ledger_.exposure(id).filled;
}

Quantities ComboEngine::positions() const {
    Quantities quantity{};
    const auto side = QuoteCalculator::sides(direction_);
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        quantity[leg] = (fills(false, leg) - fills(true, leg)) * (side[leg] == Side::Buy ? 1 : -1);
    }
    return quantity;
}

Quantities ComboEngine::reservations(bool closing) const {
    Quantities result{};
    const auto& ids = closing ? close_intents_ : open_intents_;
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        if (ids[leg] != 0) {
            result[leg] = ledger_.exposure(ids[leg]).reserved;
        }
    }
    return result;
}

bool ComboEngine::any_position() const {
    const auto quantity = positions();
    return std::any_of(quantity.begin(), quantity.end(), [](Quantity value) { return value != 0; });
}

bool ComboEngine::targets_filled() const {
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        if (fills(false, leg) != quotes_.spec().target[leg]) {
            return false;
        }
    }
    return true;
}

bool ComboEngine::current_order(const OrderRecord& order, bool closing) const {
    const auto& ids = closing ? close_intents_ : open_intents_;
    return std::find(ids.begin(), ids.end(), order.request.intent) != ids.end();
}

bool ComboEngine::outstanding(bool closing) const {
    for (std::size_t index = 0; index < ledger_.order_count(); ++index) {
        const auto& order = ledger_.order_at(index);
        if (current_order(order, closing) && ledger_.reserved(order) > 0) {
            return true;
        }
    }
    return false;
}

void ComboEngine::cancel_orders(bool closing) {
    if (observing_ && !manual_exit_ && !manual_cancel_) {
        return;
    }
    for (std::size_t index = 0; index < ledger_.order_count(); ++index) {
        const auto& order = ledger_.order_at(index);
        if (!current_order(order, closing) || ledger_.reserved(order) == 0 || terminal(order.state) || order.cancel_pending) {
            continue;
        }
        if (cancels_ == policy_.cancel_budget) {
            fail("撤单预算耗尽，仍有未确认敞口");
            return;
        }
        if (ledger_.request_cancel(order.request.key) != Result::Applied) {
            continue;
        }
        ++cancels_;
        ++revision_;
        SubmitResult result = SubmitResult::OutcomeUnknown;
        try {
            result = port_.cancel(order.request.key, context());
        } catch (...) {
            // 异常不能证明请求未发送，保留旧单并停止自动补单。
        }
        if (result != SubmitResult::AcceptedLocally) {
            ledger_.cancel_failed(order.request.key);
            fail("撤单请求未确认，保留在途并等待对账");
        }
    }
}

void ComboEngine::send_orders(bool closing, const Quantities& quantity, const Prices& prices) {
    std::array<OrderRequest, leg_count> requests{};
    std::size_t count = 0;
    const auto& ids = closing ? close_intents_ : open_intents_;
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        if (quantity[leg] > 0) {
            requests[count++] = {{account_, session_, next_order_++}, ids[leg], prices[leg], quantity[leg]};
        }
    }
    if (count == 0) {
        return;
    }
    if (count > policy_.submit_budget - submits_ || !port_.can_submit(count, context())) {
        if (closing) {
            fail("平仓报单预算耗尽，退出未完成");
        } else {
            begin_exit(ExitReason::OrderBudget);
        }
        return;
    }
    if (ledger_.reserve_batch({requests.data(), count}) != Result::Applied) {
        fail("整批预占失败，未开始调用通道");
        return;
    }
    ++revision_;
    for (std::size_t index = 0; index < count; ++index) {
        const auto* intent = ledger_.intent(requests[index].intent);
        ++submits_;
        SubmitResult result = SubmitResult::OutcomeUnknown;
        try {
            result = port_.submit({requests[index], intent->instrument, intent->side, intent->open_close}, context());
        } catch (...) {
            // 提交异常按未知处理，禁止以异常为由重发。
        }
        ledger_.submit_result(requests[index].key, result);
        ++revision_;
        if (result != SubmitResult::AcceptedLocally) {
            for (std::size_t unsent = index + 1; unsent < count; ++unsent) {
                ledger_.submit_result(requests[unsent].key, SubmitResult::NotSent);
                ++revision_;
            }
            if (closing) {
                cancel_orders(true);
                fail("平仓提交失败或未知，退出未完成");
            } else {
                begin_exit(ExitReason::SubmissionFailure);
            }
            return;
        }
    }
}

void ComboEngine::begin_open(Direction direction) {
    if (policy_.acknowledgement == SimulationChoice::BrokerReconciled && !broker_startup_verified_) { return; }
    if (ledger_.intents_available() < 6) {
        fail("组合意图容量不足");
        return;
    }
    ++cycle_;
    locked_ = true;
    direction_ = direction;
    exit_requested_ = false;
    closing_cancel_ = false;
    close_intents_ = {};
    close_offset_ = OpenClose::CloseToday;
    repairs_ = 0;
    close_rounds_ = 0;
    submits_ = 0;
    cancels_ = 0;
    fees_ = 0;
    const auto side = QuoteCalculator::sides(direction);
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        open_intents_[leg] = identity_base_ + (cycle_ - 1) * 6 + leg + 1;
        if (ledger_.add_intent({open_intents_[leg], identity_base_ + cycle_, account_, quotes_.spec().contracts[leg].spec.instrument,
                               side[leg], OpenClose::Open, quotes_.spec().target[leg]}) != Result::Applied) {
            fail("开仓意图登记失败");
            return;
        }
    }
    Prices prices{};
    if (quotes_.execution_prices(side, quotes_.spec().target, now_, prices) != QuoteIssue::None) {
        fail("开仓价格预检不一致");
        return;
    }
    set_state(ComboState::Opening);
    phase_deadline_ = deadline(policy_.opening_timeout);
    send_orders(false, quotes_.spec().target, prices);
}

void ComboEngine::explain_check(DecisionKind kind, Direction direction, const Valuation& valuation, PriceUnits threshold) {
    Decision evidence;
    evidence.kind = kind;
    evidence.direction = direction;
    evidence.valuation = valuation;
    evidence.threshold = threshold;
    evidence.observations = observations_;
    evidence.repairs = repairs_;
    evidence.repair_limit = policy_.max_repairs;
    port_.decision(evidence, context());
}

void ComboEngine::begin_exit(ExitReason reason, MonoNs trigger_deadline, unsigned schedule_second) {
    if (!locked_ || (observing_ && !manual_exit_)) {
        return;
    }
    if (!exit_requested_) {
        Decision evidence;
        evidence.kind = DecisionKind::Exit;
        evidence.exit_reason = reason;
        evidence.deadline = trigger_deadline;
        evidence.schedule_second = schedule_second;
        port_.decision(evidence, context());
    }
    exit_requested_ = true;
    if (state_ != ComboState::Closing && state_ != ComboState::VerifyingFlat) {
        if (state_ != ComboState::CancelingOpen) {
            set_state(ComboState::CancelingOpen);
            phase_deadline_ = deadline(policy_.cancel_timeout);
        }
        cancel_orders(false);
    }
}

void ComboEngine::verify_state(ComboState state) {
    set_state(state);
    phase_deadline_ = deadline(policy_.verification_timeout);
    close_deadline_ = 0;
    requested_revision_ = revision_;
    port_.verify(state, context());
}

void ComboEngine::begin_close() {
    if (!any_position()) {
        verify_state(ComboState::VerifyingFlat);
        return;
    }
    const auto side = QuoteCalculator::sides(direction_);
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        const auto held = fills(false, leg);
        if (held > 0) {
            close_intents_[leg] = identity_base_ + (cycle_ - 1) * 6 + leg + 4;
            if (ledger_.add_intent({close_intents_[leg], identity_base_ + cycle_, account_, quotes_.spec().contracts[leg].spec.instrument,
                                   side[leg] == Side::Buy ? Side::Sell : Side::Buy, close_offset_, held}) != Result::Applied) {
                fail("平仓意图登记失败，保留实际持仓");
                return;
            }
        }
    }
    set_state(ComboState::Closing);
    phase_deadline_ = 0;
    close_deadline_ = deadline(policy_.exit_timeout);
}

// 暂停只停止交易决策；已发生的成交、撤单终态及独立核对仍推进事实状态。
void ComboEngine::observe_execution() {
    if (state_ == ComboState::VerifyingOpen || state_ == ComboState::VerifyingFlat) {
        refresh_verification();
        return;
    }
    if (!locked_ || outstanding(false) || outstanding(true) || ledger_.gate() != Gate::Trading) {
        return;
    }
    if (!any_position()) {
        verify_state(ComboState::VerifyingFlat);
    } else if ((state_ == ComboState::Opening || state_ == ComboState::RepairingOpen ||
                state_ == ComboState::CancelingOpen) && targets_filled() && !exit_requested_) {
        verify_state(ComboState::VerifyingOpen);
    }
}

void ComboEngine::drive(bool new_quote) {
    if (state_ == ComboState::Idle) {
        manual_exit_ = false;
    }
    if (observing_ && !manual_exit_) {
        observe_execution();
        return;
    }
    if (state_ == ComboState::Idle) {
        evaluate_idle(new_quote);
        return;
    }

    // 退出优先于原阶段；旧开仓单仍可能迟到成交，预占释放前不能创建平仓意图。
    if (exit_requested_ && state_ != ComboState::Closing && state_ != ComboState::VerifyingFlat) {
        begin_exit();
        if (outstanding(false) || ledger_.gate() != Gate::Trading) {
            return;
        }
        begin_close();
    }
    if (ledger_.gate() != Gate::Trading) {
        return;
    }

    // begin_close可能在同一次事件中切换状态，所以必须在退出处理之后分派。
    switch (state_) {
    case ComboState::Opening:
    case ComboState::RepairingOpen:
    case ComboState::CancelingOpen:
        advance_opening(new_quote);
        return;
    case ComboState::VerifyingOpen:
    case ComboState::VerifyingFlat:
        refresh_verification();
        return;
    case ComboState::Holding:
        if (new_quote) {
            evaluate_holding_exit();
        }
        return;
    case ComboState::Closing:
        advance_closing(new_quote);
        return;
    case ComboState::Idle:
        return;
    }
}

// 只有新行情才尝试开仓；估值成功已代表配置深度内数量足够。
void ComboEngine::evaluate_idle(bool new_quote) {
    if (!new_quote || openings_paused_ || !risk_permitted_ || ledger_.gate() != Gate::Trading) {
        return;
    }
    for (const auto direction : {Direction::SellSynthetic, Direction::BuySynthetic}) {
        const auto valuation = quotes_.value(direction, now_);
        if (valuation.issue == QuoteIssue::None) {
            explain_check(DecisionKind::OpenCheck, direction, valuation, policy_.open_threshold);
        }
        if (valuation.issue == QuoteIssue::None &&
            valuation.line.at_least(policy_.open_threshold)) {
            begin_open(direction);
            return;
        }
    }
}

// 成交数量齐备仍需柜台对账；部分成交则进入缺腿观察，不能直接视为完整持仓。
void ComboEngine::advance_opening(bool new_quote) {
    if (targets_filled() && !outstanding(false)) {
        verify_state(ComboState::VerifyingOpen);
        return;
    }
    if (state_ == ComboState::Opening && any_position()) {
        set_state(ComboState::RepairingOpen);
        observations_ = 0;
        observed_ = quotes_.vector();
        phase_deadline_ = deadline(policy_.observation_timeout);
    }
    if (state_ == ComboState::CancelingOpen && !outstanding(false)) {
        submit_repair_after_cancel();
        return;
    }
    if (state_ == ComboState::RepairingOpen && new_quote && quotes_.vector() != observed_) {
        observe_incomplete_opening();
    }
}

// 撤单确认后重读账本剩余量，纳入撤单期间的迟到成交，避免补单超量。
void ComboEngine::submit_repair_after_cancel() {
    const auto valuation = quotes_.value(direction_, now_);
    explain_check(DecisionKind::RepairSubmit, direction_, valuation, policy_.repair_threshold);
    if (!risk_permitted_ || repairs_ >= policy_.max_repairs || valuation.issue != QuoteIssue::None ||
        !valuation.line.at_least(policy_.repair_threshold)) {
        ExitReason reason = ExitReason::RepairSpread;
        if (!risk_permitted_) {
            reason = ExitReason::RiskPermission;
        } else if (repairs_ >= policy_.max_repairs) {
            reason = ExitReason::RepairLimit;
        } else if (valuation.issue != QuoteIssue::None) {
            reason = ExitReason::RepairQuotes;
        }
        begin_exit(reason);
        drive(false);
        return;
    }
    Quantities remaining{};
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        remaining[leg] = ledger_.exposure(open_intents_[leg]).remaining;
    }
    Prices prices{};
    if (quotes_.execution_prices(QuoteCalculator::sides(direction_), remaining, now_, prices) != QuoteIssue::None) {
        begin_exit(ExitReason::RepairExecution);
        drive(false);
        return;
    }
    ++repairs_;
    observations_ = 0;
    observed_ = quotes_.vector();
    phase_deadline_ = deadline(policy_.observation_timeout);
    set_state(ComboState::RepairingOpen);
    send_orders(false, remaining, prices);
}

// 只计新的有效三腿快照；无效行情不消耗“两次观察”的机会。
void ComboEngine::observe_incomplete_opening() {
    const auto valuation = quotes_.value(direction_, now_);
    if (valuation.issue != QuoteIssue::None) {
        return;
    }
    observed_ = quotes_.vector();
    ++observations_;
    explain_check(DecisionKind::RepairCheck, direction_, valuation, policy_.repair_threshold);
    if (valuation.line.at_least(policy_.repair_threshold) && repairs_ < policy_.max_repairs) {
        set_state(ComboState::CancelingOpen);
        phase_deadline_ = deadline(policy_.cancel_timeout);
        cancel_orders(false);
        drive(false);
    } else if (observations_ >= 2 || repairs_ >= policy_.max_repairs) {
        begin_exit(repairs_ >= policy_.max_repairs ? ExitReason::RepairLimit : ExitReason::RepairSpread);
        drive(false);
    }
}

// 对账期间发生新成交或订单变化，旧版本证明不再足够，须重新请求核对。
void ComboEngine::refresh_verification() {
    if (revision_ != requested_revision_) {
        requested_revision_ = revision_;
        port_.verify(state_, context());
    }
}

// 反向估值与下单使用同一深度，达标后在当前事件中生成三腿跨档限价。
// 退出一旦开始仍保持原有锁定政策，后续部分成交交给平仓流程管理。
void ComboEngine::evaluate_holding_exit() {
    const auto reverse = direction_ == Direction::SellSynthetic ? Direction::BuySynthetic : Direction::SellSynthetic;
    const auto valuation = quotes_.value(reverse, now_);
    explain_check(DecisionKind::CloseCheck, reverse, valuation, policy_.exit_threshold);
    if (valuation.issue == QuoteIssue::None && valuation.line.at_least(policy_.exit_threshold)) {
        begin_exit(ExitReason::Spread);
        drive(false);
    }
}

// 退出已锁定：先确认旧平仓单不再预占，再按真实剩余持仓重报。
void ComboEngine::advance_closing(bool new_quote) {
    if (!any_position() && !outstanding(true) && !outstanding(false)) {
        verify_state(ComboState::VerifyingFlat);
        return;
    }
    bool close_filled = false;
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        close_filled |= fills(true, leg) > 0;
    }
    if (new_quote && outstanding(true) && (close_filled || policy_.reprice_zero_fill) && !closing_cancel_) {
        closing_cancel_ = true;
        phase_deadline_ = deadline(policy_.cancel_timeout);
        cancel_orders(true);
    }
    if (outstanding(true) || ledger_.gate() != Gate::Trading) {
        return;
    }
    phase_deadline_ = 0;
    closing_cancel_ = false;
    if (close_rounds_ >= policy_.max_close_rounds) {
        fail("平仓重报轮数耗尽，仍有实际持仓");
        return;
    }
    Quantities remaining{};
    auto side = QuoteCalculator::sides(direction_);
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        remaining[leg] = fills(false, leg) - fills(true, leg);
        side[leg] = side[leg] == Side::Buy ? Side::Sell : Side::Buy;
    }
    Prices prices{};
    const auto issue = quotes_.execution_prices(side, remaining, now_, prices);
    if (issue != QuoteIssue::None) {
        port_.alert("平仓在配置深度内缺少有效价格或足量盘口，退出未完成", context());
        return;
    }
    ++close_rounds_;
    send_orders(true, remaining, prices);
}

void ComboEngine::tick(MonoNs now) {
    now_ = now;
    if (observing_ && !manual_exit_) {
        return;
    }
    if (close_deadline_ != 0 && now >= close_deadline_) {
        cancel_orders(true);
        fail("退出总期限到达，持仓与在途仍需处置");
        return;
    }
    if (phase_deadline_ == 0 || now < phase_deadline_) {
        return;
    }
    const auto expired_deadline = phase_deadline_;
    phase_deadline_ = 0;
    if (state_ == ComboState::Opening || state_ == ComboState::RepairingOpen) {
        begin_exit(ExitReason::OpeningTimeout, expired_deadline);
    } else {
        fail("撤单或对账期限到达，禁止推定订单及持仓归零");
    }
}

Result ComboEngine::on_book(const Book& book, MonoNs now) {
    EventGuard guard(*this, now);
    if (book.trading_day != quotes_.spec().trading_day || book.clock_epoch != quotes_.spec().clock_epoch) {
        fail("交易日或时钟世代变化，单组合入口不支持跨日续作");
        return Result::Invalid;
    }
    const auto result = quotes_.accept(book, now);
    if (result == Result::Invalid) {
        fail("行情身份或时间字段非法，停止使用既有报价下新单");
        return result;
    }
    drive(result == Result::Applied);
    return result;
}

Result ComboEngine::on_books(std::span<const Book> books, MonoNs now) {
    EventGuard guard(*this, now);
    bool applied = false;
    for (const auto& book : books) {
        bool relevant = false;
        for (const auto& contract : quotes_.spec().contracts) {
            relevant |= contract.spec.instrument == book.instrument;
        }
        if (!relevant) { continue; }
        const auto result = quotes_.accept(book, now);
        if (result == Result::Invalid) {
            fail("批次行情身份或时间字段非法");
            return result;
        }
        applied |= result == Result::Applied;
    }
    drive(applied);
    return applied ? Result::Applied : Result::Stale;
}

Result ComboEngine::on_fill(const TradeFill& fill, MonoNs now) {
    EventGuard guard(*this, now);
    const auto* previous_order = ledger_.order(fill.order);
    const auto previously_filled = previous_order == nullptr ? 0 : previous_order->filled;
    const auto result = ledger_.fill(fill);
    if (result == Result::Applied || result == Result::Conflict || result == Result::Unowned) {
        ++revision_;
    }
    const auto* updated_order = ledger_.order(fill.order);
    if (updated_order != nullptr && updated_order->filled > previously_filled) {
        bool current = false;
        for (std::size_t leg = 0; leg < leg_count; ++leg) {
            if (updated_order->request.intent == open_intents_[leg] || updated_order->request.intent == close_intents_[leg]) {
                current = true;
                const bool closing = updated_order->request.intent == close_intents_[leg];
                const auto close_fee = fill.open_close == OpenClose::CloseYesterday ? yesterday_fees_[leg] : policy_.close_fee_per_lot[leg];
                fees_ += fill.quantity * (closing ? close_fee : policy_.open_fee_per_lot[leg]);
            }
        }
        if (!current) {
            fail("历史组合出现新增成交，保留历史事实并停止当前组合交易");
        }
    }
    if (result == Result::Conflict || result == Result::Unowned || result == Result::Capacity || result == Result::Invalid) {
        port_.alert("成交账本冲突、归属或容量异常，不能继续自动下单", context());
    }
    if (result != Result::Duplicate && fill.key.trading_day != quotes_.spec().trading_day) {
        fail("成交交易日与本仿真会话不一致，保留事实并对账");
    }
    drive(false);
    return result;
}

Result ComboEngine::on_update(const OrderUpdate& update, MonoNs now) {
    EventGuard guard(*this, now);
    const auto result = ledger_.update(update);
    if (result != Result::Duplicate && result != Result::Stale) {
        ++revision_;
    }
    const auto* order = ledger_.order(update.order);
    if (result == Result::Applied && update.state == OrderState::Rejected && order != nullptr) {
        if (current_order(*order, false)) {
            begin_exit(ExitReason::OrderRejected);
        } else if (current_order(*order, true)) {
            cancel_orders(true);
            fail("平仓遭拒，不能假定有可用资金或可平仓位");
        }
    }
    drive(false);
    return result;
}

Result ComboEngine::on_cancel_failure(OrderKey order, MonoNs now) {
    EventGuard guard(*this, now);
    const auto result = ledger_.cancel_failed(order);
    ++revision_;
    fail("撤单失败，保持未知预占等待对账");
    return result;
}

Result ComboEngine::on_verification(const SimulatedVerification& proof, MonoNs now) {
    if (policy_.acknowledgement != SimulationChoice::ExplicitSimulationOnly) { return Result::Blocked; }
    EventGuard guard(*this, now);
    if ((state_ != ComboState::VerifyingOpen && state_ != ComboState::VerifyingFlat) ||
        proof.cycle != cycle_ || proof.ledger_revision != revision_ || proof.ledger_revision != requested_revision_) {
        return Result::Stale;
    }
    if (!proof.orders_complete || !proof.trades_complete || !proof.positions_complete || !proof.funds_complete) {
        port_.alert("仿真对账资料不完整，继续保留组合锁", context());
        return Result::Blocked;
    }
    if (proof.trading_day != quotes_.spec().trading_day || proof.signed_positions != positions() ||
        proof.active_orders != 0 || proof.unknown_orders || outstanding(false) || outstanding(true)) {
        fail("仿真对账存在差异，组合锁不释放");
        return Result::Conflict;
    }
    if (ledger_.gate() != Gate::Trading) {
        return Result::Blocked;
    }
    phase_deadline_ = 0;
    if (state_ == ComboState::VerifyingOpen) {
        set_state(ComboState::Holding);
    } else {
        locked_ = false;
        set_state(ComboState::Idle);
    }
    return Result::Applied;
}

Result ComboEngine::on_broker_verification(const BrokerVerification &proof, MonoNs now) {
    EventGuard guard(*this, now);
    if (policy_.acknowledgement != SimulationChoice::BrokerReconciled) {
        return Result::Blocked;
    }
    const auto &snapshot = proof.snapshot();
    const std::array<InstrumentId, 3> instruments{quotes_.spec().contracts[0].spec.instrument,
                                                  quotes_.spec().contracts[1].spec.instrument,
                                                  quotes_.spec().contracts[2].spec.instrument};
    const auto expected = positions();
    // 证明绑定账本版本及会话，调用前出现任何成交/订单变化都必须重新取证。
    if (!AccountReconciler::verify(snapshot, ledger_, instruments, expected, account_, quotes_.spec().trading_day,
                                   session_, cycle_, revision_, now)) {
        return Result::Conflict;
    }
    if (state_ == ComboState::Idle && cycle_ == 0 && !locked_ && ledger_.order_count() == 0) {
        broker_startup_verified_ = true;
        return Result::Applied;
    }
    if ((state_ != ComboState::VerifyingOpen && state_ != ComboState::VerifyingFlat) ||
        requested_revision_ != revision_) {
        return Result::Stale;
    }
    phase_deadline_ = 0;
    if (state_ == ComboState::VerifyingOpen) {
        set_state(ComboState::Holding);
    } else {
        locked_ = false;
        set_state(ComboState::Idle);
    }
    return Result::Applied;
}

void ComboEngine::on_risk(bool allow_open, MonoNs now, ExitReason reason) {
    EventGuard guard(*this, now);
    risk_permitted_ = allow_open;
    if (!allow_open) {
        begin_exit(reason);
    }
    drive(false);
}

Result ComboEngine::set_idle_target(Quantities target) {
    if (locked_ || state_ != ComboState::Idle || processing_) { return Result::Blocked; }
    quotes_.set_target(target);
    return Result::Applied;
}

// 撤单保持原有意图和数量预占，后续仍由真实回报驱动；不能当作清仓。
void ComboEngine::cancel_active_orders(MonoNs now) {
    EventGuard guard(*this, now);
    manual_cancel_ = true;
    cancel_orders(false);
    cancel_orders(true);
    manual_cancel_ = false;
}

void ComboEngine::request_exit(MonoNs now, ExitReason reason, unsigned schedule_second) {
    EventGuard guard(*this, now);
    if (reason == ExitReason::Manual && locked_) {
        manual_exit_ = true;
    }
    begin_exit(reason, 0, schedule_second);
    drive(false);
}

void ComboEngine::advance(MonoNs now) {
    EventGuard guard(*this, now);
    drive(false);
}

void ComboEngine::authorize_open(bool allowed, MonoNs now) {
    EventGuard guard(*this, now);
    risk_permitted_ = allowed;
}

void ComboEngine::evaluate_open(MonoNs now) {
    EventGuard guard(*this, now);
    if (state_ == ComboState::Idle) {
        drive(true);
    }
}

void ComboEngine::evaluate_selected_open(Direction direction, PriceUnits open_threshold,
                                         PriceUnits exit_threshold, MonoNs now) {
    EventGuard guard(*this, now);
    if (openings_paused_ || observing_) {
        return;
    }
    if (state_ != ComboState::Idle || !risk_permitted_ || ledger_.gate() != Gate::Trading) {
        return;
    }
    if (open_threshold < -max_price || open_threshold > max_price || exit_threshold < -max_price || exit_threshold > max_price) {
        throw std::invalid_argument("动态开平仓门槛越界");
    }
    const auto valuation = quotes_.value(direction, now);
    if (valuation.issue != QuoteIssue::None) {
        return;
    }
    explain_check(DecisionKind::OpenCheck, direction, valuation, open_threshold);
    if (valuation.line.at_least(open_threshold)) {
        Decision target;
        target.kind = DecisionKind::ThresholdChanged;
        target.direction = direction;
        target.previous_threshold = policy_.exit_threshold;
        target.threshold = exit_threshold;
        port_.decision(target, context());
        policy_.open_threshold = open_threshold;
        policy_.exit_threshold = exit_threshold;
        begin_open(direction);
    }
}

void ComboEngine::set_exit_threshold(PriceUnits threshold, MonoNs now) {
    EventGuard guard(*this, now);
    if (threshold < -max_price || threshold > max_price) {
        throw std::invalid_argument("平仓阈值越界");
    }
    const bool changed = policy_.exit_threshold != threshold;
    const auto previous_threshold = policy_.exit_threshold;
    policy_.exit_threshold = threshold;
    if (changed && state_ == ComboState::Holding) {
        Decision evidence;
        evidence.kind = DecisionKind::ThresholdChanged;
        evidence.previous_threshold = previous_threshold;
        evidence.threshold = threshold;
        port_.decision(evidence, context());
        drive(true);
    }
}

Result ComboEngine::roll_simulated_day(std::uint32_t next_day, const SimulatedVerification& proof,
                                      Prices close_yesterday_fees, std::uint64_t fee_version, MonoNs now) {
    EventGuard guard(*this, now);
    if (policy_.acknowledgement != SimulationChoice::ExplicitSimulationOnly) { return Result::Blocked; }
    if ((state_ != ComboState::Idle && state_ != ComboState::Holding) || ledger_.gate() != Gate::Trading ||
        outstanding(false) || outstanding(true) || next_day <= quotes_.spec().trading_day ||
        next_day > quotes_.spec().contracts[0].expiry || fee_version == 0 ||
        proof.cycle != cycle_ || proof.ledger_revision != revision_ || proof.trading_day != next_day ||
        !proof.orders_complete || !proof.trades_complete || !proof.positions_complete || !proof.funds_complete ||
        proof.signed_positions != positions() || proof.active_orders != 0 || proof.unknown_orders) {
        return Result::Blocked;
    }
    for (const auto fee : close_yesterday_fees) {
        if (fee < 0 || fee > 1'000'000) { return Result::Invalid; }
    }
    quotes_.roll_simulated_day(next_day);
    yesterday_fees_ = close_yesterday_fees;
    fee_version_ = fee_version;
    if (state_ == ComboState::Holding) { close_offset_ = OpenClose::CloseYesterday; }
    risk_permitted_ = false;
    return Result::Applied;
}

std::optional<std::int64_t> ComboEngine::unrealized_minor_units(MonoNs now) const {
    if (state_ != ComboState::Holding || ledger_.gate() != Gate::Trading) { return std::nullopt; }
    if (quotes_.value(direction_, now).issue != QuoteIssue::None) { return std::nullopt; }
    Quantities quantity{};
    auto sides = QuoteCalculator::sides(direction_);
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        quantity[leg] = fills(false, leg);
        sides[leg] = sides[leg] == Side::Buy ? Side::Sell : Side::Buy;
    }
    Prices marks{};
    if (quotes_.execution_prices(sides, quantity, now, marks) != QuoteIssue::None) { return std::nullopt; }
    std::int64_t result = 0;
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        const auto& contract = quotes_.spec().contracts[leg];
        if (100 % contract.spec.price_scale != 0) { return std::nullopt; }
        std::int64_t entry = 0;
        for (std::size_t index = 0; index < ledger_.order_count(); ++index) {
            const auto& order = ledger_.order_at(index);
            if (order.request.intent == open_intents_[leg]) { entry += order.fill_value; }
        }
        const auto sign = sides[leg] == Side::Sell ? 1 : -1;
        result += (marks[leg] * quantity[leg] - entry) * sign * contract.spec.multiplier * (100 / contract.spec.price_scale);
    }
    return result;
}

}
