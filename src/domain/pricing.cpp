#include "option_arb/domain/pricing.hpp"
#include <algorithm>
#include <stdexcept>

namespace option_arb {

RationalLine parity_line_from_costs(Direction direction, PriceUnits strike,
                                   Quantity option_quantity, const Prices& costs, Quantity future_quantity) {
    if (option_quantity < 1 || option_quantity > 10 || future_quantity < 1 || future_quantity > 10 || strike <= 0 || strike > max_price) {
        throw std::invalid_argument("价差公式的行权价或配比无效");
    }
    for (const auto cost : costs) {
        if (cost < 0 || cost > max_price * 10) {
            throw std::invalid_argument("价差公式的价量积越界");
        }
    }
    const auto line = strike * option_quantity * future_quantity + (costs[1] - costs[2]) * future_quantity - costs[0] * option_quantity;
    return {direction == Direction::SellSynthetic ? line : -line, option_quantity * future_quantity};
}

const char* name(QuoteIssue issue) {
    switch (issue) {
    case QuoteIssue::None: return "valid";
    case QuoteIssue::Missing: return "missing";
    case QuoteIssue::Invalid: return "invalid";
    case QuoteIssue::Stale: return "stale";
    case QuoteIssue::Timestamp: return "timestamp";
    case QuoteIssue::Insufficient: return "insufficient";
    case QuoteIssue::NeedsDepth: return "needs_depth";
    case QuoteIssue::FeedUnverified: return "feed_unverified";
    case QuoteIssue::FeedMismatch: return "feed_mismatch";
    case QuoteIssue::Level2Required: return "level2_required";
    case QuoteIssue::Frequency: return "feed_frequency";
    case QuoteIssue::IncompleteFeed: return "feed_incomplete";
    }
    throw std::logic_error("无效行情原因");
}

QuoteCalculator::QuoteCalculator(ComboSpec spec, QuotePolicy policy) : spec_(spec), policy_(policy) {
    const auto& future = spec.contracts[0];
    if (spec.target[0] < 1 || spec.target[0] > 10 || spec.target[1] < 1 || spec.target[1] > 10 || spec.target[1] != spec.target[2] ||
        spec.trading_day == 0 || spec.clock_epoch == 0 || future.spec.price_scale == 0 ||
        future.spec.price_scale > 1'000'000 || policy.freshness_ns == 0 || policy.max_exchange_skew_ns == 0 ||
        policy.max_timestamp_resolution_ns == 0 || policy.max_spread <= 0 || policy.max_spread > max_price ||
        policy.depth_limit == 0 || policy.depth_limit > book_depth ||
        (policy.market_data_mode != MarketDataMode::RequireLevel2 &&
         policy.market_data_mode != MarketDataMode::OfflineSimulation &&
         policy.market_data_mode != MarketDataMode::PublicTestLevel1)) {
        throw std::invalid_argument("组合数量、价格尺度或行情策略配置无效");
    }
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        const auto& contract = spec.contracts[leg];
        if (contract.kind != static_cast<ContractKind>(leg) || contract.spec.instrument == 0 ||
            contract.underlying == 0 || contract.underlying != future.underlying ||
            contract.expiry < spec.trading_day || contract.expiry != future.expiry ||
            contract.spec.price_scale != future.spec.price_scale || contract.spec.tick_size <= 0 ||
            contract.spec.tick_size > max_price || contract.spec.quantity_step != 1 ||
            contract.spec.multiplier == 0 || contract.spec.multiplier > 1000 ||
            contract.spec.multiplier * spec.target[leg] != future.spec.multiplier * spec.target[0] ||
            contract.lower_limit <= 0 || contract.upper_limit > max_price ||
            contract.upper_limit < contract.lower_limit ||
            (leg > 0 && (contract.strike <= 0 || contract.strike > max_price ||
                         contract.strike != spec.contracts[1].strike))) {
            throw std::invalid_argument("合约标的、到期、乘数配比或价格边界不匹配");
        }
        for (std::size_t previous = 0; previous < leg; ++previous) {
            if (contract.spec.instrument == spec.contracts[previous].spec.instrument) {
                throw std::invalid_argument("三腿合约必须互不相同");
            }
        }
    }
}

