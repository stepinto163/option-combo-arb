#include "option_arb/simulation/portfolio_simulation.hpp"
#include <charconv>
#include <deque>
#include <istream>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace option_arb {
namespace {
class Fields {
public:
    explicit Fields(const std::string& line) : stream_(line) {}
    std::string word() {
        std::string value;
        if (!(stream_ >> value)) { throw std::invalid_argument("缺少字段"); }
        return value;
    }
    template<class T> T number() {
        const auto source = word();
        T value{};
        const auto result = std::from_chars(source.data(), source.data() + source.size(), value);
        if (result.ec != std::errc{} || result.ptr != source.data() + source.size()) { throw std::invalid_argument("数值越界或格式错误"); }
        return value;
    }
    bool boolean() {
        const auto value = number<unsigned>();
        if (value > 1) { throw std::invalid_argument("布尔字段只能为0或1"); }
        return value != 0;
    }
    std::size_t candidate(std::size_t count) {
        const auto value = number<std::size_t>();
        if (value == 0 || value > count) { throw std::invalid_argument("候选编号越界"); }
        return value - 1;
    }
    void end() {
        std::string extra;
        if (stream_ >> extra) { throw std::invalid_argument("多余字段"); }
    }
private:
    std::istringstream stream_;
};

class SimulationPort final : public TradingPort {
public:
    explicit SimulationPort(std::ostream& output, TraderReport* report) : output_(output), report_(report) {}
    unsigned submits{};
    unsigned cancels{};
    std::deque<SubmitResult> outcomes;
    void decision(const Decision& evidence, const ActionContext& context) noexcept override {
        if (report_) { report_->decision(evidence, context); }
    }
    SubmitResult submit(const OutboundOrder& order, const ActionContext& context) override {
        ++submits;
        auto result = SubmitResult::AcceptedLocally;
        if (!outcomes.empty()) { result = outcomes.front(); outcomes.pop_front(); }
        if (report_) { report_->submit(order, context, result); }
        prefix("SUBMIT", context);
        output_ << " order=" << order.request.key.reference << " local_order=" << (order.request.key.reference & 0xffffffffULL)
                << " instrument=" << order.instrument << " side=" << (order.side == Side::Buy ? "buy" : "sell")
                << " offset=" << (order.open_close == OpenClose::Open ? "open" :
                    order.open_close == OpenClose::CloseToday ? "close_today" : "close_yesterday")
                << " quantity=" << order.request.quantity << " price=" << order.request.limit_price
                << " result=" << (result == SubmitResult::AcceptedLocally ? "local" : result == SubmitResult::NotSent ? "not_sent" : "unknown") << '\n';
        return result;
    }
    SubmitResult cancel(OrderKey order, const ActionContext& context) override {
        ++cancels;
        if (report_) { report_->cancel(order, context, SubmitResult::AcceptedLocally); }
        prefix("CANCEL", context);
        output_ << " order=" << order.reference << '\n';
        return SubmitResult::AcceptedLocally;
    }
    void verify(ComboState phase, const ActionContext& context) noexcept override {
        prefix("VERIFY_REQUEST", context);
        output_ << " phase=" << name(phase) << '\n';
    }
    void transition(ComboState state, const ActionContext& context) noexcept override {
        prefix("STATE", context);
        output_ << " state=" << name(state) << '\n';
    }
    void alert(const char* reason, const ActionContext& context) noexcept override {
        if (report_) { report_->alert(reason, context); }
        prefix("ALERT", context);
        output_ << " reason=" << reason << '\n';
    }
private:
    void prefix(const char* action, const ActionContext& context) noexcept {
        output_ << action << " time=" << context.time << " strategy=" << context.strategy_id
                << " event=" << context.event_sequence << " cycle=" << context.cycle
                << " revision=" << context.ledger_revision << " policy=" << context.policy_version
                << " fee_version=" << context.fee_version
                << " quotes=" << context.quotes[0] << ',' << context.quotes[1] << ',' << context.quotes[2];
    }
    std::ostream& output_;
    TraderReport* report_;
};

SimulatedVerification proof(Fields& fields, std::uint32_t day) {
    SimulatedVerification result;
    result.trading_day = day;
    result.cycle = fields.number<std::uint64_t>();
    result.ledger_revision = fields.number<std::uint64_t>();
    result.orders_complete = fields.boolean();
    result.trades_complete = fields.boolean();
    result.positions_complete = fields.boolean();
    result.funds_complete = fields.boolean();
    for (auto& position : result.signed_positions) { position = fields.number<Quantity>(); }
    result.active_orders = fields.number<std::size_t>();
    result.unknown_orders = fields.boolean();
    return result;
}
}

