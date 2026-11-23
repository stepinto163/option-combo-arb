#include "option_arb/trader_report.hpp"
#include <iomanip>
#include <locale>
#include <ostream>
#include <sstream>
#include <stdexcept>

namespace option_arb {
namespace {
std::string decimal(long double value) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::fixed << std::setprecision(4) << value;
    auto text = stream.str();
    while (text.back() == '0') { text.pop_back(); }
    if (text.back() == '.') { text.pop_back(); }
    return text;
}

std::string points(PriceUnits value, std::uint32_t scale) {
    return decimal(static_cast<long double>(value) / scale);
}

const char* kind(ContractKind value) {
    if (value == ContractKind::Future) { return "FUTURE"; }
    return value == ContractKind::Call ? "CALL" : "PUT";
}

const char* offset(OpenClose value) {
    if (value == OpenClose::Open) { return "OPEN"; }
    return value == OpenClose::CloseToday ? "CLOSE TODAY" : "CLOSE YESTERDAY";
}

const char* submission(SubmitResult value) {
    if (value == SubmitResult::AcceptedLocally) { return "accepted locally; awaiting execution reports"; }
    if (value == SubmitResult::NotSent) { return "NOT SENT"; }
    return "OUTCOME UNKNOWN; keep reservation, do not resend";
}

const char* state(ComboState value) {
    switch (value) {
    case ComboState::Idle: return "IDLE";
    case ComboState::Opening: return "OPENING";
    case ComboState::RepairingOpen: return "PARTIAL OPEN / REPAIRING";
    case ComboState::CancelingOpen: return "WAITING FOR OPENING ORDERS TO CLEAR";
    case ComboState::VerifyingOpen: return "OPEN FILLS COMPLETE / AWAITING VERIFICATION";
    case ComboState::Holding: return "HOLDING VERIFIED COMBINATION";
    case ComboState::Closing: return "CLOSING";
    case ComboState::VerifyingFlat: return "FLAT / AWAITING VERIFICATION";
    }
    return "UNKNOWN";
}

const char* gate(Gate value) {
    if (value == Gate::Trading) { return "normal"; }
    return value == Gate::Recovering ? "RECOVERY REQUIRED; new orders blocked" : "HALTED; new orders blocked";
}

std::string positions(const Quantities& quantities) {
    std::ostringstream stream;
    const char* labels[] = {"Future", "Call", "Put"};
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        if (leg != 0) { stream << " | "; }
        stream << labels[leg] << ' ';
        if (quantities[leg] > 0) { stream << '+'; }
        stream << quantities[leg];
    }
    return stream.str();
}
}

TraderReport::TraderReport(std::ostream& output) : output_(output) {
    output_ << "OPTIONS / FUTURES ARBITRAGE - TRADER REPORT\n"
            << "OFFLINE SIMULATION | Scripted quotes, fills and verification; no live orders.\n"
            << "Prices: index points. Positions: + long / - short.\n"
            << "Times are replay timestamps, not latency measurements.\n"
            << "Reserved quantities are working or unresolved orders, not margin.\n\n";
}

void TraderReport::configure(std::uint32_t id, const ComboSpec& spec, const ExecutionPolicy& policy) {
    candidates_[id] = {spec, policy, {}, 0, 0, ComboState::Idle};
    output_ << "Combination " << (id == 0 ? 1 : id) << ": index " << spec.contracts[0].underlying
            << ", strike " << points(spec.contracts[1].strike, spec.contracts[1].spec.price_scale)
            << ", expiry " << spec.contracts[0].expiry << '\n';
    output_ << "  Target lots F/C/P: " << spec.target[0] << '/' << spec.target[1] << '/' << spec.target[2]
            << " | open spread >= " << points(policy.open_threshold, spec.contracts[0].spec.price_scale)
            << " | repair >= " << points(policy.repair_threshold, spec.contracts[0].spec.price_scale)
            << " | initial reverse exit >= " << points(policy.exit_threshold, spec.contracts[0].spec.price_scale)
            << " points\n";
}