std::array<Side, leg_count> QuoteCalculator::sides(Direction direction) {
    if (direction == Direction::SellSynthetic) {
        return {Side::Buy, Side::Sell, Side::Buy};
    }
    return {Side::Sell, Side::Buy, Side::Sell};
}

bool QuoteCalculator::valid_book(std::size_t leg, const Book& book) const {
    if ((!book.continuous && policy_.market_data_mode != MarketDataMode::PublicTestLevel1) || book.bid_count == 0 || book.ask_count == 0 ||
        book.bid_count > book_depth || book.ask_count > book_depth) {
        return false;
    }
    const auto& contract = spec_.contracts[leg];
    for (const bool bid : {true, false}) {
        const auto& levels = bid ? book.bids : book.asks;
        const auto count = bid ? book.bid_count : book.ask_count;
        for (std::size_t level = 0; level < count; ++level) {
            if (levels[level].quantity <= 0 || levels[level].quantity > max_quantity ||
                levels[level].price < contract.lower_limit || levels[level].price > contract.upper_limit ||
                levels[level].price % contract.spec.tick_size != 0) {
                return false;
            }
            if (level > 0 && (bid ? levels[level].price >= levels[level - 1].price :
                                   levels[level].price <= levels[level - 1].price)) {
                return false;
            }
        }
    }
    return book.bids[0].price <= book.asks[0].price &&
           book.asks[0].price - book.bids[0].price <= policy_.max_spread;
}

Result QuoteCalculator::accept(const Book& book, MonoNs now) {
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        if (spec_.contracts[leg].spec.instrument != book.instrument) {
            continue;
        }
        if (book.sequence == 0 || book.clock_epoch != spec_.clock_epoch || book.trading_day != spec_.trading_day ||
            book.received_ns > now || book.exchange_ns < 0) {
            return Result::Invalid;
        }
        if (present_[leg] && (book.sequence <= books_[leg].sequence ||
            book.exchange_ns < books_[leg].exchange_ns || book.received_ns < books_[leg].received_ns)) {
            return Result::Stale;
        }
        books_[leg] = book;
        present_[leg] = true;
        return Result::Applied;
    }
    return Result::Invalid;
}

QuoteIssue QuoteCalculator::health(std::size_t leg, MonoNs now) const {
    if (!present_[leg]) {
        return QuoteIssue::Missing;
    }
    const auto& book = books_[leg];
    if (policy_.market_data_mode == MarketDataMode::RequireLevel2) {
        if (!book.feed.verified || book.feed.source_id == 0 || book.feed.session_id == 0 ||
            book.feed.service == FeedService::Unknown || policy_.feeds[leg].source_id == 0 ||
            policy_.feeds[leg].session_id == 0) {
            return QuoteIssue::FeedUnverified;
        }
        if (book.feed.source_id != policy_.feeds[leg].source_id ||
            book.feed.session_id != policy_.feeds[leg].session_id) {
            return QuoteIssue::FeedMismatch;
        }
        if (book.feed.service != FeedService::Level2) {
            return QuoteIssue::Level2Required;
        }
        if (policy_.max_publication_interval_ns == 0 || book.feed.publication_interval_ns == 0 ||
            book.feed.publication_interval_ns > policy_.max_publication_interval_ns) {
            return QuoteIssue::Frequency;
        }
        if (!book.feed.complete_snapshot || book.feed.loss_detected) {
            return QuoteIssue::IncompleteFeed;
        }
    }
    // 仅公共测试策略允许一档/未知交易时段；生产模式仍要求已验证Level-2，不修改源字段。
    if(policy_.market_data_mode==MarketDataMode::PublicTestLevel1 &&
       (book.feed.service!=FeedService::Level1 || !book.feed.complete_snapshot || book.feed.loss_detected ||
        book.feed.source_id!=policy_.feeds[leg].source_id || book.feed.session_id!=policy_.feeds[leg].session_id))return QuoteIssue::FeedMismatch;
    if (!valid_book(leg, book)) {
        return QuoteIssue::Invalid;
    }
    if (policy_.market_data_mode!=MarketDataMode::PublicTestLevel1 && (book.resolution_ns == 0 || book.resolution_ns > policy_.max_timestamp_resolution_ns)) {
        return QuoteIssue::Timestamp;
    }
    if (book.received_ns > now || now - book.received_ns > policy_.freshness_ns) {
        return QuoteIssue::Stale;
    }
    return QuoteIssue::None;
}

