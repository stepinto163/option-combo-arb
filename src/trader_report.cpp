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

const char* exit_reason(ExitReason reason) {
    switch (reason) {
    case ExitReason::Manual: return "explicit EXIT request; spread threshold is not the trigger";
    case ExitReason::Spread: return "reverse spread reached the current exit threshold";
    case ExitReason::OpeningTimeout: return "opening / repair observation deadline reached";
    case ExitReason::RepairSpread: return "repair spread check failed; unwind actual fills";
    case ExitReason::RepairLimit: return "repair round limit reached; unwind actual fills";
    case ExitReason::RepairQuotes: return "repair valuation unavailable; unwind actual fills";
    case ExitReason::RepairExecution: return "remaining legs lack valid executable top-of-book quantity";
    case ExitReason::OrderBudget: return "opening batch exceeds the remaining submission budget";
    case ExitReason::SubmissionFailure: return "opening submission was not sent or has an unknown outcome";
    case ExitReason::OrderRejected: return "opening order rejected";
    case ExitReason::RiskPermission: return "risk permission withdrawn; stop opening and unwind actual fills";
    case ExitReason::AccountRisk: return "account margin limit breached; selected by highest executable gross unrealized P&L";
    case ExitReason::AccountStop: return "explicit account STOP request; spread threshold is not the trigger";
    case ExitReason::Schedule: return "second holding day or later: forced-exit time reached; spread threshold is not the trigger";
    }
    return "unknown exit reason";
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

void TraderReport::decision(const Decision& evidence, const ActionContext& context) {
    const auto& spec = candidates_.at(context.strategy_id).spec;
    const auto scale = spec.contracts[0].spec.price_scale;
    std::ostringstream stream;
    stream << '[' << timestamp_ << "][Combination " << (context.strategy_id == 0 ? 1 : context.strategy_id) << "] ";
    if (evidence.kind == DecisionKind::Exit) {
        stream << "EXIT REASON: " << exit_reason(evidence.exit_reason) << '\n';
        if (evidence.exit_reason == ExitReason::OpeningTimeout) {
            stream << "  Replay time " << decimal(static_cast<long double>(context.time) / 1'000'000)
                   << " ms >= deadline " << decimal(static_cast<long double>(evidence.deadline) / 1'000'000) << " ms\n";
        } else if (evidence.exit_reason == ExitReason::Schedule) {
            stream << "  Session time >= configured cutoff " << std::setfill('0') << std::setw(2) << evidence.schedule_second / 3600
                   << ':' << std::setw(2) << evidence.schedule_second / 60 % 60 << ':' << std::setw(2) << evidence.schedule_second % 60
                   << "; closing still requires executable quotes.\n";
        }
    } else if (evidence.kind == DecisionKind::ThresholdChanged) {
        stream << "EXIT THRESHOLD UPDATED: " << points(evidence.previous_threshold, scale) << " -> "
               << points(evidence.threshold, scale) << " points (holding-day schedule)\n";
    } else if (evidence.kind == DecisionKind::AccountEntry || evidence.kind == DecisionKind::AccountReduction) {
        const auto& values = evidence.account;
        const auto occupied = values[0] + values[1] + values[2] + values[3];
        const bool breach = occupied * 10000 > values[4] * values[5];
        stream << (evidence.kind == DecisionKind::AccountEntry ? "ACCOUNT OPEN CHECK" : "ACCOUNT EXIT CHECK") << '\n'
               << "  Occupancy = used + frozen + unreflected local + proposed margin\n  ("
               << decimal(static_cast<long double>(values[0]) / 100) << " + " << decimal(static_cast<long double>(values[1]) / 100)
               << " + " << decimal(static_cast<long double>(values[2]) / 100) << " + " << decimal(static_cast<long double>(values[3]) / 100)
               << ") / equity " << decimal(static_cast<long double>(values[4]) / 100) << " x 100 = "
               << decimal(static_cast<long double>(occupied) * 100 / values[4]) << "% " << (breach ? "> " : "<= ")
               << decimal(static_cast<long double>(values[5]) / 100) << "% -> " << (breach ? "LIMIT BREACHED" : "WITHIN LIMIT") << '\n'
               << (evidence.kind == DecisionKind::AccountEntry ?
                   "  Candidate selected by best eligible spread for this index; funding precheck passed.\n" :
                   "  Reduce one combination, then require a newer funds snapshot before another risk liquidation.\n");
    } else {
        const char* label = evidence.kind == DecisionKind::OpenCheck ? "OPEN CHECK" :
            evidence.kind == DecisionKind::CloseCheck ? "CLOSE CHECK" :
            evidence.kind == DecisionKind::RepairCheck ? "REPAIR OBSERVATION" : "REPAIR RECHECK AFTER CANCEL";
        stream << label << '\n';
        const auto& valuation = evidence.valuation;
        if (valuation.issue != QuoteIssue::None) {
            stream << "  Calculation unavailable: " << name(valuation.issue)
                   << "; no valid spread comparison (not assumed zero).\n";
        } else {
            std::array<std::string, leg_count> prices;
            for (std::size_t leg = 0; leg < leg_count; ++leg) {
                prices[leg] = decimal(static_cast<long double>(valuation.costs[leg]) / spec.target[leg] / scale);
            }
            const auto strike = points(spec.contracts[1].strike, scale);
            const auto spread = decimal(static_cast<long double>(valuation.line.numerator) / valuation.line.denominator / scale);
            if (evidence.direction == Direction::SellSynthetic) {
                stream << "  Formula: K + Call bid - Put ask - Future ask\n  " << strike << " + " << prices[1]
                       << " - " << prices[2] << " - " << prices[0] << " = " << spread << " points\n";
            } else {
                stream << "  Formula: Future bid - (K + Call ask - Put bid)\n  " << prices[0] << " - (" << strike
                       << " + " << prices[1] << " - " << prices[2] << ") = " << spread << " points\n";
            }
            const bool met = valuation.line.at_least(evidence.threshold);
            stream << "  Compare: " << spread << (met ? " >= " : " < ") << points(evidence.threshold, scale)
                   << " -> " << (met ? "MET" : "NOT MET") << '\n';
            if (!met && spread == points(evidence.threshold, scale)) {
                stream << "  Rounded display only; exact comparison in scaled units: " << valuation.line.numerator
                       << " < " << evidence.threshold * valuation.line.denominator << '\n';
            }
            if (!valuation.top_sufficient) {
                stream << "  Prices above are depth-weighted averages; top-of-book quantity is insufficient.\n";
            }
            if (evidence.kind == DecisionKind::OpenCheck) {
                stream << "  Action: " << (met && valuation.top_sufficient ?
                    "start opening prechecks; reserve the three-leg batch before submission.\n" : "do not open in this direction.\n");
            } else if (evidence.kind == DecisionKind::CloseCheck) {
                stream << "  Action: " << (met ? "request exit; actual closing still needs valid executable prices.\n" : "keep holding; reverse spread has not reached the exit threshold.\n");
            }
        }
        if (evidence.kind == DecisionKind::RepairCheck || evidence.kind == DecisionKind::RepairSubmit) {
            stream << "  Distinct quote observations: " << evidence.observations << "/2 | repairs used: "
                   << evidence.repairs << '/' << evidence.repair_limit << '\n';
            if (evidence.kind == DecisionKind::RepairSubmit) {
                stream << "  Recheck uses the full target combination; replacement quantities come from confirmed fills and released reservations.\n";
            } else if (valuation.issue == QuoteIssue::None) {
                if (evidence.repairs >= evidence.repair_limit) {
                    stream << "  Action: exit; repair budget exhausted.\n";
                } else if (valuation.line.at_least(evidence.threshold)) {
                    stream << "  Action: cancel outstanding opening orders, reconcile fills, then recheck before replacement.\n";
                } else {
                    stream << "  Action: " << (evidence.observations < 2 ? "wait for the next distinct valid quote or timeout.\n" : "exit after two unsuccessful observations.\n");
                }
            }
        }
    }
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