void simulate_portfolio(std::istream& input, std::ostream& destination, ReportMode mode) {
    std::ostream ignored(nullptr);
    auto& output = mode == ReportMode::Trace ? destination : ignored;
    auto report = mode == ReportMode::Trader ? std::make_unique<TraderReport>(destination) : nullptr;
    const auto profile = synthetic_portfolio_v1();
    SimulationPort port(output, report.get());
    PortfolioEngine portfolio(profile.policy, profile.candidates, port);
    std::array<SimulatedVerification, 10> rollover_proofs{};
    std::array<bool, 10> proof_present{};
    std::string line;
    std::size_t line_number = 0;
    bool header = false;
    while (std::getline(input, line)) {
        ++line_number;
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#') { continue; }
        try {
            Fields fields(line);
            if (!header) {
                if (fields.word() != "P3_SIM" || fields.number<unsigned>() != 1 || fields.word() != "synthetic_p3_v1") {
                    throw std::invalid_argument("必须显式选择P3_SIM 1 synthetic_p3_v1人工仿真配置");
                }
                fields.end();
                header = true;
                output << "P3_TRACE 1 profile=synthetic_p3_v1 mode=simulation_only calendar=20261120,20261123,20261124"
                       << " currency_scale=100 utilization_bps=8000 max_combos=2 margin_per_combo=3000"
                       << " ranking=liquidation_bid_ask_before_fees atm=first_observed_trade_half_up"
                       << " same_score=lower_strike_then_id funds_age_ns=10000000000 day_budgets=60,60"
                       << " sessions=34200:41400,46800:54000 last_open=53400 stages=37800:-10,48600:-15,52200:-20"
                       << " force=53400 final=53700 thresholds_tenths=50,30,-5\n";
                for (std::size_t index = 0; index < profile.candidates.size(); ++index) {
                    const auto& config = profile.candidates[index];
                    if (report) { report->configure(static_cast<std::uint32_t>(index + 1), config.spec, config.execution); }
                    output << "CANDIDATE id=" << index + 1 << " underlying=" << config.spec.contracts[0].underlying
                           << " instruments=" << config.spec.contracts[0].spec.instrument << ',' << config.spec.contracts[1].spec.instrument
                           << ',' << config.spec.contracts[2].spec.instrument << " strike=" << config.spec.contracts[1].strike
                           << " scale=10 quantity=1,3,3 multiplier=300,100,100 fees_open=1,2,3 fees_today=4,5,6 fees_yesterday=1,2,3\n";
                }
                continue;
            }
            SessionTime time;
            time.trading_day = fields.number<std::uint32_t>();
            time.second_of_day = fields.number<unsigned>();
            time.mono_ns = fields.number<MonoNs>();
            const auto operation = fields.word();
            if (report) { report->clock(time.mono_ns, time.trading_day, time.second_of_day); }
            Result result = Result::Applied;
            if (operation == "BOOK") {
                Book book;
                book.instrument = fields.number<InstrumentId>();
                book.sequence = fields.number<std::uint64_t>();
                book.exchange_ns = fields.number<std::int64_t>();
                book.resolution_ns = fields.number<std::uint64_t>();
                book.bids[0] = {fields.number<PriceUnits>(), fields.number<Quantity>()};
                book.asks[0] = {fields.number<PriceUnits>(), fields.number<Quantity>()};
                book.received_ns = time.mono_ns;
                book.trading_day = time.trading_day;
                book.clock_epoch = 1;
                book.continuous = true;
                book.bid_count = 1;
                book.ask_count = 1;
                fields.end();
                result = portfolio.on_book(book, time);
                if (report) { report->book(book, result); }
            } else if (operation == "TRADE") {
                const auto underlying = fields.number<std::uint32_t>();
                const auto price = fields.number<PriceUnits>();
                fields.end();
                result = portfolio.on_future_trade(underlying, price, time);
            } else if (operation == "FUNDS") {
                AccountFunds funds;
                funds.trading_day = time.trading_day;
                funds.received_ns = time.mono_ns;
                funds.sequence = fields.number<std::uint64_t>();
                funds.equity = fields.number<std::int64_t>();
                funds.margin_used = fields.number<std::int64_t>();
                funds.frozen_open = fields.number<std::int64_t>();
                funds.complete = fields.boolean();
                funds.reflected_count = fields.number<std::size_t>();
                if (funds.reflected_count > candidate_capacity) { throw std::invalid_argument("资金覆盖身份数量越界"); }
                for (std::size_t index = 0; index < funds.reflected_count; ++index) {
                    const auto candidate = fields.candidate(portfolio.candidate_count());
                    const auto cycle = fields.number<std::uint32_t>();
                    funds.reflected_cycles[index] = (static_cast<std::uint64_t>(candidate + 1) << 32) | cycle;
                }
                fields.end();
                result = portfolio.on_funds(funds, time);
                if (report) { report->funds(funds, result); }
            } else if (operation == "FILL" || operation == "UPDATE") {
                const auto candidate = fields.candidate(portfolio.candidate_count());
                const auto local = fields.number<std::uint32_t>();
                const OrderKey key{1, 10, (static_cast<std::uint64_t>(candidate + 1) << 32) | local};
                const auto* order = portfolio.ledger().order(key);
                if (!order) { throw std::invalid_argument("回报引用未登记订单"); }
                if (operation == "FILL") {
                    const auto* intent = portfolio.ledger().intent(order->request.intent);
                    const auto trade_id = fields.number<std::uint64_t>();
                    const auto quantity = fields.number<Quantity>();
                    const auto price = fields.number<PriceUnits>();
                    fields.end();
                    const TradeFill fill{{1, 1, time.trading_day, 1, trade_id}, key, intent->instrument,
                        intent->side, intent->open_close, quantity, price};
                    result = portfolio.on_fill(fill, time);
                    if (report) { report->fill(static_cast<std::uint32_t>(candidate + 1), fill, result); }
                } else {
                    const auto text = fields.word();
                    OrderState state;
                    if (text == "canceled") { state = OrderState::Canceled; }
                    else if (text == "filled") { state = OrderState::Filled; }
                    else if (text == "working") { state = OrderState::Working; }
                    else if (text == "rejected") { state = OrderState::Rejected; }
                    else { throw std::invalid_argument("未知订单状态"); }
                    const auto cumulative = fields.number<Quantity>();
                    fields.end();
                    const OrderUpdate update{key, state, order->request.quantity, cumulative,
                        terminal(state) ? std::optional<Quantity>(order->request.quantity - cumulative) : std::nullopt};
                    result = portfolio.on_update(update, time);
                    if (report) { report->update(static_cast<std::uint32_t>(candidate + 1), update, result); }
                }
            } else if (operation == "VERIFY" || operation == "ROLL_PROOF") {
                const auto index = fields.candidate(portfolio.candidate_count());
                const auto day = operation == "ROLL_PROOF" ? fields.number<std::uint32_t>() : time.trading_day;
                const auto evidence = proof(fields, day);
                fields.end();
                if (operation == "VERIFY") { result = portfolio.on_verification(index, evidence, time); }
                else {
                    portfolio.advance(time);
                    rollover_proofs[index] = evidence;
                    proof_present[index] = true;
                }
            } else if (operation == "ROLL") {
                const auto version = fields.number<std::uint64_t>();
                fields.end();
                for (const auto present : proof_present) {
                    if (!present) { throw std::invalid_argument("切日缺少候选范围的独立核对证据"); }
                }
                result = portfolio.roll_day(time, rollover_proofs, version);
                if (result == Result::Applied) { proof_present = {}; }
            } else if (operation == "ADVANCE" || operation == "STOP" || operation == "RESUME") {
                fields.end();
                if (operation == "STOP") { portfolio.stop(time); }
                else if (operation == "RESUME") { result = portfolio.resume(time); }
                else { portfolio.advance(time); }
            } else if (operation == "NEXT_SUBMIT") {
                const auto value = fields.word();
                fields.end();
                portfolio.advance(time);
                if (value == "local") { port.outcomes.push_back(SubmitResult::AcceptedLocally); }
                else if (value == "not_sent") { port.outcomes.push_back(SubmitResult::NotSent); }
                else if (value == "unknown") { port.outcomes.push_back(SubmitResult::OutcomeUnknown); }
                else { throw std::invalid_argument("未知提交结果"); }
            } else if (operation == "EXPECT") {
                const auto index = fields.candidate(portfolio.candidate_count());
                const auto state = fields.word();
                const auto gate = fields.word();
                const auto locked = fields.boolean();
                Quantities positions{};
                for (auto& position : positions) { position = fields.number<Quantity>(); }
                const auto fees = fields.number<std::int64_t>();
                fields.end();
                portfolio.advance(time);
                const auto& engine = portfolio.candidate(index);
                if (state != name(engine.state()) || gate != name(engine.gate()) || locked != engine.locked() ||
                    positions != engine.positions() || fees != engine.fees()) { throw std::runtime_error("候选组合断言失败"); }
            } else if (operation == "EXPECT_ACCOUNT") {
                const auto active = fields.number<std::size_t>();
                const auto reduce = fields.boolean();
                const auto unreflected = fields.number<std::int64_t>();
                const auto incomplete = fields.boolean();
                fields.end();
                portfolio.advance(time);
                if (active != portfolio.active_count() || reduce != portfolio.reduce_only() ||
                    unreflected != portfolio.unreflected_margin() || incomplete != portfolio.final_exit_incomplete()) {
                    throw std::runtime_error("账户锁、风险门禁或预占断言失败");
                }
            } else if (operation == "EXPECT_ACTIONS") {
                const auto submits = fields.number<unsigned>();
                const auto cancels = fields.number<unsigned>();
                fields.end();
                portfolio.advance(time);
                if (submits != port.submits || cancels != port.cancels) { throw std::runtime_error("账户通道调用次数断言失败"); }
            } else if (operation == "EXPECT_ATM") {
                const auto underlying = fields.number<std::uint32_t>();
                const auto expected = fields.number<PriceUnits>();
                fields.end();
                portfolio.advance(time);
                if (portfolio.atm(underlying) != expected) { throw std::runtime_error("ATM断言失败"); }
            } else { throw std::invalid_argument("未知P3事件"); }
            if (report) {
                report->event(operation, result);
                for (std::size_t index = 0; index < portfolio.candidate_count(); ++index) {
                    report->snapshot(static_cast<std::uint32_t>(index + 1), portfolio.candidate(index));
                }
                report->account(portfolio);
            }
            output << "EVENT input=[" << line << "] result=" << name(result) << " active=" << portfolio.active_count()
                   << " gate=" << name(portfolio.gate()) << " reduce_only=" << portfolio.reduce_only()
                   << " unreflected_margin=" << portfolio.unreflected_margin() << " final_incomplete=" << portfolio.final_exit_incomplete() << '\n';
        } catch (const std::exception& error) {
            throw std::runtime_error("P3第" + std::to_string(line_number) + "行: " + error.what());
        }
    }
    if (!header || input.bad() || !port.outcomes.empty()) { throw std::runtime_error("输入为空、读取失败或存在未使用结果脚本"); }
    for (const auto present : proof_present) {
        if (present) { throw std::runtime_error("存在尚未应用的切日证据"); }
    }
    output << "END active=" << portfolio.active_count() << " gate=" << name(portfolio.gate())
           << " reduce_only=" << portfolio.reduce_only() << " final_incomplete=" << portfolio.final_exit_incomplete()
           << " submits=" << port.submits << " cancels=" << port.cancels << '\n';
    if (report) {
        for (std::size_t index = 0; index < portfolio.candidate_count(); ++index) {
            report->finish(static_cast<std::uint32_t>(index + 1), portfolio.candidate(index));
        }
        report->finish_run(port.submits, port.cancels,
            portfolio.active_count() == 0 && portfolio.gate() == Gate::Trading && !portfolio.final_exit_incomplete());
    }
    destination.flush();
    if (!destination) { throw std::runtime_error("P3输出失败"); }
}

}