void TraderReport::clock(MonoNs now, std::uint32_t day, unsigned second) {
    now_ = now;
    std::ostringstream stream;
    if (day != 0) {
        stream << day << ' ' << std::setfill('0') << std::setw(2) << second / 3600 << ':'
               << std::setw(2) << second / 60 % 60 << ':' << std::setw(2) << second % 60;
    } else {
        stream << "t=" << decimal(static_cast<long double>(now) / 1'000'000) << " ms";
    }
    timestamp_ = stream.str();
}

void TraderReport::prefix(std::uint32_t id) {
    output_ << '[' << timestamp_ << "][Combination " << (id == 0 ? 1 : id) << "] ";
}

void TraderReport::book(const Book& book, Result result) {
    for (const auto& [id, candidate] : candidates_) {
        static_cast<void>(id);
        for (const auto& value : candidate.spec.contracts) {
            if (value.spec.instrument != book.instrument) { continue; }
            output_ << '[' << timestamp_ << "] QUOTE INPUT " << kind(value.kind) << " #" << book.instrument;
            if (value.kind != ContractKind::Future) { output_ << " K=" << points(value.strike, value.spec.price_scale); }
            output_ << " | bid ";
            if (book.bid_count != 0) {
                output_ << points(book.bids[0].price, value.spec.price_scale) << " x " << book.bids[0].quantity;
            } else { output_ << "missing"; }
            output_ << " | ask ";
            if (book.ask_count != 0) {
                output_ << points(book.asks[0].price, value.spec.price_scale) << " x " << book.asks[0].quantity;
            } else { output_ << "missing"; }
            output_ << " | " << name(result) << '\n';
            return;
        }
    }
}

const Contract& TraderReport::contract(std::uint32_t id, InstrumentId instrument) const {
    for (const auto& value : candidates_.at(id).spec.contracts) {
        if (value.spec.instrument == instrument) { return value; }
    }
    throw std::logic_error("报告引用未登记合约");
}

void TraderReport::submit(const OutboundOrder& order, const ActionContext& context, SubmitResult result) {
    const auto& value = contract(context.strategy_id, order.instrument);
    auto& candidate = candidates_.at(context.strategy_id);
    std::ostringstream stream;
    if (order.open_close == OpenClose::Open && value.kind == ContractKind::Future && candidate.announced_cycle != context.cycle) {
        stream << '[' << timestamp_ << "][Combination " << (context.strategy_id == 0 ? 1 : context.strategy_id)
               << "] OPEN SIGNAL | " << (order.side == Side::Buy ? "SELL SYNTHETIC / BUY FUTURE" : "BUY SYNTHETIC / SELL FUTURE") << '\n';
        candidate.announced_cycle = context.cycle;
    }
    stream << '[' << timestamp_ << "][Combination " << (context.strategy_id == 0 ? 1 : context.strategy_id) << "] "
            << "ORDER #" << (order.request.key.reference & 0xffffffffULL) << " | "
            << (order.side == Side::Buy ? "BUY " : "SELL ") << order.request.quantity << ' ' << kind(value.kind)
            << " @ " << points(order.request.limit_price, value.spec.price_scale)
            << " | " << offset(order.open_close) << " | " << submission(result) << '\n';
    actions_.push_back(stream.str());
}

void TraderReport::cancel(OrderKey key, const ActionContext& context, SubmitResult result) {
    std::ostringstream stream;
    stream << '[' << timestamp_ << "][Combination " << (context.strategy_id == 0 ? 1 : context.strategy_id) << "] "
            << "CANCEL REQUEST #" << (key.reference & 0xffffffffULL) << " | " << submission(result)
            << "; reservation remains until reconciled\n";
    actions_.push_back(stream.str());
}

void TraderReport::alert(const char* reason, const ActionContext& context) {
    const auto identity = std::to_string(now_) + ':' + reason;
    if (last_alerts_[context.strategy_id] == identity) { return; }
    last_alerts_[context.strategy_id] = identity;
    std::ostringstream stream;
    stream << '[' << timestamp_ << "][";
    if (context.strategy_id == 0 && !candidates_.contains(0)) {
        stream << "ACCOUNT";
    } else {
        stream << "Combination " << (context.strategy_id == 0 ? 1 : context.strategy_id);
    }
    stream << "] ALERT: " << reason << '\n';
    actions_.push_back(stream.str());
}

