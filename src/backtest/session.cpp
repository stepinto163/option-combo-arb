#include "option_arb/backtest/session.hpp"
#include "option_arb/backtest/csv_replay.hpp"
#include "option_arb/backtest/capital.hpp"
#include "option_arb/backtest/strategy.hpp"
#include "option_arb/backtest/entry_filter.hpp"
#include "option_arb/backtest/probability_matcher.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>

using namespace option_arb;
namespace fs = std::filesystem;
namespace {
constexpr MonoNs second = 1'000'000'000;

// 位置参数仍以毫秒输入，支持1微秒步长；拒绝截断0.5为0或忽略非法尾部。
MonoNs parse_latency(const std::string& text) {
    std::size_t consumed = 0;
    const auto milliseconds = std::stold(text, &consumed);
    if (consumed != text.size() || !std::isfinite(milliseconds) || milliseconds < .001L || milliseconds > 5000.L) {
        throw std::runtime_error("延迟须为0.001—5000毫秒");
    }
    const auto microseconds = milliseconds * 1000.L;
    const auto rounded = std::round(microseconds);
    if (std::abs(microseconds - rounded) > 1e-9L) {
        throw std::runtime_error("延迟必须是0.001毫秒（1微秒）的整数倍");
    }
    return static_cast<MonoNs>(rounded) * 1000;
}

std::string stamp(MonoNs now) {
    const auto milliseconds = now / 1'000'000 % 86'400'000;
    std::ostringstream out;
    out << std::setfill('0') << std::setw(2) << milliseconds / 3'600'000 << ':'
        << std::setw(2) << milliseconds / 60'000 % 60 << ':' << std::setw(2) << milliseconds / 1000 % 60
        << '.';
    // 整毫秒保留旧格式，亚毫秒事件显示6位小数，不能在报告中伪装成零延迟。
    if (now % 1'000'000 == 0) {
        out << std::setw(3) << milliseconds % 1000;
    } else {
        out << std::setw(6) << now / 1000 % 1'000'000;
    }
    return out.str();
}

const char* direction_name(Direction direction) { return direction == Direction::SellSynthetic ? "sell_synthetic" : "buy_synthetic"; }
const char* reason_name(ExitReason reason) {
    static constexpr std::array names{"manual", "spread", "opening_timeout", "repair_spread", "repair_limit", "repair_quotes",
        "repair_execution", "order_budget", "submission_failure", "order_rejected", "risk_permission", "account_risk", "account_stop", "schedule"};
    return names.at(static_cast<std::size_t>(reason));
}

struct Cycle {
    std::uint64_t session{};
    std::uint32_t open_day{};
    std::uint32_t close_day{};
    MonoNs opened{};
    MonoNs closed{};
    PriceUnits strike{};
    Direction direction{};
    double entry_line{};
    std::string reason;
    std::int64_t gross_cents{};
    std::int64_t fee_cents{};
    unsigned orders{};
    unsigned cancels{};
    unsigned fills{};
    unsigned repairs{};
    Quantity units{1};
    bool held{};
    bool flat{};
};

struct PositionCost {
    Quantity quantity{};
    std::int64_t cost_cents{};
};

struct ReplayPort final : TradingPort {
    std::vector<RestingReplayOrder> orders;
    std::vector<Cycle> cycles;
    std::array<Quantities, 5> positions{};
    std::array<Decision, 5> opening{};
    std::map<InstrumentId, PositionCost> costs;
    std::map<std::string, unsigned> alerts;
    std::set<std::size_t> verifications;
    std::vector<CandidateConfig> configs;
    SessionTime time;
    MonoNs latency{};
    std::int64_t future_fee{};
    std::int64_t option_fee{};
    std::int64_t gross{};
    std::int64_t fees{};
    std::uint64_t session{};
    std::uint64_t trade_sequence{};
    std::uint64_t decisions_seen{};
    std::uint64_t submissions{};
    std::uint64_t cancellations{};
    bool restart{};
    bool probabilistic{};
    ProbabilityMatcher matcher;
    BacktestCapital capital;
    bool capital_risk_latched{};
    const OpeningFilter* opening_filter{};
    std::ofstream probabilities_log;
    std::ofstream fills_log;
    std::ofstream orders_log;
    std::ofstream decisions_log;
    std::ofstream alerts_log;
    std::ofstream budgets_log;
    std::array<MonoNs, 5> last_budget_minute{};

    ReplayPort(const fs::path& output, MonoNs delay, std::int64_t future_cost, std::int64_t option_cost,
               bool probability_mode, ProbabilityPolicy probability_policy, CapitalPolicy capital_policy, int first_strike)
        : latency(delay), future_fee(future_cost), option_fee(option_cost), probabilistic(probability_mode), matcher(probability_policy), capital(capital_policy, output, first_strike),
          probabilities_log(output / "probabilities.csv"), fills_log(output / "fills.csv"),
          orders_log(output / "orders.csv"), decisions_log(output / "decisions.csv"), alerts_log(output / "alerts.csv") {
        if (!fills_log || !orders_log || !decisions_log || !alerts_log || !probabilities_log) { throw std::runtime_error("无法创建回测日志"); }
        probabilities_log << std::setprecision(17);
        probabilities_log << "day,time,mono_ns,session,reference,instrument,side,previous_ns,next_ns,status,elapsed_fraction,retention,adverse,unit_probability,full_probability,available,slot_start,allocated,filled,price_points,draws,level\n";
        fills_log << "day,time,mono_ns,session,reference,trade_id,instrument,side,offset,quantity,price_points,fee_cents,realized_cents\n";
        orders_log << "day,time,mono_ns,session,reference,action,instrument,side,offset,quantity,limit_points\n";
        decisions_log << "day,time,session,candidate,kind,direction,issue,line_points,threshold_points,future_cost_units,call_cost_units,put_cost_units,reason,future_target,option_target\n";
        alerts_log << "day,time,session,message\n";
        if (capital_policy.enabled) {
            budgets_log.open(output / "opening-budgets.csv");
            if (!budgets_log) { throw std::runtime_error("无法创建开仓预算日志"); }
            budgets_log << "day,time,mono_ns,session,candidate,strike,units,liquidity_units,required_cents,collateral_cents,allowed\n";
        }
    }

