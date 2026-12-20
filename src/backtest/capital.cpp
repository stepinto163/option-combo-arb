#include "option_arb/backtest/capital.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <limits>
#include <stdexcept>
#include <set>

namespace option_arb {
namespace {
// 把交易日与日内纳秒换成连续日历秒，用于按实际日历天数计融资利息。
long double calendar_seconds(SessionTime time) {
    using namespace std::chrono;
    const auto date = year{static_cast<int>(time.trading_day / 10000)} /
        month{time.trading_day / 100 % 100} / day{time.trading_day % 100};
    if (!date.ok()) { throw std::runtime_error("融资计息日期无效"); }
    return sys_days{date}.time_since_epoch().count() * 86400.L +
        static_cast<long double>(time.mono_ns % 86'400'000'000'000ULL) / 1e9L;
}
// 合约号偶数代表认购期权、奇数代表认沽，仅用于资金模型的保证金公式。
bool call(InstrumentId instrument) { return instrument % 2 == 0; }
// 无抵押品时返回一个极大利用率，避免除零并触发风控。
long double ratio(long double used, long double collateral) {
    return collateral > 0 ? used / collateral : 1e6L;
}
}

// 资金配置逐字段读取，未知或重复字段直接报错，不静默忽略。
CapitalPolicy CapitalPolicy::read(const std::filesystem::path& path) {
    CapitalPolicy policy;
    policy.enabled = true;
    std::map<std::string, long double*> fields{
        {"initial_cents", &policy.initial_cents}, {"borrowed_cents", &policy.borrowed_cents},
        {"annual_rate", &policy.annual_rate}, {"funding_spread_bps", &policy.funding_spread_bps},
        {"day_basis", &policy.day_basis}, {"future_margin_rate", &policy.future_margin_rate},
        {"option_margin_rate", &policy.option_margin_rate}, {"option_floor", &policy.option_floor},
        {"open_utilization", &policy.open_utilization}, {"warning_utilization", &policy.warning_utilization},
        {"liquidation_utilization", &policy.liquidation_utilization}, {"stress_utilization", &policy.stress_utilization},
        {"stress_move", &policy.stress_move}, {"stress_time_value_multiplier", &policy.stress_time_value_multiplier},
        {"stress_margin_multiplier", &policy.stress_margin_multiplier}, {"future_fee_rate", &policy.future_fee_rate},
        {"future_close_today_rate", &policy.future_close_today_rate}, {"option_fee_cents", &policy.option_fee_cents},
        {"max_batch_units", &policy.max_batch_units}};
    std::ifstream input(path);
    if (!input) { throw std::runtime_error("无法读取资金配置"); }
    std::set<std::string> seen;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') { line.pop_back(); }
        if (line.empty() || line.front() == '#') { continue; }
        const auto split = line.find('=');
        const auto key = line.substr(0, split);
        // entry_mode 只接受 batch：分批增仓（staged）尚未实现/验收，且明确不自动回退。
        if (key == "entry_mode" && split != std::string::npos && seen.insert(key).second) {
            if (line.substr(split + 1) != "batch") { throw std::runtime_error("分批增仓尚未实现/验收；当前仅支持entry_mode=batch，不自动回退"); }
            continue;
        }
        if (split == std::string::npos || !fields.contains(key) || !seen.insert(key).second) {
            throw std::runtime_error("资金配置存在未知或重复字段");
        }
        std::size_t used = 0;
        const auto number = std::stold(line.substr(split + 1), &used);
        if (used != line.size() - split - 1 || !std::isfinite(number) || number < 0) {
            throw std::runtime_error("资金配置不是非负有限数");
        }
        *fields.at(key) = number;
    }
    // 保证金率、利率、利用率、压力参数与费率都有硬边界；越界即拒绝运行。
    if (policy.initial_cents < 100 || policy.initial_cents > 1e11L || policy.borrowed_cents > policy.initial_cents ||
        policy.annual_rate > 1 || policy.funding_spread_bps > 10000 || (policy.day_basis != 365 && policy.day_basis != 360) ||
        policy.future_margin_rate <= 0 || policy.future_margin_rate > 1 || policy.option_margin_rate <= 0 || policy.option_margin_rate > 1 ||
        policy.option_floor <= 0 || policy.option_floor > 1 || policy.open_utilization <= 0 ||
        policy.open_utilization > policy.warning_utilization || policy.warning_utilization >= policy.liquidation_utilization ||
        policy.liquidation_utilization > 1 || policy.stress_utilization <= 0 || policy.stress_utilization > 1 ||
        policy.stress_move > .5 || policy.stress_time_value_multiplier < 1 || policy.stress_time_value_multiplier > 10 ||
        policy.stress_margin_multiplier < 1 || policy.stress_margin_multiplier > 5 || policy.future_fee_rate > .1 ||
        policy.future_close_today_rate > .1 || policy.option_fee_cents > 1e6L || policy.max_batch_units < 1 ||
        policy.max_batch_units > 5 || std::floor(policy.max_batch_units) != policy.max_batch_units) {
        throw std::runtime_error("资金、利率、保证金或压力阈值配置越界");
    }
    return policy;
}