void TraderReport::fill(std::uint32_t id, const TradeFill& fill, Result result) {
    const auto& value = contract(id, fill.instrument);
    prefix(id);
    output_ << "FILL REPORT #" << (fill.order.reference & 0xffffffffULL) << " | "
            << (fill.side == Side::Buy ? "BUY " : "SELL ") << fill.quantity << ' ' << kind(value.kind)
            << " @ " << points(fill.price, value.spec.price_scale) << " | " << offset(fill.open_close);
    if (result == Result::Applied) {
        ++fill_reports_;
        output_ << " | recorded\n";
    } else if (result == Result::Duplicate) {
        output_ << " | DUPLICATE - not counted again\n";
    } else {
        output_ << " | " << name(result) << " - inspect reconciliation; not a clean fill confirmation\n";
    }
}

void TraderReport::update(std::uint32_t id, const OrderUpdate& update, Result result) {
    prefix(id);
    output_ << "ORDER REPORT #" << (update.order.reference & 0xffffffffULL) << " | " << name(update.state)
            << " | cumulative filled reported=" << update.cumulative_fill << '/' << update.original_quantity
            << " | " << name(result) << " (trade reports determine confirmed positions)\n";
}

void TraderReport::event(const std::string& operation, Result result) {
    if (result != Result::Applied || operation == "EXIT" || operation == "STOP" || operation == "RESUME" || operation == "ROLL") {
        output_ << '[' << timestamp_ << "] INPUT " << operation << " -> " << name(result) << '\n';
    }
}

void TraderReport::snapshot(std::uint32_t id, const ComboEngine& engine) {
    for (const auto& action : actions_) { output_ << action; }
    actions_.clear();
    auto& candidate = candidates_.at(id);
    if (engine.cycle() == 0 && !engine.locked()) { return; }
    const auto current_positions = engine.positions();
    const auto opening = engine.reservations(false);
    const auto closing = engine.reservations(true);
    std::ostringstream stream;
    stream << state(engine.state()) << " | gate: " << gate(engine.gate()) << " | cycle " << engine.cycle()
           << " | lock " << (engine.locked() ? "held" : "released") << '\n'
           << "  Position: " << positions(current_positions) << '\n'
           << "  Open reserved F/C/P: " << opening[0] << '/' << opening[1] << '/' << opening[2]
           << " | Close reserved F/C/P: " << closing[0] << '/' << closing[1] << '/' << closing[2] << '\n';
    if (stream.str() != candidate.last_snapshot) {
        prefix(id);
        output_ << stream.str();
        candidate.last_snapshot = stream.str();
    }
    if (engine.cycle() != candidate.last_cycle || engine.state() != candidate.last_state) {
        for (const auto direction : {Direction::SellSynthetic, Direction::BuySynthetic}) {
            const auto valuation = engine.quotes().value(direction, now_);
            output_ << "  Current " << (direction == Direction::SellSynthetic ? "synthetic minus future" : "future minus synthetic") << ": ";
            if (valuation.issue == QuoteIssue::None) {
                output_ << decimal(static_cast<long double>(valuation.line.numerator) / valuation.line.denominator /
                                   candidate.spec.contracts[0].spec.price_scale)
                        << " points" << (valuation.top_sufficient ? "" : " (top quantity insufficient)") << '\n';
            } else {
                output_ << "unavailable (" << name(valuation.issue) << ")\n";
            }
        }
        candidate.last_cycle = engine.cycle();
        candidate.last_state = engine.state();
    }
}