    SubmitResult submit(const OutboundOrder& order, const ActionContext& context) override {
        orders.push_back({order, context.time + latency, 0, 0, true});
        ++submissions;
        ++cycles.back().orders;
        orders_log << time.trading_day << ',' << stamp(context.time) << ',' << context.time << ',' << session << ','
                   << order.request.key.reference << ",submit," << order.instrument << ',' << (order.side == Side::Buy ? "buy" : "sell")
                   << ',' << static_cast<unsigned>(order.open_close) << ',' << order.request.quantity << ',' << order.request.limit_price / 10.0 << '\n';
        return SubmitResult::AcceptedLocally;
    }

    SubmitResult cancel(OrderKey key, const ActionContext& context) override {
        for (auto& resting : orders) {
            if (resting.order.request.key == key) {
                if (resting.active && resting.cancel_at == 0) { resting.cancel_at = context.time + latency; }
                ++cancellations;
                ++cycles.back().cancels;
                orders_log << time.trading_day << ',' << stamp(context.time) << ',' << context.time << ',' << session << ','
                           << key.reference << ",cancel,0,,0,0,0\n";
                return SubmitResult::AcceptedLocally;
            }
        }
        return SubmitResult::NotSent;
    }

    void verify(ComboState, const ActionContext& context) noexcept override { verifications.insert(context.strategy_id - 1); }

    void transition(ComboState state, const ActionContext& context) noexcept override {
        if (state == ComboState::Opening) {
            const auto& check = opening[context.strategy_id - 1];
            Cycle cycle;
            cycle.session = session;
            cycle.open_day = time.trading_day;
            cycle.opened = context.time;
            cycle.strike = configs[context.strategy_id - 1].spec.contracts[1].strike;
            cycle.units = configs[context.strategy_id - 1].spec.target[0];
            cycle.direction = check.direction;
            cycle.entry_line = check.valuation.line.numerator / (10.0 * check.valuation.line.denominator);
            cycles.push_back(cycle);
        } else if (state == ComboState::Holding) {
            cycles.back().held = true;
        } else if (state == ComboState::CancelingOpen) {
            ++cycles.back().repairs;
        } else if (state == ComboState::Idle && !cycles.empty()) {
            cycles.back().flat = true;
            cycles.back().close_day = time.trading_day;
            cycles.back().closed = context.time;
            restart = true;
        }
    }

    void alert(const char* message, const ActionContext& context) noexcept override {
        if (++alerts[message] == 1) { alerts_log << time.trading_day << ',' << stamp(context.time) << ',' << session << ',' << message << '\n'; }
    }

    void decision(const Decision& value, const ActionContext& context) noexcept override {
        ++decisions_seen;
        if (value.kind == DecisionKind::OpenCheck) { opening[context.strategy_id - 1] = value; }
        if (value.kind == DecisionKind::CloseCheck &&
            (value.valuation.issue != QuoteIssue::None || !value.valuation.line.at_least(value.threshold))) { return; }
        if (value.kind == DecisionKind::Exit && !cycles.empty()) { cycles.back().reason = reason_name(value.exit_reason); }
        decisions_log << time.trading_day << ',' << stamp(context.time) << ',' << session << ',' << context.strategy_id << ','
            << static_cast<unsigned>(value.kind) << ',' << direction_name(value.direction) << ',' << name(value.valuation.issue) << ',';
        if (value.valuation.issue == QuoteIssue::None) { decisions_log << value.valuation.line.numerator / (10.0 * value.valuation.line.denominator); }
        decisions_log << ',' << value.threshold / 10.0 << ',' << value.valuation.costs[0] << ',' << value.valuation.costs[1] << ','
            << value.valuation.costs[2] << ',' << (value.kind == DecisionKind::Exit ? reason_name(value.exit_reason) : "")
            << ',' << configs[context.strategy_id - 1].spec.target[0] << ',' << configs[context.strategy_id - 1].spec.target[1] << '\n';
    }

    SimulatedVerification proof(const PortfolioEngine& engine, std::size_t index, std::uint32_t day) const {
        std::size_t active = 0;
        for (const auto& order : orders) { active += order.active && (order.order.request.key.reference >> 32) == index + 1; }
        const auto& candidate = engine.candidate(index);
        // 数量来自独立模拟柜台，不从核心持仓复制“正确答案”。
        return {candidate.cycle(), candidate.revision(), day, true, true, true, true, positions[index], active, false};
    }

    void verify_pending(PortfolioEngine& engine) {
        const auto pending = verifications;
        verifications.clear();
        for (const auto index : pending) {
            if (engine.on_verification(index, proof(engine, index, time.trading_day), time) != Result::Applied) {
                throw std::runtime_error("回放柜台与核心对账失败");
            }
        }
    }

    MonoNs next_cancel() const {
        MonoNs next = std::numeric_limits<MonoNs>::max();
        for (const auto& order : orders) {
            if (order.active && order.cancel_at) { next = std::min(next, order.cancel_at); }
        }
        return next;
    }

    MonoNs next_arrival() const {
        MonoNs next = std::numeric_limits<MonoNs>::max();
        if (probabilistic) {
            for (const auto& order : orders) {
                if (order.active && !order.arrival_processed) { next = std::min(next, order.eligible_at); }
            }
        }
        return next;
    }

