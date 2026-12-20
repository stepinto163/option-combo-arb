#include "option_arb/simulation/combo_simulation.hpp"
#include "option_arb/application/combo_engine.hpp"
#include <charconv>
#include <deque>
#include <istream>
#include <memory>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace option_arb {
namespace {

class Reader {
public:
    explicit Reader(const std::string& line) : stream_(line) {}
    std::string word() {
        std::string value;
        if (!(stream_ >> value)) { throw std::invalid_argument("缺少字段"); }
        return value;
    }
    template<class T> T number() {
        const auto text = word();
        T value{};
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
            throw std::invalid_argument("数值格式或范围错误");
        }
        return value;
    }
    bool boolean() {
        const auto value = number<unsigned>();
        if (value > 1) { throw std::invalid_argument("布尔字段必须为0或1"); }
        return value != 0;
    }
    void end() {
        std::string value;
        if (stream_ >> value) { throw std::invalid_argument("多余字段"); }
    }
private:
    std::istringstream stream_;
};

SubmitResult submit_result(const std::string& text) {
    if (text == "local") { return SubmitResult::AcceptedLocally; }
    if (text == "not_sent") { return SubmitResult::NotSent; }
    if (text == "unknown") { return SubmitResult::OutcomeUnknown; }
    throw std::invalid_argument("未知提交结果");
}

const char* submit_name(SubmitResult result) {
    if (result == SubmitResult::AcceptedLocally) { return "local"; }
    if (result == SubmitResult::NotSent) { return "not_sent"; }
    return "unknown";
}

OrderState order_state(const std::string& text) {
    for (const auto state : {OrderState::PendingSubmit, OrderState::Working, OrderState::PartFilled,
                            OrderState::Filled, OrderState::Canceled, OrderState::Rejected, OrderState::Unknown}) {
        if (text == name(state)) { return state; }
    }
    throw std::invalid_argument("未知订单状态");
}

class ScriptedPort final : public TradingPort {
public:
    explicit ScriptedPort(std::ostream& output, TraderReport* report) : output_(output), report_(report) {}
    std::deque<SubmitResult> submissions;
    std::deque<SubmitResult> cancellations;
    std::size_t submit_count{};
    std::size_t cancel_count{};

    void decision(const Decision& evidence, const ActionContext& context) noexcept override {
        if (report_) { report_->decision(evidence, context); }
    }

    SubmitResult submit(const OutboundOrder& order, const ActionContext& context) override {
        ++submit_count;
        const auto result = next(submissions);
        if (report_) { report_->submit(order, context, result); }
        prefix("SUBMIT", context);
        output_ << " order=" << order.request.key.reference << " instrument=" << order.instrument
                << " side=" << (order.side == Side::Buy ? "buy" : "sell")
                << " offset=" << (order.open_close == OpenClose::Open ? "open" : "close_today")
                << " quantity=" << order.request.quantity << " price=" << order.request.limit_price
                << " result=" << submit_name(result) << '\n';
        return result;
    }
    SubmitResult cancel(OrderKey order, const ActionContext& context) override {
        ++cancel_count;
        const auto result = next(cancellations);
        if (report_) { report_->cancel(order, context, result); }
        prefix("CANCEL", context);
        output_ << " order=" << order.reference << " result=" << submit_name(result) << '\n';
        return result;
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
    static SubmitResult next(std::deque<SubmitResult>& queue) {
        if (queue.empty()) { return SubmitResult::AcceptedLocally; }
        const auto value = queue.front();
        queue.pop_front();
        return value;
    }
    void prefix(const char* action, const ActionContext& context) noexcept {
        output_ << action << " time=" << context.time << " event=" << context.event_sequence
                << " cycle=" << context.cycle << " policy=" << context.policy_version
                << " revision=" << context.ledger_revision << " quotes=" << context.quotes[0]
                << ',' << context.quotes[1] << ',' << context.quotes[2];
    }
    std::ostream& output_;
    TraderReport* report_;
};

}

