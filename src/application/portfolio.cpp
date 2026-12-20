#include "option_arb/application/portfolio.hpp"
#include <algorithm>
#include <stdexcept>

namespace option_arb {

// 端口回调不可重入：同一时刻只允许一个候选组合调用账户通道。
namespace {
class PortCallGuard {
public:
    explicit PortCallGuard(bool& active) : active_(active) {
        if (active_) { throw std::logic_error("账户通道不可重入"); }
        active_ = true;
    }
    ~PortCallGuard() { active_ = false; }
private:
    // 剩余虚拟时间必须容纳最长等待，否则截止时间会溢出。
    bool& active_;
};

bool time_fits(MonoNs now, const ExecutionPolicy& policy) {
    const auto longest = std::max({policy.opening_timeout, policy.observation_timeout, policy.cancel_timeout,
                                   policy.exit_timeout, policy.verification_timeout});
    return now <= std::numeric_limits<MonoNs>::max() - longest;
}
// max_active_combos 上限 2；资金利用率以基点计，上限 10000bps。
// 账户级仿真：日历、时段、资金利用率与预算都显式配置，禁止默认值。
}

PortfolioEngine::PortfolioEngine(PortfolioPolicy policy, std::span<const CandidateConfig> candidates, TradingPort& port, const OpeningFilter* opening_filter)
    : policy_(policy), port_(port), opening_filter_(opening_filter) {
    if (policy.acknowledgement != SimulationChoice::ExplicitSimulationOnly || policy.day_count == 0 ||
        policy.day_count > policy.trading_days.size() || candidates.empty() || candidates.size() > candidate_capacity ||
        policy.account == 0 || policy.session == 0 || policy.clock_epoch == 0 ||
        policy.max_active_combos == 0 || policy.max_active_combos > 2 || policy.utilization_limit_bps == 0 ||
        policy.utilization_limit_bps > 10000 || policy.funds_freshness_ns == 0 ||
        policy.submit_budget_per_day < 3 || policy.cancel_budget_per_day == 0 ||
        policy.strike_step_points == 0 || policy.strike_step_points > 10000 ||
        !(policy.morning_open < policy.morning_close && policy.morning_close < policy.afternoon_open &&
          policy.afternoon_open < policy.last_open && policy.last_open <= policy.close && policy.close < 86400) ||
        !(policy.morning_open < policy.relaxation_seconds[0] && policy.relaxation_seconds[0] < policy.relaxation_seconds[1] &&
          policy.relaxation_seconds[1] < policy.relaxation_seconds[2] && policy.relaxation_seconds[2] < policy.force_exit_second &&
          policy.force_exit_second < policy.final_exit_second && policy.final_exit_second <= policy.close)) {
        throw std::invalid_argument("账户仿真、日历或时段配置无效");
    }
    for (std::size_t day = 0; day < policy.day_count; ++day) {
        if (policy.trading_days[day] == 0 || (day > 0 && policy.trading_days[day] <= policy.trading_days[day - 1])) {
            // 交易日历必须明确、递增且不重复，不能以空值表示休市。
            throw std::invalid_argument("交易日历必须明确、递增且不重复");
        }
    }
    for (const auto threshold : policy.exit_threshold_tenths) {
        // 分阶段平仓阈值按十分之一点存储，范围 [-1000,1000]。
        if (threshold < -1000 || threshold > 1000) { throw std::invalid_argument("分阶段平仓阈值越界"); }
    }
    time_.trading_day = policy.trading_days[0];
    for (const auto& config : candidates) {
        if (config.spec.trading_day != time_.trading_day || config.spec.clock_epoch != policy.clock_epoch ||
            // 候选组合必须共享交易日、时钟世代与共同货币尺度，保证金预占为正。
            config.margin_reservation <= 0 || config.margin_reservation > max_money_units ||
            config.spec.contracts[0].spec.price_scale % 10 != 0 || 100 % config.spec.contracts[0].spec.price_scale != 0) {
            throw std::invalid_argument("候选组合日期、金额或共同货币尺度无效");
        }
        for (const auto fee : config.close_yesterday_fees) {
            if (fee < 0 || fee > 1'000'000) { throw std::invalid_argument("平昨费率无效"); }
        }
        const auto underlying = config.spec.contracts[0].underlying;
        auto found = index_count_;
        std::size_t same_index = 0;
        for (std::size_t index = 0; index < count_; ++index) {
            const auto& other = entries_[index].config.spec;
            // 同指数的候选必须共享期货合约、价格尺度与到期日，行权价不重复。
            if (other.contracts[0].underlying == underlying) {
                ++same_index;
                if (other.contracts[0].spec.instrument != config.spec.contracts[0].spec.instrument ||
                    other.contracts[0].spec.price_scale != config.spec.contracts[0].spec.price_scale ||
                    other.contracts[0].expiry != config.spec.contracts[0].expiry ||
                    other.contracts[1].strike == config.spec.contracts[1].strike) {
                    throw std::invalid_argument("同指数候选必须共享期货、尺度和到期日，行权价不可重复");
                // 不同标的或期权腿不能复用合约身份，避免账本归属歧义。
                }
            }
            for (std::size_t leg = 0; leg < leg_count; ++leg) {
                for (std::size_t other_leg = 0; other_leg < leg_count; ++other_leg) {
                    if (config.spec.contracts[leg].spec.instrument == other.contracts[other_leg].spec.instrument &&
                        !(leg == 0 && other_leg == 0 && other.contracts[0].underlying == underlying)) {
                        // 每个指数最多五个候选行权价。
                        throw std::invalid_argument("不同标的或期权腿不能复用合约身份");
                    }
                }
            }
        }
        if (same_index == 5) { throw std::invalid_argument("每个指数最多五个候选行权价"); }
        for (std::size_t index = 0; index < index_count_; ++index) {
            if (indices_[index].underlying == underlying) { found = index; }
        }
        if (found == index_count_) {
            // 每个候选持有独立 ComboEngine，但共享同一账本与端口。
            if (index_count_ == index_capacity) { throw std::invalid_argument("指数容量不足"); }
            indices_[index_count_++] = {underlying, 0, config.spec.contracts[0].spec.price_scale};
        }
        auto& entry = entries_[count_];
        entry.config = config;
        entry.engine = std::make_unique<ComboEngine>(config.spec, config.quotes, config.execution,
            policy.account, policy.session, static_cast<TradingPort&>(*this), &ledger_, static_cast<std::uint32_t>(count_ + 1));
        ++count_;
    }
}

// 只读访问候选引擎，供报告与账户核对使用。
const ComboEngine& PortfolioEngine::candidate(std::size_t index) const {
    if (index >= count_) { throw std::out_of_range("候选组合索引越界"); }
    return *entries_[index].engine;
}

// 预占令牌 = (候选序号+1)<<32 | cycle，用于判断资金回报是否已反映该轮。
std::uint64_t PortfolioEngine::reservation_token(std::size_t index) const {
    return (static_cast<std::uint64_t>(index + 1) << 32) | candidate(index).cycle();
}

// 锁定中的组合数；锁覆盖在途与未完成对账，不只是持仓。
std::size_t PortfolioEngine::active_count() const {
    std::size_t result = 0;
    for (std::size_t index = 0; index < count_; ++index) { result += entries_[index].engine->locked(); }
    return result;
}

// 资金回报尚未反映的预占保证金，必须计入利用率避免重复开仓。
std::int64_t PortfolioEngine::unreflected_margin() const {
    std::int64_t result = 0;
    for (std::size_t index = 0; index < count_; ++index) {
        bool reflected = false;
        for (std::size_t included = 0; included < funds_.reflected_count; ++included) {
            reflected |= funds_.reflected_cycles[included] == reservation_token(index);
        }
        if (!reflected) { result += entries_[index].reserved_margin; }
    }
    return result;
}

// 由期货成交推导的当期平值行权价，供候选选优使用。
PriceUnits PortfolioEngine::atm(std::uint32_t underlying) const {
    for (std::size_t index = 0; index < index_count_; ++index) {
        if (indices_[index].underlying == underlying) { return indices_[index].atm; }
    }
    return 0;
}

// 资金回报完整性、交易日一致与时间新鲜度三者齐备才算可用。
bool PortfolioEngine::funds_fresh() const {
    return funds_.complete && funds_.trading_day == time_.trading_day && funds_.received_ns <= time_.mono_ns &&
           time_.mono_ns - funds_.received_ns <= policy_.funds_freshness_ns;
}

// 利用率 = (已用保证金 + 冻结开仓 + 未反映预占 + 新增) / 权益，按基点比较。
bool PortfolioEngine::over_limit(std::int64_t extra) const {
    return !funds_fresh() || (funds_.margin_used + funds_.frozen_open + unreflected_margin() + extra) * 10000 >
           funds_.equity * policy_.utilization_limit_bps;
}

// 只在上午与下午连续竞价时段开仓，收盘前 last_open 之后不再新开。
bool PortfolioEngine::trading_session() const {
    return (time_.second_of_day >= policy_.morning_open && time_.second_of_day < policy_.morning_close) ||
           (time_.second_of_day >= policy_.afternoon_open && time_.second_of_day < policy_.close);
}

// 账户级失效：账本转恢复、置 reduce_only 并告警，所有候选停止开仓。
void PortfolioEngine::fail(const char* message) {
    ledger_.require_recovery();
    reduce_only_ = true;
    alert(message, {time_.mono_ns, 0, 0, 0, 0, {}, 0});
}

// 交易日变化必须显式完成跨日核对后才允许。
// 时间推进入口：校验不倒退、各候选截止时间可容纳，再推进引擎与风控。
void PortfolioEngine::enter_time(SessionTime time) {
    (void)ledger_.gate();
    if (in_port_call_) { throw std::logic_error("通道回调必须排队，不能重入其他候选组合"); }
    if (time.trading_day != time_.trading_day || time.second_of_day >= 86400 ||
        time.second_of_day < time_.second_of_day || time.mono_ns < time_.mono_ns) {
        throw std::invalid_argument("账户时间倒退或未显式完成跨交易日核对");
    }
    for (std::size_t index = 0; index < count_; ++index) {
        if (!time_fits(time.mono_ns, entries_[index].config.execution)) {
            throw std::invalid_argument("账户时间无法容纳所有候选的截止时间");
        }
    }
    time_ = time;
    // 空闲候选逐个撤销开仓许可，再推进时间、锁状态、时段表与风控。
    for (std::size_t index = 0; index < count_; ++index) {
        auto& engine = *entries_[index].engine;
        if (engine.state() == ComboState::Idle) { engine.authorize_open(false, time.mono_ns); }
        engine.advance(time.mono_ns);
    }
    reconcile_locks();
    apply_schedule();
    manage_risk(false);
}

// 已解锁的候选清掉预占保证金与锁定阈值。
void PortfolioEngine::reconcile_locks() {
    for (std::size_t index = 0; index < count_; ++index) {
        if (!entries_[index].engine->locked()) {
            entries_[index].reserved_margin = 0;
            entries_[index].locked_exit_threshold.reset();
        }
    }
}

// 时段表：按持有天数与分时点应用强制退出与分阶段放宽的平仓阈值。
void PortfolioEngine::apply_schedule() {
    if (observing_) {
        return;
    }
    for (std::size_t index = 0; index < count_; ++index) {
        auto& entry = entries_[index];
        // 持有满两日且到最终处置时点仍有锁、持仓或在途即判定退出未完成。
        auto& engine = *entry.engine;
        if (!engine.locked()) { continue; }
        const auto holding_days = day_index_ - entry.opened_day + 1;
        if (policy_.scheduled_exit_enabled && holding_days >= 2 && time_.second_of_day >= policy_.final_exit_second) {
            final_incomplete_ = true;
            // 到强制退出时点发出 Schedule 退出请求，并不代表已平仓。
            fail("最后处置时点到达，仍有组合锁、持仓或在途；退出未完成");
        }
        if (policy_.scheduled_exit_enabled && holding_days >= 2 && time_.second_of_day >= policy_.force_exit_second) {
            engine.request_exit(time_.mono_ns, ExitReason::Schedule, policy_.force_exit_second);
            continue;
        }
        if (engine.state() == ComboState::Holding) {
            // 新仓使用历史目标时，后续历史更新和跨日分时表都不重定价已有仓位。
            if (entry.locked_exit_threshold) {
                engine.set_exit_threshold(*entry.locked_exit_threshold, time_.mono_ns);
                continue;
            }
            // 分阶段阈值按 relaxation_seconds 放宽，用 price_scale 把十分之一点换算成整数价。
            std::size_t stage = 0;
            if (holding_days >= 2) {
                while (stage < 3 && time_.second_of_day >= policy_.relaxation_seconds[stage]) { ++stage; }
            }
            const auto scale = entry.config.spec.contracts[0].spec.price_scale;
            engine.set_exit_threshold(policy_.exit_threshold_tenths[stage] * static_cast<PriceUnits>(scale) / 10, time_.mono_ns);
        }
    }
}

// 风控：资金新鲜且超限时置 reduce_only 并暂停开仓，必要时选一个组合减仓。
void PortfolioEngine::manage_risk(bool select_liquidation) {
    const bool breach = funds_fresh() && over_limit();
    if (breach) {
        reduce_only_ = true;
    }
    if (!funds_fresh() || reduce_only_) {
        suspend_openings();
    }
    // 一份资金回报最多触发一次减仓，避免反复使用尚未反映平仓结果的权益。
    // 一份资金回报最多触发一次减仓，避免反复使用尚未反映平仓结果的权益。
    if (observing_ || !select_liquidation || !breach || ledger_.gate() != Gate::Trading ||
        funds_.sequence <= last_reduction_sequence_) {
        return;
    }
    const auto selected = select_liquidation_candidate();
    if (selected != count_) {
        request_account_reduction(selected);
    }
}

// 已完整持有的组合不在此处强退；仅中断仍在增加敞口的开仓或补腿流程。
// 只中断仍在增加敞口的开仓或补腿流程，已完整持有的组合不强退。
void PortfolioEngine::suspend_openings() {
    for (std::size_t index = 0; index < count_; ++index) {
        auto& engine = *entries_[index].engine;
        engine.authorize_open(false, time_.mono_ns);
        if (engine.locked() && (engine.state() == ComboState::Opening || engine.state() == ComboState::RepairingOpen ||
                               engine.state() == ComboState::CancelingOpen)) {
            engine.on_risk(false, time_.mono_ns);
        }
    }
}

// count_表示本次不能选择；任一持仓未完成或估值缺失，都不能用零浮盈代替后继续排序。
// 在锁定组合中选浮盈最大者；任一持仓未完成或估值缺失则返回 count_。
std::size_t PortfolioEngine::select_liquidation_candidate() {
    std::size_t selected = count_;
    std::int64_t largest_profit = std::numeric_limits<std::int64_t>::min();
    for (std::size_t index = 0; index < count_; ++index) {
        auto& engine = *entries_[index].engine;
        if (!engine.locked()) {
            continue;
        }
        if (engine.state() != ComboState::Holding) {
            return count_;
        }
        const auto pnl = engine.unrealized_minor_units(time_.mono_ns);
        // 浮盈按最小货币单位比较，不以缺省零值代替缺失估值。
        if (!pnl) {
            alert("浮盈排序缺少有效估值，停止开仓但不以缺省零值选择平仓组合", engine.context());
            return count_;
        }
        if (*pnl > largest_profit) {
            largest_profit = *pnl;
            selected = index;
        }
    }
    return selected;
}

// 留存本次资金依据后发出退出请求；请求不等于平仓完成或保证金已经释放。
// 决策证据带账户利用率口径，报告可勾稽减仓原因。
// 记录本次资金回报序号，防止同一份权益反复触发减仓。
void PortfolioEngine::request_account_reduction(std::size_t selected) {
    last_reduction_sequence_ = funds_.sequence;
    Decision evidence;
    evidence.kind = DecisionKind::AccountReduction;
    evidence.account = {funds_.margin_used, funds_.frozen_open, unreflected_margin(), 0,
                        funds_.equity, policy_.utilization_limit_bps};
    decision(evidence, entries_[selected].engine->context());
    entries_[selected].engine->request_exit(time_.mono_ns, ExitReason::AccountRisk);
}

// 按标的逐组选优；前一组开仓的预占立即参与后一组资金检查。
// 最大同时组合数与当日提交预算都是硬上限；无平值价或该标的已锁定则跳过该组。
// 观察、暂停、reduce_only、账本非 Trading、资金不新鲜或非交易时段都直接返回。
void PortfolioEngine::select_candidates() {
    if (observing_ || openings_paused_ || reduce_only_ || ledger_.gate() != Gate::Trading || !funds_fresh() || !trading_session() ||
        time_.second_of_day >= policy_.last_open) {
        return;
    }
    for (std::size_t group = 0; group < index_count_; ++group) {
        if (active_count() >= policy_.max_active_combos || submissions_ + 3 > policy_.submit_budget_per_day) {
            return;
        }
        const auto& selection = indices_[group];
        if (selection.atm == 0 || underlying_locked(selection.underlying)) {
            continue;
        }
        const auto winner = select_opening_candidate(selection);
        if (winner != count_) {
            authorize_candidate(winner);
        }
    }
}

// 组合锁覆盖在途及未完成对账；不能只按已成交持仓判断标的是否空闲。
bool PortfolioEngine::underlying_locked(std::uint32_t underlying) const {
    for (std::size_t index = 0; index < count_; ++index) {
        if (entries_[index].config.spec.contracts[0].underlying == underlying && entries_[index].engine->locked()) {
            return true;
        }
    }
    return false;
}

// 在ATM上下两档中比较双方向价差；有理数交叉相乘避免浮点舍入改变优先级。
// 有理数交叉相乘比较价差，避免浮点舍入改变候选优先级。
// 只比较 ATM 上下两档、符合行权价步长且未超资金限额的候选。
std::size_t PortfolioEngine::select_opening_candidate(const IndexSelection& selection) const {
    std::size_t winner = count_;
    RationalLine best_line{};
    PriceUnits best_strike = 0;
    const auto step = static_cast<PriceUnits>(policy_.strike_step_points) * selection.scale;
    for (std::size_t index = 0; index < count_; ++index) {
        const auto& entry = entries_[index];
        const auto strike = entry.config.spec.contracts[1].strike;
        if (entry.config.spec.contracts[0].underlying != selection.underlying || entry.engine->locked() ||
            entry.engine->state() != ComboState::Idle || time_.trading_day >= entry.config.spec.contracts[0].expiry ||
            strike < selection.atm - 2 * step || strike > selection.atm + 2 * step ||
            (strike - selection.atm) % step != 0 || over_limit(entry.config.margin_reservation)) {
            continue;
        }
        for (const auto direction : {Direction::SellSynthetic, Direction::BuySynthetic}) {
            const auto valuation = entry.engine->quotes().value(direction, time_.mono_ns);
            if (valuation.issue != QuoteIssue::None ||
                (!(opening_filter_ && opening_filter_->dynamic_terms_enabled()) &&
                 !valuation.line.at_least(entry.config.execution.open_threshold))) {
                continue;
            }
            if (opening_filter_ && !opening_filter_->allow(entry.config, direction, valuation, time_)) {
                continue;
            }
            const auto difference = valuation.line.numerator * best_line.denominator -
                                    best_line.numerator * valuation.line.denominator;
            // 价差相同时保持较低行权价优先；同一行权价保持原遍历顺序。
            if (winner == count_ || difference > 0 || (difference == 0 && strike < best_strike)) {
                winner = index;
                best_line = valuation.line;
                best_strike = strike;
            }
        }
    }
    return winner;
}

// 授权前先占用账户额度；核心拒绝开仓且未加锁时才释放本次预占。
// 授权候选开仓：登记预占、记决策证据并调用引擎的开仓评估。
void PortfolioEngine::authorize_candidate(std::size_t index) {
    auto& entry = entries_[index];
    Decision evidence;
    evidence.kind = DecisionKind::AccountEntry;
    evidence.account = {funds_.margin_used, funds_.frozen_open, unreflected_margin(), entry.config.margin_reservation,
                        funds_.equity, policy_.utilization_limit_bps};
    decision(evidence, entry.engine->context());
    entry.reserved_margin = entry.config.margin_reservation;
    entry.opened_day = day_index_;
    entry.engine->authorize_open(true, time_.mono_ns);
    if (opening_filter_ && opening_filter_->dynamic_terms_enabled()) {
        std::optional<OpeningTerms> selected;
        Direction selected_direction = Direction::SellSynthetic;
        RationalLine best_line{};
        for (const auto direction : {Direction::SellSynthetic, Direction::BuySynthetic}) {
            const auto terms = opening_filter_->terms(entry.config, direction, time_);
            const auto valuation = entry.engine->quotes().value(direction, time_.mono_ns);
            if (!terms || valuation.issue != QuoteIssue::None || !valuation.line.at_least(terms->open_threshold)) {
                continue;
            }
            if (!selected || valuation.line.numerator * best_line.denominator > best_line.numerator * valuation.line.denominator) {
                selected = terms;
                selected_direction = direction;
                best_line = valuation.line;
            }
        }
        if (selected) {
            entry.locked_exit_threshold = selected->exit_threshold;
            entry.engine->evaluate_selected_open(selected_direction, selected->open_threshold, selected->exit_threshold, time_.mono_ns);
        }
    } else {
        entry.engine->evaluate_open(time_.mono_ns);
    }
    if (!entry.engine->locked()) {
        entry.reserved_margin = 0;
    }
}

// 行情入口：按合约分发给相关候选，并更新平值价与资金估值。
Result PortfolioEngine::on_book(const Book& book, SessionTime time) {
    enter_time(time);
    Result result = Result::Invalid;
    for (std::size_t index = 0; index < count_; ++index) {
        for (const auto& contract : entries_[index].config.spec.contracts) {
            if (contract.spec.instrument == book.instrument) { result = entries_[index].engine->on_book(book, time.mono_ns); break; }
        }
    }
    reconcile_locks();
    manage_risk();
    select_candidates();
    return result;
}

// 批量行情入口，逐笔转发后统一做一次候选选优。
Result PortfolioEngine::on_books(std::span<const Book> books, SessionTime time) {
    enter_time(time);
    Result result = Result::Stale;
    for (std::size_t index = 0; index < count_; ++index) {
        const auto accepted = entries_[index].engine->on_books(books, time.mono_ns);
        if (accepted == Result::Invalid) { return accepted; }
        if (accepted == Result::Applied) { result = accepted; }
    }
    reconcile_locks();
    manage_risk();
    select_candidates();
    return result;
}

// 期货成交用于推导平值行权价，不直接产生组合报单。
Result PortfolioEngine::on_future_trade(std::uint32_t underlying, PriceUnits price, SessionTime time) {
    enter_time(time);
    if (!trading_session() || price <= 0 || price > max_price) { return Result::Invalid; }
    for (std::size_t index = 0; index < index_count_; ++index) {
        auto& selection = indices_[index];
        if (selection.underlying != underlying) { continue; }
        if (selection.atm != 0) { return Result::Stale; }
        for (std::size_t candidate = 0; candidate < count_; ++candidate) {
            const auto& contract = entries_[candidate].config.spec.contracts[0];
            if (contract.underlying == underlying &&
                (price < contract.lower_limit || price > contract.upper_limit || price % contract.spec.tick_size != 0)) {
                return Result::Invalid;
            }
        }
        const auto step = static_cast<PriceUnits>(policy_.strike_step_points) * selection.scale;
        selection.atm = ((price + step / 2) / step) * step;
        select_candidates();
        return Result::Applied;
    }
    return Result::Invalid;
}

// 资金回报入口：更新权益、已用与冻结保证金，再触发风控与候选选优。
Result PortfolioEngine::on_funds(const AccountFunds& funds, SessionTime time, bool select_opening) {
    enter_time(time);
    if (funds.sequence <= funds_.sequence) { return Result::Stale; }
    if (funds.trading_day != time.trading_day || funds.received_ns > time.mono_ns || funds.equity <= 0 ||
        funds.equity > max_money_units || funds.margin_used < 0 || funds.margin_used > max_money_units ||
        funds.frozen_open < 0 || funds.frozen_open > max_money_units || funds.reflected_count > candidate_capacity) {
        fail("资金快照金额、范围或时间非法");
        return Result::Invalid;
    }
    for (std::size_t included = 0; included < funds.reflected_count; ++included) {
        const auto token = funds.reflected_cycles[included];
        const auto id = token >> 32;
        const auto cycle = token & 0xffffffffULL;
        if (id == 0 || id > count_ || cycle == 0 || cycle > entries_[id - 1].engine->cycle()) {
            fail("资金快照引用未知的本地预占身份");
            return Result::Invalid;
        }
        for (std::size_t previous = 0; previous < included; ++previous) {
            if (funds.reflected_cycles[previous] == token) { return Result::Invalid; }
        }
    }
    funds_ = funds;
    manage_risk();
    if (select_opening) { select_candidates(); }
    return Result::Applied;
}

// 按订单号反查所属候选，供端口回报路由。
std::size_t PortfolioEngine::owner(OrderKey key) const {
    const auto* order = ledger_.order(key);
    if (order == nullptr) { return count_; }
    const auto id = ledger_.intent(order->request.intent)->combo_id >> 32;
    return id >= 1 && id <= count_ ? id - 1 : count_;
}

// 成交回报按 owner 路由到对应候选引擎，账户层不解释腿级状态。
Result PortfolioEngine::on_fill(const TradeFill& fill, SessionTime time) {
    enter_time(time);
    const auto index = owner(fill.order);
    const auto result = index == count_ ? ledger_.fill(fill) : entries_[index].engine->on_fill(fill, time.mono_ns);
    reconcile_locks();
    manage_risk();
    return result;
}

// 订单回报同样按 owner 路由，重复与陈旧仍由账本判定。
Result PortfolioEngine::on_update(const OrderUpdate& update, SessionTime time) {
    enter_time(time);
    const auto index = owner(update.order);
    const auto result = index == count_ ? ledger_.update(update) : entries_[index].engine->on_update(update, time.mono_ns);
    reconcile_locks();
    manage_risk();
    return result;
}

// 仿真对账证明按候选索引转发，账户层不伪造证明。
Result PortfolioEngine::on_verification(std::size_t index, const SimulatedVerification& proof, SessionTime time) {
    if (index >= count_) { return Result::Invalid; }
    enter_time(time);
    const auto result = entries_[index].engine->on_verification(proof, time.mono_ns);
    reconcile_locks();
    manage_risk();
    return result;
}

// 跨日：逐个候选做仿真对账与日界滚动，费率版本同步推进。
Result PortfolioEngine::roll_day(SessionTime time, std::span<const SimulatedVerification> proofs, std::uint64_t fee_version) {
    (void)ledger_.gate();
    if (in_port_call_) { throw std::logic_error("通道回调不能重入切日"); }
    if (day_index_ + 1 >= policy_.day_count || time.trading_day != policy_.trading_days[day_index_ + 1] ||
        time.mono_ns < time_.mono_ns || time.second_of_day >= 86400 || proofs.size() != count_ || fee_version == 0 ||
        ledger_.gate() != Gate::Trading) { return Result::Invalid; }
    // 先核对所有候选，避免部分组合切日后另一组合失败。
    for (std::size_t index = 0; index < count_; ++index) {
        const auto& engine = *entries_[index].engine;
        const auto& proof = proofs[index];
        if (!time_fits(time.mono_ns, entries_[index].config.execution) ||
            (engine.state() != ComboState::Idle && engine.state() != ComboState::Holding) ||
            (policy_.scheduled_exit_enabled && engine.locked() && day_index_ - entries_[index].opened_day >= 1) ||
            proof.cycle != engine.cycle() || proof.ledger_revision != engine.revision() || proof.trading_day != time.trading_day ||
            !proof.orders_complete || !proof.trades_complete || !proof.positions_complete || !proof.funds_complete ||
            proof.signed_positions != engine.positions() || proof.active_orders != 0 || proof.unknown_orders ||
            time.trading_day > entries_[index].config.spec.contracts[0].expiry) {
            return Result::Blocked;
        }
    }
    for (std::size_t index = 0; index < count_; ++index) {
        if (entries_[index].engine->roll_simulated_day(time.trading_day, proofs[index], entries_[index].config.close_yesterday_fees,
                                                     fee_version, time.mono_ns) != Result::Applied) {
            fail("切日应用与预检不一致");
            return Result::Conflict;
        }
    }
    ++day_index_;
    time_ = time;
    funds_ = {};
    submissions_ = 0;
    cancellations_ = 0;
    last_reduction_sequence_ = 0;
    for (std::size_t index = 0; index < index_count_; ++index) { indices_[index].atm = 0; }
    apply_schedule();
    return Result::Applied;
}

// 账户级时间推进，复用 enter_time 的完整校验。
void PortfolioEngine::advance(SessionTime time) {
    enter_time(time);
    manage_risk();
}

// 候选开仓成功后更新该轮预占与锁定阈值。
Result PortfolioEngine::update_opening_reservation(std::size_t index, std::int64_t amount, Quantities target) {
    if (index >= count_ || amount <= 0 || amount > max_money_units) { return Result::Invalid; }
    if (entries_[index].engine->locked()) { return Result::Blocked; }
    if (entries_[index].engine->set_idle_target(target) != Result::Applied) { return Result::Blocked; }
    entries_[index].config.spec.target = target;
    entries_[index].config.margin_reservation = amount;
    return Result::Applied;
}

// 停止置 reduce_only 并请求退出；恢复需重新具备资金新鲜度。
void PortfolioEngine::stop(SessionTime time, ExitReason reason) {
    enter_time(time);
    reduce_only_ = true;
    for (std::size_t index = 0; index < count_; ++index) {
        entries_[index].engine->on_risk(false, time.mono_ns, reason);
    }
}

// 恢复只解除停止标志，不自动补发任何订单。
Result PortfolioEngine::resume(SessionTime time) {
    enter_time(time);
    if (ledger_.gate() != Gate::Trading || final_incomplete_ || !funds_fresh() || over_limit()) { return Result::Blocked; }
    for (std::size_t index = 0; index < count_; ++index) {
        const auto state = entries_[index].engine->state();
        if (state != ComboState::Idle && state != ComboState::Holding) { return Result::Blocked; }
    }
    reduce_only_ = false;
    return Result::Applied;
}

// 端口预检：当日提交预算与候选批次额度，回报不得同步重入。
bool PortfolioEngine::can_submit(std::size_t count, const ActionContext&) noexcept {
    return count <= policy_.submit_budget_per_day - submissions_;
}
// TradingPort 转发层：submit 统一携带账户上下文，行为仍由候选引擎决定。
SubmitResult PortfolioEngine::submit(const OutboundOrder& order, const ActionContext& context) {
    if (submissions_ >= policy_.submit_budget_per_day) { return SubmitResult::NotSent; }
    ++submissions_;
    PortCallGuard guard(in_port_call_);
    return port_.submit(order, context);
}
// 撤单转发不在这里改账本状态，由真实回报驱动。
SubmitResult PortfolioEngine::cancel(OrderKey order, const ActionContext& context) {
    if (cancellations_ >= policy_.cancel_budget_per_day) { return SubmitResult::NotSent; }
    ++cancellations_;
    PortCallGuard guard(in_port_call_);
    return port_.cancel(order, context);
}
// 验证请求附带候选上下文，供仿真对账绑定版本。
void PortfolioEngine::verify(ComboState state, const ActionContext& context) noexcept {
    const auto previous = in_port_call_;
    in_port_call_ = true;
    port_.verify(state, context);
    in_port_call_ = previous;
}
// 状态迁移证据按候选分别上报，便于报告还原状态机。
void PortfolioEngine::transition(ComboState state, const ActionContext& context) noexcept {
    const auto previous = in_port_call_;
    in_port_call_ = true;
    port_.transition(state, context);
    in_port_call_ = previous;
}
// 告警同样带上下文，避免多候选共用账户时无法定位。
void PortfolioEngine::alert(const char* message, const ActionContext& context) noexcept {
    const auto previous = in_port_call_;
    in_port_call_ = true;
    port_.alert(message, context);
    in_port_call_ = previous;
}

// 决策证据是报告归因与参数复算的唯一来源。
void PortfolioEngine::decision(const Decision& evidence, const ActionContext& context) noexcept {
    const auto previous = in_port_call_;
    in_port_call_ = true;
    port_.decision(evidence, context);
    in_port_call_ = previous;
}

}

namespace option_arb {
// 终端控制入口：观察、暂停开仓、人工撤单与人工退出。
void PortfolioEngine::set_observing(bool observing) {
    observing_ = observing;
    for (std::size_t index = 0; index < count_; ++index) {
        entries_[index].engine->set_observing(observing);
    }
}

void PortfolioEngine::pause_openings(bool paused) {
    openings_paused_ = paused;
    for (std::size_t index = 0; index < count_; ++index) {
        entries_[index].engine->pause_openings(paused);
    }
}
// 人工撤单转发给所有候选，不改变账户层资金口径。
void PortfolioEngine::cancel_active_orders(SessionTime time) {
    enter_time(time);
    for (std::size_t index = 0; index < count_; ++index) {
        entries_[index].engine->cancel_active_orders(time.mono_ns);
    }
}
// 人工退出请求带原因与时点，进入各候选自身的退出流程。
void PortfolioEngine::request_manual_exit(SessionTime time) {
    pause_openings(true);
    enter_time(time);
    for (std::size_t index = 0; index < count_; ++index) {
        entries_[index].engine->request_exit(time.mono_ns, ExitReason::Manual);
    }
}
}