    void acknowledge_cancels(PortfolioEngine& engine) {
        const auto count = orders.size();
        for (std::size_t index = 0; index < count; ++index) {
            auto& order = orders[index];
            if (!order.active || !order.cancel_at || order.cancel_at > time.mono_ns) { continue; }
            order.active = false;
            const OrderUpdate update{order.order.request.key, OrderState::Canceled, order.order.request.quantity,
                order.filled, order.order.request.quantity - order.filled};
            if (engine.on_update(update, time) != Result::Applied) { throw std::runtime_error("撤单回报未被核心接受"); }
        }
        verify_pending(engine);
    }

    // 一行对应一个档位；价格、数量、随机数与源盘口可逐项独立核对。
    void record_probability(const OutboundOrder& order, const Book& previous, const Book* next,
                            const ProbabilityEvidence& evidence) {
        probabilities_log << time.trading_day << ',' << stamp(time.mono_ns) << ',' << time.mono_ns << ',' << session << ','
            << order.request.key.reference << ',' << order.instrument << ',' << (order.side == Side::Buy ? "buy" : "sell") << ','
            << previous.received_ns << ',' << (next ? next->received_ns : 0) << ',' << evidence.status << ','
            << evidence.elapsed_fraction << ',' << evidence.retention << ',' << evidence.adverse << ',' << evidence.unit_probability << ','
            << evidence.full_probability << ',' << evidence.available << ',' << evidence.slot_start << ',' << evidence.allocated << ','
            << evidence.filled << ',' << std::fixed << std::setprecision(1) << evidence.price / 10.0
            << ',' << std::defaultfloat << std::setprecision(17);
        for (std::size_t index = 0; index < evidence.draws.size(); ++index) {
            if (index) {
                probabilities_log << ';';
            }
            probabilities_log << evidence.draws[index];
        }
        probabilities_log << ',' << evidence.level << '\n';
    }

    // 未来盘口只在模拟柜台内使用；核心策略只看到已经到时的known。
    void collect_probability_fills(const std::map<InstrumentId, Book>& known,
                                   const std::map<InstrumentId, Book>& future, std::vector<TradeFill>& fills) {
        for (auto& resting : orders) {
            const auto& order = resting.order;
            const auto found = known.find(order.instrument);
            if (!resting.active || time.mono_ns < resting.eligible_at || found == known.end() ||
                resting.last_attempt_book_ns == found->second.received_ns) {
                continue;
            }
            const auto right = future.find(order.instrument);
            const auto* next = right == future.end() ? nullptr : &right->second;
            for (const auto& evidence : matcher.attempt(found->second, next, resting, time.mono_ns)) {
                record_probability(order, found->second, next, evidence);
                if (evidence.filled) {
                    fills.push_back({{1, 1, time.trading_day, session, ++trade_sequence}, order.request.key,
                        order.instrument, order.side, order.open_close, evidence.filled, evidence.price});
                }
            }
        }
    }

    // 独立柜台先更新自己的持仓、成本和费用，再向核心发送成交回报。
    // 对账使用这份独立状态，不能复制核心持仓作为“核对成功”的证明。
    void apply_simulated_fill(PortfolioEngine& engine, const TradeFill& fill) {
        const auto owner = (fill.order.reference >> 32) - 1;
        std::size_t leg = 0;
        while (leg < 3 && configs[owner].spec.contracts[leg].spec.instrument != fill.instrument) {
            ++leg;
        }
        if (leg == 3) {
            throw std::runtime_error("模拟成交合约未登记");
        }
        positions[owner][leg] += fill.side == Side::Buy ? fill.quantity : -fill.quantity;
        const auto multiplier = configs[owner].spec.contracts[leg].spec.multiplier;
        auto& position = costs[fill.instrument];
        const auto amount = fill.price * multiplier * 10 * fill.quantity;
        std::int64_t realized = 0;
        if (fill.open_close == OpenClose::Open) {
            if (position.quantity && ((position.quantity > 0) != (fill.side == Side::Buy))) {
                throw std::runtime_error("模拟柜台开仓方向冲突");
            }
            position.quantity += fill.side == Side::Buy ? fill.quantity : -fill.quantity;
            position.cost_cents += amount;
        } else {
            if (std::abs(position.quantity) < fill.quantity || ((position.quantity > 0) == (fill.side == Side::Buy))) {
                throw std::runtime_error("模拟柜台超额平仓或方向错误");
            }
            const auto basis = position.cost_cents * fill.quantity / std::abs(position.quantity);
            realized = position.quantity > 0 ? amount - basis : basis - amount;
            position.quantity += fill.side == Side::Buy ? fill.quantity : -fill.quantity;
            position.cost_cents -= basis;
        }
        const auto fee = capital.policy.enabled ? capital.fee(fill) : fill.quantity * (leg == 0 ? future_fee : option_fee);
        if (capital.policy.enabled) {
            capital.on_fill(fill, fee);
        }
        gross += realized;
        fees += fee;
        cycles.back().gross_cents += realized;
        cycles.back().fee_cents += fee;
        ++cycles.back().fills;
        fills_log << time.trading_day << ',' << stamp(time.mono_ns) << ',' << time.mono_ns << ',' << session << ','
            << fill.order.reference << ',' << fill.key.reference << ',' << fill.instrument << ',' << (fill.side == Side::Buy ? "buy" : "sell")
            << ',' << static_cast<unsigned>(fill.open_close) << ',' << fill.quantity << ',' << fill.price / 10.0 << ',' << fee << ',' << realized << '\n';
        if (engine.on_fill(fill, time) != Result::Applied) {
            throw std::runtime_error("成交回报未被核心接受");
        }
    }