QuoteIssue QuoteCalculator::paired(MonoNs now) const {
    std::int64_t earliest = std::numeric_limits<std::int64_t>::max();
    std::int64_t latest = 0;
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        const auto issue = health(leg, now);
        if (issue != QuoteIssue::None) {
            return issue;
        }
        earliest = std::min(earliest, books_[leg].exchange_ns);
        latest = std::max(latest, books_[leg].exchange_ns);
    }
    return static_cast<std::uint64_t>(latest - earliest) <= policy_.max_exchange_skew_ns ?
           QuoteIssue::None : QuoteIssue::Timestamp;
}

Valuation QuoteCalculator::value(Direction direction, MonoNs now) const {
    Valuation result;
    result.issue = paired(now);
    if (result.issue != QuoteIssue::None) {
        return result;
    }
    const auto side = sides(direction);
    std::array<std::int64_t, leg_count> costs{};
    result.top_sufficient = true;
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        const auto& levels = side[leg] == Side::Buy ? books_[leg].asks : books_[leg].bids;
        const auto count = std::min(policy_.depth_limit,
            side[leg] == Side::Buy ? books_[leg].ask_count : books_[leg].bid_count);
        auto remaining = spec_.target[leg];
        result.top_sufficient &= levels[0].quantity >= remaining;
        for (std::size_t level = 0; level < count && remaining > 0; ++level) {
            const auto take = std::min(remaining, levels[level].quantity);
            costs[leg] += take * levels[level].price;
            result.limits[leg] = levels[level].price;
            remaining -= take;
        }
        if (remaining != 0) {
            result.issue = QuoteIssue::Insufficient;
            return result;
        }
    }
    result.line = parity_line_from_costs(direction, spec_.contracts[1].strike, spec_.target[1], costs, spec_.target[0]);
    result.costs = costs;
    return result;
}

void QuoteCalculator::set_target(Quantities target) {
    auto updated = spec_;
    updated.target = target;
    const QuoteCalculator checked(updated, policy_);
    spec_ = checked.spec_;
}

QuoteIssue QuoteCalculator::execution_prices(const std::array<Side, leg_count>& sides,
                                            const Quantities& quantities, MonoNs now, Prices& prices) const {
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        if (quantities[leg] == 0) {
            continue;
        }
        const auto issue = health(leg, now);
        if (issue != QuoteIssue::None) {
            return issue;
        }
        if (quantities[leg] < 0) {
            return QuoteIssue::NeedsDepth;
        }
        // 限价取凑足目标量的最后一档；实际成交可获得更优档位价格，不用均价报单。
        const auto& levels = sides[leg] == Side::Buy ? books_[leg].asks : books_[leg].bids;
        const auto count = std::min(policy_.depth_limit,
            sides[leg] == Side::Buy ? books_[leg].ask_count : books_[leg].bid_count);
        auto remaining = quantities[leg];
        for (std::size_t level = 0; level < count && remaining > 0; ++level) {
            remaining -= std::min(remaining, levels[level].quantity);
            prices[leg] = levels[level].price;
        }
        if (remaining != 0) {
            return QuoteIssue::NeedsDepth;
        }
    }
    return QuoteIssue::None;
}

QuoteVector QuoteCalculator::vector() const {
    return {books_[0].sequence, books_[1].sequence, books_[2].sequence};
}

void QuoteCalculator::roll_simulated_day(std::uint32_t day) {
    if (day <= spec_.trading_day || day > spec_.contracts[0].expiry) {
        throw std::invalid_argument("新交易日必须递增且不超过合约到期日");
    }
    spec_.trading_day = day;
    books_ = {};
    present_ = {};
}

}