// 快照表头固定，报告生成器按列名解析，改动需同步修改图表元数据。
// 打开 capital.csv 与 capital-positions.csv 两份资金审计文件，18 位精度。
BacktestCapital::BacktestCapital(CapitalPolicy config, const std::filesystem::path& output, int first_strike)
    : policy(config), first_strike_(first_strike), output_(output) {
    if (!policy.enabled) { return; }
    snapshots_.open(output / "capital.csv");
    marks_.open(output / "capital-positions.csv");
    if (!snapshots_ || !marks_) { throw std::runtime_error("无法创建资金审计文件"); }
    snapshots_ << std::setprecision(18);
    marks_ << std::setprecision(18);
    snapshots_ << "frame,day,mono_ns,calendar_seconds,fill_count,order_event_count,collateral_cents,equity_cents,margin_cents,frozen_cents,available_cents,interest_cents,fee_cents,stress_available_cents,stress_utilization,stale,trigger,latched\n";
    marks_ << "frame,instrument,quantity,cost_cents,mark_points,underlying_points,book_day,book_ns,margin_cents\n";
}

// 只维护资金估值的私有盘口副本；策略与模拟撮合仍收到真实（可能单边）盘口。
void BacktestCapital::observe(const std::map<InstrumentId, Book>& books, SessionTime time) {
    if (start_seconds_ < 0) { start_seconds_ = calendar_seconds(time); }
    for (const auto& [instrument, book] : books) {
        auto indicative = book;
        auto& bid = indicative.bids[0].price;
        auto& ask = indicative.asks[0].price;
        // 单侧消失常见于涨跌停；用现存另一侧作指示价，绝不能把空值当零价。
        // 仅修改资金模型私有副本，数量/时间不变，策略和模拟撮合仍收到真实空侧。
        if (bid <= 0 && ask > 0) { bid = ask; }
        else if (ask <= 0 && bid > 0) { ask = bid; }
        else if (bid <= 0 && ask <= 0) {
            const auto previous = books_.find(instrument);
            if (previous == books_.end()) { continue; }
            bid = previous->second.bids[0].price;
            ask = previous->second.asks[0].price;
        }
        books_[instrument] = indicative;
    }
}
// 按持仓方向取对手价估值：多头用买一、空头用卖一，单位换算成点。
long double BacktestCapital::quote(InstrumentId instrument, bool ask) const {
    const auto found = books_.find(instrument);
    if (found == books_.end()) { throw std::runtime_error("资金估值缺少已观察盘口"); }
    return (ask ? found->second.asks[0].price : found->second.bids[0].price) / 10.L;
}
// 融资利息 = 借入本金 × (年利率 + 点差) × 日历经过天数 / 年基数。
long double BacktestCapital::interest(SessionTime time) const {
    if (start_seconds_ < 0) { return 0; }
    return policy.borrowed_cents * (policy.annual_rate + policy.funding_spread_bps / 10000) *
        std::max(0.L, calendar_seconds(time) - start_seconds_) / (policy.day_basis * 86400);
}
// 期货按成交额费率（平今另计），期权按每手固定分；四舍五入到最小货币单位。
std::int64_t BacktestCapital::fee(const TradeFill& fill) const {
    const auto amount = fill.instrument == 1 ? fill.price * 200.L * 10 * fill.quantity *
        (fill.open_close == OpenClose::CloseToday ? policy.future_close_today_rate : policy.future_fee_rate) :
        fill.quantity * policy.option_fee_cents;
    return std::llround(amount);
}
// 成交入资金账本：期权现金流即时记账，期货已实现盈亏按移动成本基准计算。
void BacktestCapital::on_fill(const TradeFill& fill, std::int64_t cost) {
    auto& position = positions_[fill.instrument];
    const auto amount = fill.price * (fill.instrument == 1 ? 200.L : 100.L) * 10 * fill.quantity;
    if (fill.instrument != 1) { option_cash_ += fill.side == Side::Sell ? amount : -amount; }
    if (fill.open_close == OpenClose::Open) {
        position.quantity += fill.side == Side::Buy ? fill.quantity : -fill.quantity;
        position.cost += amount;
    } else {
        // 超额平仓直接抛错：资金账本与订单账本必须一致，不能靠截断掩盖。
        if (position.quantity == 0 || std::abs(position.quantity) < fill.quantity) { throw std::runtime_error("资金账本超额平仓"); }
        const auto basis = position.cost * fill.quantity / std::abs(position.quantity);
        if (fill.instrument == 1) { future_realized_ += position.quantity > 0 ? amount - basis : basis - amount; }
        position.cost -= basis;
        position.quantity += fill.side == Side::Buy ? fill.quantity : -fill.quantity;
    }
    fees_ += cost;
}
// 行权价按合约号与首行权价线性推导，与组合规格保持一致。
long double BacktestCapital::strike(InstrumentId instrument) const {
    return first_strike_ + ((instrument - 2) / 2) * 100;
}