    // 先收集本事件所有成交，再依序回报；避免回调中新订单混入当前撮合批次。
    void match(PortfolioEngine& engine, const std::vector<Book>& batch,
               const std::map<InstrumentId, Book>& known, const std::map<InstrumentId, Book>& future) {
        std::vector<TradeFill> fills;
        if (probabilistic) {
            collect_probability_fills(known, future, fills);
        } else for (const auto& book : batch) {
            for (const auto& match : match_next_quote(book, time.mono_ns, orders, matcher.policy().depth_limit)) {
                const auto& order = orders[match.order_index].order;
                fills.push_back({{1, 1, time.trading_day, session, ++trade_sequence}, order.request.key,
                    order.instrument, order.side, order.open_close, match.quantity, match.price});
            }
        }
        for (const auto& fill : fills) {
            apply_simulated_fill(engine, fill);
        }
        verify_pending(engine);
    }
};

PortfolioPolicy policy_for(const std::vector<std::uint32_t>& days, std::size_t index, std::uint64_t session, bool scheduled_exit_enabled, const BacktestStrategyPolicy& strategy) {
    PortfolioPolicy policy;
    policy.acknowledgement = SimulationChoice::ExplicitSimulationOnly;
    policy.day_count = days.size() - index;
    std::copy(days.begin() + static_cast<std::ptrdiff_t>(index), days.end(), policy.trading_days.begin());
    policy.account = 1;
    policy.session = session;
    policy.clock_epoch = 1;
    policy.max_active_combos = 1;
    policy.utilization_limit_bps = 8000;
    policy.funds_freshness_ns = 86400 * second;
    policy.submit_budget_per_day = 10000;
    policy.cancel_budget_per_day = 10000;
    policy.morning_open = 34200;
    policy.morning_close = 41400;
    policy.afternoon_open = 46800;
    policy.close = 53820;
    policy.last_open = 53400;
    policy.strike_step_points = 100;
    policy.relaxation_seconds = {37800, 48600, 52200};
    for (std::size_t stage = 0; stage < strategy.exit_thresholds.size(); ++stage) {
        policy.exit_threshold_tenths[stage] = static_cast<int>(strategy.exit_thresholds[stage]);
    }
    policy.force_exit_second = 53400;
    policy.final_exit_second = 53700;
    policy.scheduled_exit_enabled = scheduled_exit_enabled;
    return policy;
}

std::vector<CandidateConfig> candidates(std::uint32_t day, PriceUnits atm, const BacktestStrategyPolicy& strategy, const BacktestUniverse& universe) {
    std::vector<CandidateConfig> result;
    for (int offset = -2; offset <= 2; ++offset) {
        const auto strike = atm + offset * 1000;
        if (strike < universe.first_strike * 10 || strike > universe.last_strike * 10) { throw std::runtime_error("ATM窗口超出录制的行权价范围"); }
        if (!universe.strikes.empty() && !std::binary_search(universe.strikes.begin(), universe.strikes.end(), strike / 10)) {
            throw std::runtime_error("ATM五档窗口缺少真实录制合约，拒绝补造行情");
        }
        CandidateConfig config;
        config.spec.target = {1, 2, 2};
        config.spec.trading_day = day;
        config.spec.clock_epoch = 1;
        const auto call = static_cast<InstrumentId>(2 + (strike / 10 - universe.first_strike) / 100 * 2);
        config.spec.contracts[0] = {{1, 10, 2, 200, 1}, ContractKind::Future, 1, universe.expiry, 0, 2, max_price};
        config.spec.contracts[1] = {{call, 10, 2, 100, 1}, ContractKind::Call, 1, universe.expiry, strike, 2, max_price};
        config.spec.contracts[2] = {{call + 1, 10, 2, 100, 1}, ContractKind::Put, 1, universe.expiry, strike, 2, max_price};
        config.quotes = {second, 100'000'000, 100'000'000, 1000};
        config.quotes.market_data_mode = MarketDataMode::OfflineSimulation;
        config.quotes.depth_limit = strategy.quote_depth;
        auto& execution = config.execution;
        execution.acknowledgement = SimulationChoice::ExplicitSimulationOnly;
        execution.limit_policy = LimitPolicy::ConfiguredDepth;
        execution.version = 1;
        execution.open_threshold = strategy.open_threshold;
        execution.repair_threshold = strategy.repair_threshold;
        execution.exit_threshold = strategy.exit_thresholds[0];
        execution.opening_timeout = 5 * second;
        execution.observation_timeout = 2 * second;
        execution.cancel_timeout = second;
        execution.exit_timeout = 60 * second;
        execution.verification_timeout = second;
        execution.max_repairs = 2;
        execution.max_close_rounds = 16;
        execution.submit_budget = 96;
        execution.cancel_budget = 96;
        execution.reprice_zero_fill = true;
        config.margin_reservation = 10'000'000;
        result.push_back(config);
    }
    return result;
}

// 配置深度内允许的整份组合数；不是某一条腿的手数。
struct OpeningLiquidity {
    Quantity units{1};
    bool opportunity{};
};

// 先以三腿1:2:2检查报价，再决定批量手数，不能把单腿可见量当组合份数。
OpeningLiquidity opening_liquidity(const CandidateConfig& candidate, const std::map<InstrumentId, Book>& known,
                                   SessionTime time, Quantity max_batch_units, const OpeningFilter* opening_filter) {
    QuoteCalculator quotes(candidate.spec, candidate.quotes);
    for (const auto& contract : candidate.spec.contracts) {
        const auto found = known.find(contract.spec.instrument);
        if (found != known.end()) {
            quotes.accept(found->second, time.mono_ns);
        }
    }
    // 每一个批量档都重算加权价，不能把一份的好价格套到五份的更深盘口上。
    for (Quantity units = max_batch_units; units >= 1; --units) {
        quotes.set_target({units, 2 * units, 2 * units});
        for (const auto direction : {Direction::SellSynthetic, Direction::BuySynthetic}) {
            const auto valuation = quotes.value(direction, time.mono_ns);
            if (valuation.issue != QuoteIssue::None) {
                continue;
            }
            if (opening_filter && opening_filter->dynamic_terms_enabled()) {
                // 资金预算前的份数搜索也必须使用该份数的历史门槛，不能偷偷保留固定7点。
                auto sized_candidate = candidate;
                sized_candidate.spec.target = {units, 2 * units, 2 * units};
                if (opening_filter->allow(sized_candidate, direction, valuation, time)) {
                    return {units, true};
                }
            } else if (valuation.line.at_least(candidate.execution.open_threshold)) {
                return {units, true};
            }
        }
    }
    return {1, false};
}

// 从流动性上限逐份下调，保留原来至少尝试一份的预算口径；最终开仓仍受账户门禁约束。
std::int64_t resize_opening_candidate(CandidateConfig& candidate, ReplayPort& port,
                                      Quantity liquidity_units, const CapitalSnapshot& value) {
    std::int64_t reservation = 0;
    for (Quantity units = liquidity_units; units >= 1; --units) {
        candidate.spec.target = {units, 2 * units, 2 * units};
        reservation = port.capital.opening_reservation(candidate);
        if (reservation <= value.collateral * port.capital.policy.liquidation_utilization) { break; }
    }
    return reservation;
}

// 同候选每分钟仅记录一次资金机会，避免逐tick输出放大离线报告。
void record_opening_budget(PortfolioEngine& engine, ReplayPort& port, std::size_t index,
                           const CapitalSnapshot& value, OpeningLiquidity liquidity, std::int64_t reservation) {
    const auto& candidate = port.configs[index];
    const auto liquidity_units = liquidity.units;
    const bool opportunity = liquidity.opportunity;
    if (opportunity && engine.active_count() == 0 && !port.capital_risk_latched && port.last_budget_minute[index] != port.time.mono_ns / 60'000'000'000ULL) {
        port.last_budget_minute[index] = port.time.mono_ns / 60'000'000'000ULL;
        const auto required = reservation / port.capital.policy.liquidation_utilization;
        port.budgets_log << std::setprecision(18) << port.time.trading_day << ',' << stamp(port.time.mono_ns) << ',' << port.time.mono_ns
            << ',' << port.session << ',' << index + 1 << ',' << candidate.spec.contracts[1].strike / 10 << ',' << candidate.spec.target[0]
            << ',' << liquidity_units << ',' << required << ',' << value.collateral << ',' << (required <= value.collateral) << '\n';
    }
}

// 已加锁的组合只登记已反映预占；空闲候选才允许调整目标份数。
void update_candidate_budgets(PortfolioEngine& engine, ReplayPort& port, AccountFunds& account,
                              const CapitalSnapshot& value, const std::map<InstrumentId, Book>& known) {
    for (std::size_t index = 0; index < port.configs.size(); ++index) {
        if (engine.candidate(index).locked()) {
            account.reflected_cycles[account.reflected_count++] = engine.reservation_token(index);
            continue;
        }
        auto& candidate = port.configs[index];
        const auto liquidity = opening_liquidity(candidate, known, port.time,
            static_cast<Quantity>(port.capital.policy.max_batch_units), port.opening_filter);
        const auto reservation = resize_opening_candidate(candidate, port, liquidity.units, value);
        if (engine.update_opening_reservation(index, reservation, candidate.spec.target) != Result::Applied) {
            throw std::runtime_error("动态开仓资金预算更新失败");
        }
        record_opening_budget(engine, port, index, value, liquidity, reservation);
    }
}

// 资金快照更新与开仓选优分离：先估值，待整批盘口安装后才允许发单。
void funds(PortfolioEngine& engine, ReplayPort& port, std::uint64_t sequence, const std::map<InstrumentId, Book>& known) {
    AccountFunds account;
    account.trading_day = port.time.trading_day;
    account.received_ns = port.time.mono_ns;
    account.sequence = sequence;
    account.equity = 100'000'000 + port.gross - port.fees;
    account.complete = true;
    if (port.capital.policy.enabled) {
        port.capital.observe(known, port.time);
        const auto value = port.capital.value(port.time, port.orders);
        const bool trigger = !port.capital_risk_latched &&
            (value.collateral <= 0 || (engine.active_count() != 0 && port.capital.breach(value)));
        port.capital_risk_latched |= trigger;
        port.capital.record(port.time, value, port.trade_sequence, port.submissions + port.cancellations, trigger, port.capital_risk_latched);
        // 已归零会话等待归档时只更新资金账，不让资金回报再次触发旧会话选优。
        if (port.restart) { return; }
        if (port.capital_risk_latched) { engine.stop(port.time, ExitReason::AccountRisk); }
        // 负现金仍记录真实金额并继续撤平，不能伪造正权益快照。
        if (value.collateral <= 0) { return; }
        account.equity = static_cast<std::int64_t>(std::floor(value.collateral));
        account.margin_used = static_cast<std::int64_t>(std::ceil(value.margin));
        account.frozen_open = static_cast<std::int64_t>(std::ceil(value.frozen));
        update_candidate_budgets(engine, port, account, value, known);
    }
    // 新资金已按本批盘口估值，开仓选优延后到on_books安装同批盘口之后。
    if (engine.on_funds(account, port.time, !port.capital.policy.enabled) != Result::Applied) { throw std::runtime_error("模拟资金快照失败"); }
}

// 仅离线回测使用同步文件输出；交易核心热路径不得调用此函数。
void write_run_outputs(const fs::path& output, ReplayPort& port, const PortfolioEngine* engine,
                       std::ofstream& daily, std::ofstream& inputs,
                       std::uint64_t total_rows, std::uint64_t total_batches, bool stopped,
                       const std::string& stop_reason, std::uint32_t stop_day, MonoNs stop_time,
                       MonoNs latency_ns, bool probabilistic, ProbabilityPolicy probability_policy,
                       CapitalPolicy capital_policy, unsigned retained_percent) {
    port.capital.finish();
    if (capital_policy.enabled) {
        port.budgets_log.flush();
        if (!port.budgets_log) { throw std::runtime_error("开仓资金预算日志写入失败"); }
    }
    std::ofstream cycles(output / "cycles.csv");
    cycles << "session,open_day,open_time,close_day,close_time,strike,direction,entry_line,exit_reason,reached_holding,flat_verified,orders,cancels,fill_events,repair_rounds,realized_gross_cents,fee_cents,units\n";
    for (const auto& cycle : port.cycles) {
        cycles << cycle.session << ',' << cycle.open_day << ',' << stamp(cycle.opened) << ',' << cycle.close_day << ','
            << (cycle.flat ? stamp(cycle.closed) : "") << ',' << cycle.strike / 10 << ',' << direction_name(cycle.direction) << ',' << cycle.entry_line
            << ',' << cycle.reason << ',' << cycle.held << ',' << cycle.flat << ',' << cycle.orders << ',' << cycle.cancels << ',' << cycle.fills
            << ',' << cycle.repairs << ',' << cycle.gross_cents << ',' << cycle.fee_cents << ',' << cycle.units << '\n';
    }
    std::ofstream positions(output / "positions.csv");
    positions << "instrument,quantity,cost_cents\n";
    for (const auto& [instrument, position] : port.costs) {
        if (position.quantity) { positions << instrument << ',' << position.quantity << ',' << position.cost_cents << '\n'; }
    }
    std::ofstream summary(output / "engine-summary.json");
    summary << "{\"rows\":" << total_rows << ",\"batches\":" << total_batches << ",\"cycles\":" << port.cycles.size()
        << ",\"orders\":" << port.submissions << ",\"cancels\":" << port.cancellations << ",\"fill_events\":" << port.trade_sequence
        << ",\"realized_gross_cents\":" << port.gross << ",\"fee_cents\":" << port.fees << ",\"active\":" << engine->active_count()
        << ",\"gate\":\"" << name(engine->gate()) << "\",\"execution_stopped\":" << (stopped ? "true" : "false")
        << ",\"stop_reason\":\"" << stop_reason << "\",\"stop_day\":" << stop_day << ",\"stop_time\":\"" << stamp(stop_time)
        << "\",\"decision_events\":" << port.decisions_seen << ",\"latency_ms\":" << std::setprecision(9) << latency_ns / 1'000'000.L
        << ",\"model\":\"" << (probabilistic ? "probability_bridge_depth_v2" : "legacy_next_quote") << "\",\"seed\":" << probability_policy.seed
        << ",\"loss_weight\":" << probability_policy.loss_weight << ",\"shared_fraction\":" << probability_policy.shared_fraction
        << ",\"quote_depth\":" << probability_policy.depth_limit
        << ",\"max_bridge_gap_ms\":" << probability_policy.max_gap_ns / 1'000'000;
    if (retained_percent != 100) {
        summary << ",\"depth_retained_percent\":" << retained_percent;
    }
    summary << "}\n";
    for (auto* stream : {&daily, &inputs, &cycles, &positions, &summary, &port.fills_log, &port.orders_log, &port.decisions_log, &port.alerts_log, &port.probabilities_log}) {
        stream->flush();
        if (!*stream) { throw std::runtime_error("回测输出写入失败"); }
    }
}

void run(const fs::path& root, std::uint32_t from, std::uint32_t through, const fs::path& output,
         MonoNs latency_ns, std::int64_t future_fee, std::int64_t option_fee,
         bool probabilistic, ProbabilityPolicy probability_policy, CapitalPolicy capital_policy, bool scheduled_exit_enabled,
         const BacktestStrategyPolicy& strategy, unsigned retained_percent, const BacktestUniverse& universe, const OpeningFilter* opening_filter) {
    std::map<std::uint32_t, fs::path> folders;
    for (const auto& week : fs::directory_iterator(root)) {
        if (!week.is_directory()) { continue; }
        for (const auto& day : fs::directory_iterator(week.path())) {
            const auto text = day.path().filename().string();
            if (!day.is_directory() || text.size() != 8 || text.find_first_not_of("0123456789") != std::string::npos) { continue; }
            const auto date = static_cast<std::uint32_t>(std::stoul(text));
            if (date >= from && date <= through && !folders.emplace(date, day.path()).second) { throw std::runtime_error("重复交易日期目录"); }
        }
    }
    if (folders.empty() || folders.size() > PortfolioPolicy{}.trading_days.size() || from > through || through >= universe.expiry || latency_ns < 1000 || latency_ns > 5 * second || future_fee < 0 || option_fee < 0) {
        throw std::runtime_error("回测范围、到期日或延迟/费用参数无效");
    }
    fs::create_directories(output);
    std::vector<std::uint32_t> days;
    for (const auto& [day, folder] : folders) { (void)folder; days.push_back(day); }
    ReplayPort port(output, latency_ns, future_fee, option_fee, probabilistic, probability_policy, capital_policy, universe.first_strike);
    port.opening_filter = opening_filter;
    std::ofstream daily(output / "daily.csv");
    std::ofstream inputs(output / "inputs.csv");
    daily << "day,rows,batches,proxy_atm,cycles_started,cycles_flat,orders,cancels,fill_events,realized_gross_cents,fee_cents,active,gate,execution_stopped\n";
    inputs << "day,instrument,symbol,rows,bytes\n";
    std::unique_ptr<PortfolioEngine> engine;
    std::map<InstrumentId, Book> known;
    std::uint64_t total_rows = 0;
    std::uint64_t total_batches = 0;
    std::uint64_t funds_sequence = 0;
    bool stopped = false;
    std::string stop_reason;
    std::uint32_t stop_day = 0;
    MonoNs stop_time = 0;
    for (std::size_t day_index = 0; day_index < days.size(); ++day_index) {
        const auto day = days[day_index];
        known.clear();
        std::vector<std::unique_ptr<CsvTickReader>> readers;
        const auto symbols = universe.symbols();
        std::vector<bool> available;
        for (std::size_t index = 0; index < symbols.size(); ++index) {
            readers.push_back(std::make_unique<CsvTickReader>(folders.at(day) / (symbols[index] + ".csv"), universe.instrument_id(index), day, day_index, retained_percent, universe.allow_empty_options && index != 0));
            available.push_back(readers.back()->next());
        }
        const auto first_future = readers[0]->tick();
        const auto atm = ((first_future.last + 500) / 1000) * 1000;
        port.time = {day, 34200, (day_index + 1) * 86400 * second + 34200 * second};
        const auto cycles_before = port.cycles.size();
        const auto flat_before = std::count_if(port.cycles.begin(), port.cycles.end(), [](const auto& cycle) { return cycle.flat; });
        const auto orders_before = port.submissions;
        const auto cancels_before = port.cancellations;
        const auto fills_before = port.trade_sequence;
        const auto gross_before = port.gross;
        const auto fees_before = port.fees;
        if (engine && !stopped) {
            std::array<SimulatedVerification, 5> proofs;
            for (std::size_t index = 0; index < proofs.size(); ++index) { proofs[index] = port.proof(*engine, index, day); }
            if (engine->roll_day(port.time, proofs, day_index + 1) != Result::Applied) {
                stopped = true;
                stop_reason = "rollover_unresolved";
                stop_day = day;
                stop_time = port.time.mono_ns;
            } else {
                funds(*engine, port, ++funds_sequence, known);
                // 昨日已归零的候选不能沿用旧ATM窗口；持仓未平时则保留原组合。
                if (engine->active_count() == 0) { port.restart = true; }
            }
        }
        bool atm_seeded = false;
        std::uint64_t batches = 0;
        MonoNs next_timer = port.time.mono_ns;
        while (true) {
            MonoNs next_market = std::numeric_limits<MonoNs>::max();
            // 仅模拟柜台接收每个合约的下一张盘口；策略只接收known及已到时的batch。
            std::map<InstrumentId, Book> future;
            for (std::size_t index = 0; index < readers.size(); ++index) {
                if (available[index]) {
                    next_market = std::min(next_market, readers[index]->tick().book.received_ns);
                    future.emplace(universe.instrument_id(index), readers[index]->tick().book);
                }
            }
            if (next_market == std::numeric_limits<MonoNs>::max()) { break; }
            if (engine && !stopped && engine->active_count() != 0) {
                const auto next = std::min({next_timer, port.next_cancel(), port.next_arrival()});
                if (next < next_market) {
                    port.time = {day, static_cast<unsigned>(next / second % 86400), next};
                    engine->advance(port.time);
                    port.acknowledge_cancels(*engine);
                    if (probabilistic) { port.match(*engine, {}, known, future); }
                    if (capital_policy.enabled) { funds(*engine, port, ++funds_sequence, known); }
                    next_timer = next + 100'000'000;
                    if (engine->gate() == Gate::Trading) { continue; }
                    stopped = true;
                    stop_reason = "core_gate_" + std::string(name(engine->gate()));
                    stop_day = day;
                    stop_time = next;
                }
            }
            port.time = {day, static_cast<unsigned>(next_market / second % 86400), next_market};
            next_timer = next_market + 100'000'000;
            std::vector<Book> batch;
            for (std::size_t index = 0; index < readers.size(); ++index) {
                if (available[index] && readers[index]->tick().book.received_ns == next_market) {
                    batch.push_back(readers[index]->tick().book);
                    const auto instrument = universe.instrument_id(index);
                    known[instrument] = readers[index]->tick().book;
                    available[index] = readers[index]->next();
                    if (available[index]) { future[instrument] = readers[index]->tick().book; }
                    else { future.erase(instrument); }
                }
            }
            ++batches;
            if (stopped) {
                if (capital_policy.enabled) {
                    port.capital.observe(known, port.time);
                    port.capital.record(port.time, port.capital.value(port.time, port.orders), port.trade_sequence,
                        port.submissions + port.cancellations, false, port.capital_risk_latched);
                }
                continue;
            }
            if (!engine || port.restart) {
                if (engine && (engine->active_count() != 0 || engine->gate() != Gate::Trading || !port.verifications.empty())) {
                    throw std::runtime_error("不能归档未核对归零的回放会话");
                }
                for (const auto& order : port.orders) { if (order.active) { throw std::runtime_error("归档时仍有模拟在途"); } }
                for (const auto& [instrument, position] : port.costs) {
                    (void)instrument;
                    if (position.quantity || position.cost_cents) { throw std::runtime_error("归档时仍有模拟持仓"); }
                }
                port.orders.clear();
                port.positions = {};
                port.restart = false;
                port.configs = candidates(day, atm, strategy, universe);
                auto policy = policy_for(days, day_index, ++port.session, scheduled_exit_enabled, strategy);
                if (capital_policy.enabled) { policy.utilization_limit_bps = static_cast<unsigned>(std::llround(capital_policy.liquidation_utilization * 10000)); }
                engine = std::make_unique<PortfolioEngine>(policy, port.configs, port, opening_filter);
                funds(*engine, port, ++funds_sequence, known);
                atm_seeded = false;
                batch.clear();
                for (const auto& [instrument, book] : known) { (void)instrument; batch.push_back(book); }
            }
            if (!atm_seeded && next_market >= first_future.book.received_ns) {
                if (engine->on_future_trade(1, first_future.last, port.time) != Result::Applied) { throw std::runtime_error("离线ATM代理设置失败"); }
                atm_seeded = true;
            }
            // 已到期的撤单先确认；随后撮合旧订单，最后把整个新批次交给策略。
            port.acknowledge_cancels(*engine);
            port.match(*engine, batch, known, future);
            if (capital_policy.enabled) { funds(*engine, port, ++funds_sequence, known); }
            if (!port.restart) { engine->on_books(batch, port.time); }
            port.verify_pending(*engine);
            if (engine->gate() != Gate::Trading) {
                stopped = true;
                stop_reason = "core_gate_" + std::string(name(engine->gate()));
                stop_day = day;
                stop_time = next_market;
            }
        }
        std::uint64_t rows = 0;
        for (std::size_t index = 0; index < readers.size(); ++index) {
            rows += readers[index]->rows();
            inputs << day << ',' << universe.instrument_id(index) << ',' << symbols[index] << ',' << readers[index]->rows() << ','
                << fs::file_size(folders.at(day) / (symbols[index] + ".csv")) << '\n';
        }
        total_rows += rows;
        total_batches += batches;
        const auto flat_now = std::count_if(port.cycles.begin(), port.cycles.end(), [](const auto& cycle) { return cycle.flat; });
        daily << day << ',' << rows << ',' << batches << ',' << atm / 10 << ',' << port.cycles.size() - cycles_before << ',' << flat_now - flat_before
            << ',' << port.submissions - orders_before << ',' << port.cancellations - cancels_before << ',' << port.trade_sequence - fills_before
            << ',' << port.gross - gross_before << ',' << port.fees - fees_before << ',' << engine->active_count() << ',' << name(engine->gate()) << ',' << stopped << '\n';
        std::cout << "DAY " << day << " rows=" << rows << " cycles=" << port.cycles.size() - cycles_before << " gross_realized="
            << (port.gross - gross_before) / 100.0 << " active=" << engine->active_count() << " gate=" << name(engine->gate()) << " stopped=" << stopped << std::endl;
    }
    write_run_outputs(output, port, engine.get(), daily, inputs, total_rows, total_batches,
                      stopped, stop_reason, stop_day, stop_time, latency_ns, probabilistic,
                      probability_policy, capital_policy, retained_percent);
}
}