void simulate(std::istream& input, std::ostream& destination, ReportMode mode) {
    // 可读报告直接消费结构化数据；原始轨迹在该模式下不保留、不重新解析。
    std::ostream ignored(nullptr);
    auto& output = mode == ReportMode::Trace ? destination : ignored;
    auto report = mode == ReportMode::Trader ? std::make_unique<TraderReport>(destination) : nullptr;
    ScriptedPort port(output, report.get());
    ComboSpec spec{};
    QuotePolicy quotes{};
    ExecutionPolicy policy{};
    std::uint32_t account = 0;
    std::uint64_t session = 0;
    std::array<bool, 7> configured{};
    std::unique_ptr<ComboEngine> engine;
    std::string line;
    std::size_t line_number = 0;
    bool header = false;
    output << "P1_TRACE 1 mode=scripted_simulation fills=explicit verification=explicit\n";
    while (std::getline(input, line)) {
        ++line_number;
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#') { continue; }
        try {
            Reader reader(line);
            if (!header) {
                if (reader.word() != "P1" || reader.number<unsigned>() != 1) {
                    throw std::invalid_argument("需要P1 1格式头");
                }
                reader.end();
                header = true;
                continue;
            }
            if (!engine) {
                const auto command = reader.word();
                std::size_t slot = 0;
                if (command == "COMBO") {
                    spec.trading_day = reader.number<std::uint32_t>();
                    spec.clock_epoch = reader.number<std::uint64_t>();
                    account = reader.number<std::uint32_t>();
                    session = reader.number<std::uint64_t>();
                    for (auto& quantity : spec.target) { quantity = reader.number<Quantity>(); }
                } else if (command == "CONTRACT") {
                    const auto leg = reader.number<std::size_t>();
                    if (leg >= leg_count) { throw std::invalid_argument("合约腿编号必须为0到2"); }
                    slot = leg + 1;
                    auto& contract = spec.contracts[leg];
                    contract.spec.instrument = reader.number<InstrumentId>();
                    const auto kind = reader.word();
                    if (kind == "future") { contract.kind = ContractKind::Future; }
                    else if (kind == "call") { contract.kind = ContractKind::Call; }
                    else if (kind == "put") { contract.kind = ContractKind::Put; }
                    else { throw std::invalid_argument("未知合约类型"); }
                    contract.underlying = reader.number<std::uint32_t>();
                    contract.expiry = reader.number<std::uint32_t>();
                    contract.spec.price_scale = reader.number<std::uint32_t>();
                    contract.spec.tick_size = reader.number<PriceUnits>();
                    contract.spec.multiplier = reader.number<std::uint32_t>();
                    contract.spec.quantity_step = reader.number<Quantity>();
                    contract.strike = reader.number<PriceUnits>();
                    contract.lower_limit = reader.number<PriceUnits>();
                    contract.upper_limit = reader.number<PriceUnits>();
                } else if (command == "QUOTES") {
                    slot = 4;
                    quotes.freshness_ns = reader.number<MonoNs>();
                    quotes.max_exchange_skew_ns = reader.number<std::uint64_t>();
                    quotes.max_timestamp_resolution_ns = reader.number<std::uint64_t>();
                    quotes.max_spread = reader.number<PriceUnits>();
                } else if (command == "POLICY") {
                    slot = 5;
                    if (reader.word() != "simulation_only") {
                        throw std::invalid_argument("必须显式选择simulation_only");
                    }
                    const auto depth_mode = reader.word();
                    policy.acknowledgement = SimulationChoice::ExplicitSimulationOnly;
                    quotes.market_data_mode = MarketDataMode::OfflineSimulation;
                    if (depth_mode == "top_only") {
                        policy.limit_policy = LimitPolicy::TopOfBookOnly;
                        quotes.depth_limit = 1;
                    } else if (depth_mode.size() == 7 && depth_mode.substr(0, 6) == "depth_" &&
                               depth_mode[6] >= '1' && depth_mode[6] <= '5') {
                        policy.limit_policy = LimitPolicy::ConfiguredDepth;
                        quotes.depth_limit = static_cast<std::size_t>(depth_mode[6] - '0');
                    } else {
                        throw std::invalid_argument("执行深度必须为top_only或depth_1到depth_5");
                    }
                    policy.version = reader.number<std::uint64_t>();
                    policy.open_threshold = reader.number<PriceUnits>();
                    policy.repair_threshold = reader.number<PriceUnits>();
                    policy.exit_threshold = reader.number<PriceUnits>();
                    policy.opening_timeout = reader.number<MonoNs>();
                    policy.observation_timeout = reader.number<MonoNs>();
                    policy.cancel_timeout = reader.number<MonoNs>();
                    policy.exit_timeout = reader.number<MonoNs>();
                    policy.verification_timeout = reader.number<MonoNs>();
                    policy.max_repairs = reader.number<unsigned>();
                    policy.max_close_rounds = reader.number<unsigned>();
                    policy.submit_budget = reader.number<unsigned>();
                    policy.cancel_budget = reader.number<unsigned>();
                    policy.reprice_zero_fill = reader.boolean();
                } else if (command == "FEES") {
                    slot = 6;
                    for (auto& fee : policy.open_fee_per_lot) { fee = reader.number<PriceUnits>(); }
                    for (auto& fee : policy.close_fee_per_lot) { fee = reader.number<PriceUnits>(); }
                } else if (command == "RUN") {
                    for (const auto present : configured) {
                        if (!present) { throw std::invalid_argument("仿真配置不完整"); }
                    }
                    reader.end();
                    engine = std::make_unique<ComboEngine>(spec, quotes, policy, account, session, port);
                    if (report) { report->configure(0, spec, policy); }
                    output << "CONFIG input=[" << line << "]\n";
                    continue;
                } else {
                    throw std::invalid_argument("未知配置或缺少RUN");
                }
                reader.end();
                if (configured[slot]) { throw std::invalid_argument("配置重复"); }
                configured[slot] = true;
                output << "CONFIG input=[" << line << "]\n";
                continue;
            }
            const auto now = reader.number<MonoNs>();
            const auto command = reader.word();
            if (report) { report->clock(now); }
            Result result = Result::Applied;
            if (command == "BOOK") {
                const auto leg = reader.number<std::size_t>();
                if (leg >= leg_count) { throw std::invalid_argument("行情腿编号越界"); }
                Book book;
                book.instrument = spec.contracts[leg].spec.instrument;
                book.sequence = reader.number<std::uint64_t>();
                book.exchange_ns = reader.number<std::int64_t>();
                book.resolution_ns = reader.number<std::uint64_t>();
                book.continuous = reader.boolean();
                book.clock_epoch = spec.clock_epoch;
                book.trading_day = spec.trading_day;
                book.received_ns = now;
                book.bid_count = reader.number<std::size_t>();
                if (book.bid_count > book_depth) { throw std::invalid_argument("买盘档数越界"); }
                for (std::size_t level = 0; level < book.bid_count; ++level) {
                    book.bids[level] = {reader.number<PriceUnits>(), reader.number<Quantity>()};
                }
                book.ask_count = reader.number<std::size_t>();
                if (book.ask_count > book_depth) { throw std::invalid_argument("卖盘档数越界"); }
                for (std::size_t level = 0; level < book.ask_count; ++level) {
                    book.asks[level] = {reader.number<PriceUnits>(), reader.number<Quantity>()};
                }
                reader.end();
                result = engine->on_book(book, now);
                if (report) { report->book(book, result); }
            } else if (command == "FILL") {
                const OrderKey key{account, session, reader.number<std::uint64_t>()};
                const auto* order = engine->ledger().order(key);
                if (order == nullptr) { throw std::invalid_argument("脚本成交引用未登记订单"); }
                const auto* intent = engine->ledger().intent(order->request.intent);
                TradeFill fill;
                fill.key = {account, 1, spec.trading_day, 1, reader.number<std::uint64_t>()};
                fill.order = key;
                fill.instrument = intent->instrument;
                fill.side = intent->side;
                fill.open_close = intent->open_close;
                fill.quantity = reader.number<Quantity>();
                fill.price = reader.number<PriceUnits>();
                reader.end();
                result = engine->on_fill(fill, now);
                if (report) { report->fill(0, fill, result); }
            } else if (command == "UPDATE") {
                const OrderKey key{account, session, reader.number<std::uint64_t>()};
                const auto* order = engine->ledger().order(key);
                if (order == nullptr) { throw std::invalid_argument("脚本状态引用未登记订单"); }
                OrderUpdate update;
                update.order = key;
                update.original_quantity = order->request.quantity;
                update.state = order_state(reader.word());
                update.cumulative_fill = reader.number<Quantity>();
                const auto unfilled = reader.number<Quantity>();
                if (unfilled >= 0) { update.terminal_unfilled = unfilled; }
                else if (unfilled != -1) { throw std::invalid_argument("未知撤销量只能写-1"); }
                reader.end();
                result = engine->on_update(update, now);
                if (report) { report->update(0, update, result); }
            } else if (command == "VERIFY") {
                SimulatedVerification proof;
                proof.cycle = reader.number<std::uint64_t>();
                proof.ledger_revision = reader.number<std::uint64_t>();
                proof.trading_day = spec.trading_day;
                proof.orders_complete = reader.boolean();
                proof.trades_complete = reader.boolean();
                proof.positions_complete = reader.boolean();
                proof.funds_complete = reader.boolean();
                for (auto& value : proof.signed_positions) { value = reader.number<Quantity>(); }
                proof.active_orders = reader.number<std::size_t>();
                proof.unknown_orders = reader.boolean();
                reader.end();
                result = engine->on_verification(proof, now);
            } else if (command == "RISK") {
                const auto allowed = reader.boolean();
                reader.end();
                engine->on_risk(allowed, now);
            } else if (command == "EXIT" || command == "ADVANCE") {
                reader.end();
                if (command == "EXIT") { engine->request_exit(now); }
                else { engine->advance(now); }
            } else if (command == "CANCEL_FAIL") {
                const OrderKey key{account, session, reader.number<std::uint64_t>()};
                reader.end();
                result = engine->on_cancel_failure(key, now);
            } else if (command == "NEXT_SUBMIT" || command == "NEXT_CANCEL") {
                const auto value = submit_result(reader.word());
                reader.end();
                engine->advance(now);
                (command == "NEXT_SUBMIT" ? port.submissions : port.cancellations).push_back(value);
            } else if (command == "EXPECT") {
                const auto state = reader.word();
                const auto gate = reader.word();
                const auto locked = reader.boolean();
                Quantities positions{};
                for (auto& value : positions) { value = reader.number<Quantity>(); }
                const auto fees = reader.number<std::int64_t>();
                reader.end();
                engine->advance(now);
                if (state != name(engine->state()) || gate != name(engine->gate()) || locked != engine->locked() ||
                    positions != engine->positions() || fees != engine->fees()) {
                    throw std::runtime_error("组合状态、门禁、持仓或费用断言失败");
                }
            } else if (command == "EXPECT_ACTIONS") {
                const auto submits = reader.number<std::size_t>();
                const auto cancels = reader.number<std::size_t>();
                reader.end();
                engine->advance(now);
                if (submits != port.submit_count || cancels != port.cancel_count) {
                    throw std::runtime_error("通道调用次数断言失败");
                }
            } else {
                throw std::invalid_argument("未知P1事件");
            }
            if (report) {
                report->event(command, result);
                report->snapshot(0, *engine);
            }
            const auto positions = engine->positions();
            const auto opening = engine->reservations(false);
            const auto closing = engine->reservations(true);
            output << "EVENT input=[" << line << "] result=" << name(result) << " state=" << name(engine->state())
                   << " gate=" << name(engine->gate()) << " locked=" << engine->locked()
                   << " positions=" << positions[0] << ',' << positions[1] << ',' << positions[2]
                   << " open_reserved=" << opening[0] << ',' << opening[1] << ',' << opening[2]
                   << " close_reserved=" << closing[0] << ',' << closing[1] << ',' << closing[2]
                   << " exit_requested=" << engine->exit_requested()
                   << " fees=" << engine->fees() << " cycle=" << engine->cycle() << " revision=" << engine->revision() << '\n';
            if (command == "BOOK") {
                for (const auto direction : {Direction::SellSynthetic, Direction::BuySynthetic}) {
                    const auto valuation = engine->quotes().value(direction, now);
                    output << "QUOTE line=" << (direction == Direction::SellSynthetic ? 1 : 2)
                           << " issue=" << name(valuation.issue) << " value=" << valuation.line.numerator
                           << '/' << valuation.line.denominator << " top_sufficient=" << valuation.top_sufficient << '\n';
                }
            }
        } catch (const std::exception& error) {
            throw std::runtime_error("P1第" + std::to_string(line_number) + "行: " + error.what());
        }
    }
    if (!engine || input.bad() || !port.submissions.empty() || !port.cancellations.empty()) {
        throw std::runtime_error("仿真输入不完整、读取失败或存在未消费的提交结果脚本");
    }
    output << "END state=" << name(engine->state()) << " gate=" << name(engine->gate())
           << " locked=" << engine->locked() << " submits=" << port.submit_count << " cancels=" << port.cancel_count << '\n';
    if (report) {
        report->finish(0, *engine);
        report->finish_run(port.submit_count, port.cancel_count,
            engine->state() == ComboState::Idle && !engine->locked() && engine->gate() == Gate::Trading && engine->positions() == Quantities{});
    }
    destination.flush();
    if (!destination) { throw std::runtime_error("仿真输出失败"); }
}

}