// 期权多头不占用保证金，只占用权利金现金。
// 期货保证金 = |手数|×价×乘数×保证金率；期权空头按虚值额与下限公式计算。
long double BacktestCapital::margin(InstrumentId instrument, Quantity quantity, long double price,
                                    long double underlying, long double adjustment) const {
    if (instrument == 1) { return std::abs(quantity) * price * 200 * 100 * policy.future_margin_rate * adjustment; }
    if (quantity >= 0) { return 0; }
    const auto out_of_money = std::max(0.L, call(instrument) ? strike(instrument) - underlying : underlying - strike(instrument));
    const auto rate = policy.option_margin_rate * adjustment;
    const auto floor = policy.option_floor * (call(instrument) ? underlying : strike(instrument)) * rate;
    return -quantity * 100 * 100 * (price + std::max(underlying * rate - out_of_money, floor));
}
// 压力价：期货随标的不利变动，期权分解为内在价值与放大的时间价值。
long double BacktestCapital::stressed_price(InstrumentId instrument, long double price,
                                            long double underlying, long double stressed) const {
    if (instrument == 1) { return price + stressed - underlying; }
    const auto intrinsic = std::max(0.L, call(instrument) ? underlying - strike(instrument) : strike(instrument) - underlying);
    const auto stressed_intrinsic = std::max(0.L, call(instrument) ? stressed - strike(instrument) : strike(instrument) - stressed);
    return stressed_intrinsic + std::max(0.L, price - intrinsic) * policy.stress_time_value_multiplier;
}
// 抵押品 = 初始 + 期权现金流 + 期货已实现 − 费用 − 累计利息（单位：分）。
// 资金快照：抵押品、权益、保证金、冻结、压力可用与陈旧标志一次算全。
CapitalSnapshot BacktestCapital::value(SessionTime time, const std::vector<RestingReplayOrder>& orders) const {
    CapitalSnapshot result;
    result.interest = interest(time);
    result.collateral = policy.initial_cents + option_cash_ + future_realized_ - fees_ - result.interest;
    long double option_value = 0;
    const auto underlying = books_.contains(1) ? (quote(1, false) + quote(1, true)) / 2 : 0;
    for (const auto& [instrument, position] : positions_) {
        if (!position.quantity) { continue; }
        const auto price = quote(instrument, position.quantity < 0);
        const auto value = price * (instrument == 1 ? 200 : 100) * 100 * position.quantity;
        if (instrument == 1) { result.collateral += value - (position.quantity > 0 ? position.cost : -position.cost); }
        else { option_value += value; }
        result.margin += margin(instrument, position.quantity, price, underlying);
        const auto& book = books_.at(instrument);
        // 陈旧标志：盘口跨日、超过 1 秒或单边无量都算估值不可靠。
        result.stale |= book.trading_day != time.trading_day || time.mono_ns - book.received_ns > 1'000'000'000ULL ||
                        book.bid_count == 0 || book.ask_count == 0;
    }
    result.equity = result.collateral + option_value;
    // 在途开仓单按剩余手数冻结：买期权冻结权利金，其余按保证金公式。
    for (const auto& resting : orders) {
        if (!resting.active || resting.order.open_close != OpenClose::Open) { continue; }
        const auto& order = resting.order;
        const auto remaining = order.request.quantity - resting.filled;
        const auto price = std::max(order.request.limit_price / 10.L, quote(order.instrument, true));
        result.frozen += order.instrument != 1 && order.side == Side::Buy ? remaining * price * 100 * 100 :
            margin(order.instrument, order.side == Side::Buy ? remaining : -remaining, price, underlying);
    }
    result.stress_available = result.collateral - result.margin - result.frozen;
    // 正负两个压力方向取最不利结果，得到压力可用与压力利用率。
    for (const auto move : {-policy.stress_move, policy.stress_move}) {
        const auto stressed = underlying * (1 + move);
        auto collateral = result.collateral;
        long double required = result.frozen * policy.stress_margin_multiplier;
        for (const auto& [instrument, position] : positions_) {
            if (!position.quantity) { continue; }
            const auto price = quote(instrument, position.quantity < 0);
            const auto stress_price = stressed_price(instrument, price, underlying, stressed);
            if (instrument == 1) { collateral += (stress_price - price) * 200 * 100 * position.quantity; }
            required += margin(instrument, position.quantity, stress_price, stressed, policy.stress_margin_multiplier);
        }
        result.stress_available = std::min(result.stress_available, collateral - required);
        result.stress_utilization = std::max(result.stress_utilization, ratio(required, collateral));
    }
    return result;
}
// 任一条腿缺少已观察盘口时返回半上界，禁止用零价估算预占。
// 开仓预占：三腿两方向取保守较大预算，含保证金、权利金与费用缓冲。
std::int64_t BacktestCapital::opening_reservation(const CandidateConfig& config) const {
    for (const auto& contract : config.spec.contracts) {
        if (!books_.contains(contract.spec.instrument)) { return max_money_units / 2; }
    }
    const auto underlying = (quote(1, false) + quote(1, true)) / 2;
    const auto fee_buffer = quote(1, true) * 200 * 100 * config.spec.target[0] * (policy.future_fee_rate + policy.future_close_today_rate) +
        (config.spec.target[1] + config.spec.target[2]) * policy.option_fee_cents * 2;
    long double needed = 0;
    // 两个方向取保守较大预算，不预支尚未成交的卖期权权利金。
    for (const int direction : {-1, 1}) {
        long double premium = 0;
        long double required = 0;
        for (std::size_t leg = 0; leg < 3; ++leg) {
            const auto instrument = config.spec.contracts[leg].spec.instrument;
            const auto quantity = config.spec.target[leg] * (leg == 1 ? -direction : direction);
            const auto price = quote(instrument, true);
            if (leg && quantity > 0) { premium += quantity * price * 100 * 100; }
            required += margin(instrument, quantity, price, underlying);
        }
        needed = std::max(needed, (required + premium + fee_buffer) / policy.open_utilization);
        for (const auto move : {-policy.stress_move, policy.stress_move}) {
            const auto stressed = underlying * (1 + move);
            long double stressed_margin = 0;
            for (std::size_t leg = 0; leg < 3; ++leg) {
                const auto instrument = config.spec.contracts[leg].spec.instrument;
                const auto quantity = config.spec.target[leg] * (leg == 1 ? -direction : direction);
                const auto price = stressed_price(instrument, quote(instrument, true), underlying, stressed);
                stressed_margin += margin(instrument, quantity, price, stressed, policy.stress_margin_multiplier);
            }
            // 期货不利变动须有现金承受；期权浮盈不直接充抵可用资金。
            const auto adverse_future = std::max(0.L, -direction * underlying * move * 200 * 100 * config.spec.target[0]);
            needed = std::max(needed, premium + adverse_future + (stressed_margin + fee_buffer) / policy.stress_utilization);
        }
    }
    // 最终预占再乘强平利用率并封顶，避免单个候选吃掉全部资金。
    return static_cast<std::int64_t>(std::ceil(std::min(needed * policy.liquidation_utilization, max_money_units / 2.L)));
}
// 强平判定：抵押品非正、当前利用率或压力利用率越过阈值。
bool BacktestCapital::breach(const CapitalSnapshot& value) const {
    return value.collateral <= 0 || ratio(value.margin + value.frozen, value.collateral) >= policy.liquidation_utilization ||
        value.stress_utilization >= policy.stress_utilization;
}
// 资金快照按分钟采样，但极值、触发、成交与订单事件会强制落一行。
void BacktestCapital::record(SessionTime time, const CapitalSnapshot& value, std::uint64_t fills,
                             std::uint64_t order_events, bool trigger, bool latched) {
    const auto available = value.collateral - value.margin - value.frozen;
    const auto used_ratio = ratio(value.margin + value.frozen, value.collateral);
    const bool extreme = value.margin > maximum_margin_ ||
        ((value.margin + value.frozen > 0) && (available < minimum_available_ || used_ratio > maximum_utilization_));
    maximum_margin_ = std::max(maximum_margin_, value.margin);
    minimum_available_ = std::min(minimum_available_, available);
    maximum_utilization_ = std::max(maximum_utilization_, used_ratio);
    maximum_stress_utilization_ = std::max(maximum_stress_utilization_, value.stress_utilization);
    triggers_ += trigger;
    margin_call_frames_ += available < 0;
    last_ = value;
    last_time_ = time;
    last_latched_ = latched;
    if (!extreme && !trigger && fills == last_fills_ && order_events == last_orders_ && time.mono_ns / 60'000'000'000ULL == last_minute_) { return; }
    last_fills_ = fills;
    last_orders_ = order_events;
    last_minute_ = time.mono_ns / 60'000'000'000ULL;
    // 快照行字段与表头一一对应，是资本图表与报告的唯一数据源。
    snapshots_ << ++frame_ << ',' << time.trading_day << ',' << time.mono_ns << ',' << calendar_seconds(time) << ',' << fills << ',' << order_events
        << ',' << value.collateral << ',' << value.equity << ',' << value.margin << ',' << value.frozen << ',' << available << ',' << value.interest
        << ',' << fees_ << ',' << value.stress_available << ',' << value.stress_utilization << ',' << value.stale << ',' << trigger << ',' << latched << '\n';
    const auto underlying = books_.contains(1) ? (quote(1, false) + quote(1, true)) / 2 : 0;
    for (const auto& [instrument, position] : positions_) {
        if (!position.quantity) { continue; }
        const auto price = quote(instrument, position.quantity < 0);
        const auto& book = books_.at(instrument);
        marks_ << frame_ << ',' << instrument << ',' << position.quantity << ',' << position.cost << ',' << price << ',' << underlying
            << ',' << book.trading_day << ',' << book.received_ns << ',' << margin(instrument, position.quantity, price, underlying) << '\n';
    }
}
// 收尾保留期末观察点，写出 capital-summary.json 供报告与投资人材料勾稽。
void BacktestCapital::finish() {
    if (!policy.enabled) { return; }
    // 保留期末真实观察点，避免分钟采样遗漏最后几秒的融资成本和估值。
    last_minute_ = ~0ULL;
    record(last_time_, last_, last_fills_, last_orders_, false, last_latched_);
    snapshots_.flush();
    marks_.flush();
    std::ofstream summary(output_ / "capital-summary.json");
    summary << std::setprecision(18) << "{\"initial_cents\":" << policy.initial_cents << ",\"borrowed_cents\":" << policy.borrowed_cents
        << ",\"start_calendar_seconds\":" << start_seconds_ << ",\"end_calendar_seconds\":" << calendar_seconds(last_time_)
        << ",\"interest_cents\":" << last_.interest << ",\"fee_cents\":" << fees_
        << ",\"ending_collateral_cents\":" << last_.collateral << ",\"ending_equity_cents\":" << last_.equity
        // 期末净资产需扣除借入本金，净损益相对初始权益计算。
        << ",\"ending_net_assets_after_debt_cents\":" << last_.equity - policy.borrowed_cents
        << ",\"net_pnl_cents\":" << last_.equity - policy.initial_cents << ",\"maximum_margin_cents\":" << maximum_margin_
        << ",\"minimum_available_cents\":" << minimum_available_ << ",\"maximum_utilization\":" << maximum_utilization_
        << ",\"maximum_stress_utilization\":" << maximum_stress_utilization_ << ",\"risk_exit_triggers\":" << triggers_
        << ",\"margin_call_frames\":" << margin_call_frames_ << ",\"ending_stale\":" << (last_.stale ? "true" : "false") << "}\n";
    if (!snapshots_ || !marks_ || !summary) { throw std::runtime_error("资金审计写入失败"); }
}
}