void TraderReport::account(const PortfolioEngine& portfolio) {
    std::ostringstream stream;
    stream << "ACCOUNT | active combinations=" << portfolio.active_count() << " | gate: " << gate(portfolio.gate())
           << " | new openings " << (portfolio.reduce_only() ? "STOPPED (reduce only)" : "subject to normal checks")
           << " | local margin not yet reflected=" << decimal(static_cast<long double>(portfolio.unreflected_margin()) / 100)
           << " simulated currency units | exit deadline missed=" << (portfolio.final_exit_incomplete() ? "YES" : "no") << '\n';
    if (stream.str() != last_account_) {
        output_ << '[' << timestamp_ << "] " << stream.str();
        last_account_ = stream.str();
    }
}

void TraderReport::funds(const AccountFunds& funds, Result result) {
    output_ << '[' << timestamp_ << "] FUNDS | equity=" << decimal(static_cast<long double>(funds.equity) / 100)
            << " | used margin=" << decimal(static_cast<long double>(funds.margin_used) / 100)
            << " | frozen=" << decimal(static_cast<long double>(funds.frozen_open) / 100)
            << " simulated currency units | snapshot " << name(result) << '\n';
}

void TraderReport::finish(std::uint32_t id, const ComboEngine& engine) {
    if (engine.cycle() == 0 && !engine.locked()) { return; }
    const bool complete = engine.state() == ComboState::Idle && !engine.locked() && engine.gate() == Gate::Trading
                       && engine.positions() == Quantities{};
    const auto& spec = candidates_.at(id).spec;
    std::array<long double, leg_count> cash{};
    Quantities bought{};
    Quantities sold{};
    const auto& ledger = engine.ledger();
    for (std::size_t index = 0; index < ledger.fill_count(); ++index) {
        const auto& fill = ledger.fill_at(index);
        const auto* order = ledger.order(fill.order);
        const auto* intent = order == nullptr ? nullptr : ledger.intent(order->request.intent);
        if (intent == nullptr || (intent->combo_id >> 32) != id) { continue; }
        for (std::size_t leg = 0; leg < leg_count; ++leg) {
            const auto& instrument = spec.contracts[leg].spec;
            if (instrument.instrument != fill.instrument) { continue; }
            const auto amount = static_cast<long double>(fill.quantity) * fill.price * instrument.multiplier / instrument.price_scale;
            if (fill.side == Side::Buy) {
                bought[leg] += fill.quantity;
                cash[leg] -= amount;
            } else {
                sold[leg] += fill.quantity;
                cash[leg] += amount;
            }
        }
    }
    output_ << "\nCombination " << (id == 0 ? 1 : id) << " FINAL | " << (complete ? "FLAT AND VERIFIED" : "UNFINISHED - inspect positions / orders / verification")
            << "\n  Position: " << positions(engine.positions()) << '\n';
    if (complete && bought == sold) {
        long double total = 0;
        for (std::size_t leg = 0; leg < leg_count; ++leg) {
            output_ << "  " << kind(spec.contracts[leg].kind) << ": bought " << bought[leg] << ", sold " << sold[leg]
                    << ", gross P&L " << decimal(cash[leg]) << '\n';
            total += cash[leg];
        }
        output_ << "  Gross realized P&L: " << decimal(total) << " (simulated multiplier currency units; all cycles)\n";
    } else {
        output_ << "  Gross realized P&L: not finalized; open or unreconciled exposure remains.\n";
    }
    output_ << "  Latest-cycle fees: " << engine.fees() << " raw fixture fee units (not deducted from gross P&L).\n";
}

void TraderReport::finish_run(std::size_t submits, std::size_t cancels, bool complete) {
    const auto result = !complete ? "UNFINISHED / RECOVERY REQUIRED" :
        submits == 0 ? "NO TRADES / NO ACTIVE COMBINATIONS" : "FLAT AND VERIFIED / NO UNRESOLVED EXPOSURE";
    output_ << "\nRUN SUMMARY | " << result
            << "\n  Order submission calls: " << submits << " | Cancel calls: " << cancels
            << " | Applied fill reports: " << fill_reports_
            << "\n  Net profit is not reported: fixture fees/financing are not production costs.\n"
            << "  Replay finished; this does not establish live trading readiness.\n";
}
}