int option_arb::run_backtest_cli(int argc, char** argv) {
    try {
        if (argc != 8 && argc != 13 && argc != 14 && argc != 15 && argc != 16 && argc != 17 && argc != 18 && argc != 19) { throw std::runtime_error("用法: option_arb_backtest ROOT START END OUTPUT LATENCY_MS FUTURE_FEE_CENTS OPTION_FEE_CENTS [probability-bridge|next-quote WEIGHT SEED SHARED MAX_GAP_MS [CAPITAL_CONFIG或- [scheduled|spread-only [STRATEGY_CONFIG [DEPTH_RETAINED_PERCENT [UNIVERSE_CONFIG [ENTRY_FILTER_CSV]]]]]]]"); }
        ProbabilityPolicy probability_policy;
        bool probabilistic = false;
        if (argc >= 13) {
            const std::string model(argv[8]);
            if (model != "probability-bridge" && model != "next-quote") { throw std::runtime_error("未知撮合模型"); }
            probabilistic = model == "probability-bridge";
            probability_policy.loss_weight = std::stod(argv[9]);
            probability_policy.seed = std::stoull(argv[10]);
            probability_policy.shared_fraction = std::stod(argv[11]);
            probability_policy.max_gap_ns = std::stoull(argv[12]) * 1'000'000;
        }
        const std::string exit_mode = argc >= 15 ? argv[14] : "scheduled";
        if (exit_mode != "scheduled" && exit_mode != "spread-only") { throw std::runtime_error("未知退出模式"); }
        const auto strategy = argc >= 16 ? BacktestStrategyPolicy::read(argv[15]) : BacktestStrategyPolicy{};
        unsigned retained_percent = 100;
        if (argc >= 17) {
            const std::string text(argv[16]);
            if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) {
                throw std::invalid_argument("深度保留比例必须是整数百分比");
            }
            const auto value = std::stoul(text);
            if (value == 0 || value > 100) {
                throw std::invalid_argument("深度保留比例必须为1到100");
            }
            retained_percent = static_cast<unsigned>(value);
        }
        probability_policy.depth_limit = strategy.quote_depth;
        const auto capital_policy = argc >= 14 && std::string(argv[13]) != "-" ? CapitalPolicy::read(argv[13]) : CapitalPolicy{};
        const auto universe = argc >= 18 ? BacktestUniverse::read(argv[17]) : BacktestUniverse{};
        std::unique_ptr<BacktestEntryFilter> opening_filter;
        if (argc == 19) { opening_filter = std::make_unique<BacktestEntryFilter>(argv[18]); }
        if (opening_filter && opening_filter->dynamic_terms_enabled() && exit_mode != "spread-only") {
            throw std::runtime_error("历史动态目标实验必须显式关闭定时强退");
        }
        run(argv[1], static_cast<std::uint32_t>(std::stoul(argv[2])), static_cast<std::uint32_t>(std::stoul(argv[3])), argv[4],
            parse_latency(argv[5]), std::stoll(argv[6]), std::stoll(argv[7]), probabilistic, probability_policy, capital_policy, exit_mode == "scheduled", strategy, retained_percent, universe, opening_filter.get());
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "回测失败: " << error.what() << '\n';
        return 1;
    }
}
