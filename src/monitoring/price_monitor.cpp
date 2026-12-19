#include "option_arb/monitoring/price_monitor.hpp"
#include <algorithm>
#include <iomanip>
#include <ostream>
#include <stdexcept>

namespace option_arb {

PriceMonitor::PriceMonitor(std::array<InstrumentSpec, 3> instruments, PriceUnits strike, std::uint32_t day)
    : instruments_(instruments), strike_(strike), day_(day), option_quantity_(0) {
    if (strike <= 0 || strike > max_price || day == 0 || instruments[1].multiplier == 0 ||
        instruments[0].multiplier % instruments[1].multiplier != 0) {
        throw std::invalid_argument("观察组合行权价、日期或乘数无效");
    }
    option_quantity_ = instruments[0].multiplier / instruments[1].multiplier;
    if (option_quantity_ < 1 || option_quantity_ > 10 || instruments[1].multiplier != instruments[2].multiplier) {
        throw std::invalid_argument("观察组合乘数配比无效");
    }
    for (std::size_t leg = 0; leg < 3; ++leg) {
        const auto& spec = instruments[leg];
        if (spec.instrument == 0 || spec.price_scale == 0 || spec.price_scale > 1'000'000 ||
            spec.price_scale != instruments[0].price_scale || spec.tick_size <= 0) {
            throw std::invalid_argument("观察合约标识或价格尺度无效");
        }
        for (std::size_t previous = 0; previous < leg; ++previous) {
            if (spec.instrument == instruments[previous].instrument) {
                throw std::invalid_argument("观察合约标识重复");
            }
        }
    }
}

Result PriceMonitor::accept(const Book& book) {
    for (std::size_t leg = 0; leg < 3; ++leg) {
        if (instruments_[leg].instrument != book.instrument) {
            continue;
        }
        if (book.trading_day != day_ || book.sequence == 0 || book.clock_epoch == 0 || book.bid_count == 0 ||
            book.ask_count == 0 || book.bid_count > book_depth || book.ask_count > book_depth || book.exchange_ns < 0) {
            invalid_[leg] = true;
            return Result::Invalid;
        }
        if (books_[leg] && (book.clock_epoch != books_[leg]->clock_epoch || book.sequence <= books_[leg]->sequence ||
            book.exchange_ns < books_[leg]->exchange_ns || book.received_ns < books_[leg]->received_ns)) {
            invalid_[leg] = true;
            return Result::Stale;
        }
        for (const bool bid : {true, false}) {
            const auto& levels = bid ? book.bids : book.asks;
            const auto count = bid ? book.bid_count : book.ask_count;
            for (std::size_t level = 0; level < count; ++level) {
                if (levels[level].price <= 0 || levels[level].price > max_price || levels[level].quantity <= 0 ||
                    levels[level].quantity > max_quantity || levels[level].price % instruments_[leg].tick_size != 0 ||
                    (level > 0 && (bid ? levels[level].price >= levels[level - 1].price : levels[level].price <= levels[level - 1].price))) {
                    invalid_[leg] = true;
                    return Result::Invalid;
                }
            }
        }
        if (book.bids[0].price > book.asks[0].price) {
            invalid_[leg] = true;
            return Result::Invalid;
        }
        books_[leg] = book;
        invalid_[leg] = false;
        ++updates_;
        return Result::Applied;
    }
    return Result::Unowned;
}

void PriceMonitor::invalidate(InstrumentId instrument) {
    for (std::size_t leg = 0; leg < 3; ++leg) {
        if (instruments_[leg].instrument == instrument) {
            invalid_[leg] = true;
        }
    }
}

void PriceMonitor::print(std::ostream& output, MonoNs now) const {
    const auto flags = output.flags();
    const auto precision = output.precision();
    output << std::fixed << std::setprecision(4);
    const double scale = instruments_[0].price_scale;
    output << "LIVE SIGNAL OBSERVATION updates=" << updates_ << " K=" << strike_ / scale
           << " target=1:" << option_quantity_ << ':' << option_quantity_ << "\n";
    output << "  market_data_mode=observation_only level2_eligibility=not_evaluated\n";
    const std::array names{"FUTURE", "CALL", "PUT"};
    bool available = true;
    bool session_verified = true;
    bool precision_verified = true;
    std::int64_t earliest = std::numeric_limits<std::int64_t>::max();
    std::int64_t latest = 0;
    for (std::size_t leg = 0; leg < 3; ++leg) {
        output << "  " << names[leg];
        if (!books_[leg]) {
            output << " WAITING_FOR_PRICE\n";
            available = false;
            continue;
        }
        const auto& book = *books_[leg];
        const bool stale = book.received_ns > now || now - book.received_ns > 5'000'000'000ULL;
        output << " bid=" << book.bids[0].price / scale << " x " << book.bids[0].quantity
               << " ask=" << book.asks[0].price / scale << " x " << book.asks[0].quantity
               << " seq=" << book.sequence << " receive_age_ms=" << (book.received_ns > now ? 0 : (now - book.received_ns) / 1'000'000)
               << (invalid_[leg] ? " INVALID_LATEST_INPUT" : stale ? " STALE" : "") << '\n';
        available &= !invalid_[leg] && !stale;
        session_verified &= book.continuous;
        precision_verified &= book.resolution_ns > 0 && book.resolution_ns <= 100'000'000;
        earliest = std::min(earliest, book.exchange_ns);
        latest = std::max(latest, book.exchange_ns);
    }
    if (available) {
        output << "  displayed_exchange_skew_ms=" << (latest - earliest) / 1'000'000 << " (source precision must also be verified)\n";
        for (const auto direction : {Direction::SellSynthetic, Direction::BuySynthetic}) {
            const auto sides = QuoteCalculator::sides(direction);
            Prices costs{};
            bool enough = true;
            bool top_sufficient = true;
            for (std::size_t leg = 0; leg < 3; ++leg) {
                const auto& book = *books_[leg];
                const auto& levels = sides[leg] == Side::Buy ? book.asks : book.bids;
                const auto count = sides[leg] == Side::Buy ? book.ask_count : book.bid_count;
                Quantity remaining = leg == 0 ? 1 : option_quantity_;
                top_sufficient &= levels[0].quantity >= remaining;
                for (std::size_t level = 0; level < count && remaining > 0; ++level) {
                    const auto take = std::min(remaining, levels[level].quantity);
                    costs[leg] += levels[level].price * take;
                    remaining -= take;
                }
                enough &= remaining == 0;
            }
            const bool sell = direction == Direction::SellSynthetic;
            output << "  " << (sell ? "SELL_SYNTHETIC" : "BUY_SYNTHETIC") << " ";
            if (!enough) {
                output << "INSUFFICIENT_DEPTH (no spread calculated)\n";
                continue;
            }
            const auto line = parity_line_from_costs(direction, strike_, option_quantity_, costs);
            const auto threshold = static_cast<PriceUnits>(5) * instruments_[0].price_scale;
            output << "Formula: " << (sell ? "K + Call bid - Put ask - Future ask" : "Future bid - K - Call ask + Put bid")
                   << " (quantity-weighted)\n    ";
            const double future = costs[0] / scale;
            const double call = costs[1] / scale / option_quantity_;
            const double put = costs[2] / scale / option_quantity_;
            if (sell) {
                output << strike_ / scale << " + " << call << " - " << put << " - " << future;
            } else {
                output << future << " - " << strike_ / scale << " - " << call << " + " << put;
            }
            output << " = " << line.numerator / scale / line.denominator << " points; compare >= 5 -> "
                   << (line.at_least(threshold) ? "MET" : "NOT_MET") << "; top_quantity=" << (top_sufficient ? "enough" : "insufficient") << '\n';
        }
    } else {
        output << "  SPREAD_UNAVAILABLE: missing, invalid or stale prices\n";
    }
    output << "  ACTION=OBSERVE_ONLY orders_sent=0 fills_assumed=0"
           << " session=" << (session_verified && available ? "verified" : "unverified")
           << " timestamp_precision=" << (precision_verified && available ? "verified" : "unverified")
           << " reconciliation=unverified execution=disabled\n" << std::flush;
    output.flags(flags);
    output.precision(precision);
}

}
