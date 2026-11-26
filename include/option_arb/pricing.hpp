#pragma once

#include "option_arb/types.hpp"
#include <array>

namespace option_arb {

inline constexpr std::size_t leg_count = 3;
inline constexpr std::size_t book_depth = 5;
using Quantities = std::array<Quantity, leg_count>;
using Prices = std::array<PriceUnits, leg_count>;
using QuoteVector = std::array<std::uint64_t, leg_count>;
enum class Direction { SellSynthetic, BuySynthetic };
enum class ContractKind { Future, Call, Put };

struct Contract {
    InstrumentSpec spec;
    ContractKind kind{};
    std::uint32_t underlying{};
    std::uint32_t expiry{};
    PriceUnits strike{};
    PriceUnits lower_limit{};
    PriceUnits upper_limit{};
};

struct ComboSpec {
    std::array<Contract, leg_count> contracts;
    Quantities target;
    std::uint32_t trading_day{};
    std::uint64_t clock_epoch{};
};

struct QuotePolicy {
    MonoNs freshness_ns{};
    std::uint64_t max_exchange_skew_ns{};
    std::uint64_t max_timestamp_resolution_ns{};
    PriceUnits max_spread{};
};

struct Level {
    PriceUnits price{};
    Quantity quantity{};
};

struct Book {
    InstrumentId instrument{};
    std::uint64_t sequence{};
    std::uint64_t clock_epoch{};
    MonoNs received_ns{};
    std::int64_t exchange_ns{};
    std::uint64_t resolution_ns{};
    std::uint32_t trading_day{};
    bool continuous{};
    std::array<Level, book_depth> bids{};
    std::array<Level, book_depth> asks{};
    std::size_t bid_count{};
    std::size_t ask_count{};
};

struct RationalLine {
    std::int64_t numerator{};
    std::int64_t denominator{1};
    bool at_least(PriceUnits threshold) const { return numerator >= threshold * denominator; }
};

// 共享整数价差公式；调用方分别负责行情质量与执行许可，不在这里开放交易门禁。
RationalLine parity_line_from_costs(Direction direction, PriceUnits strike,
                                   Quantity option_quantity, const Prices& costs);

enum class QuoteIssue { None, Missing, Invalid, Stale, Timestamp, Insufficient, NeedsDepth };
const char* name(QuoteIssue issue);

struct Valuation {
    QuoteIssue issue{QuoteIssue::Missing};
    RationalLine line;
    Prices limits{};
    bool top_sufficient{};
    // 与line同一次估值的三腿价量积，供离线解释加权价格。
    Prices costs{};
};

// 输入必须已转换为相同指数点尺度；P1限定一个期货与最多10手同月份期权。
class QuoteCalculator {
public:
    QuoteCalculator(ComboSpec spec, QuotePolicy policy);
    Result accept(const Book& book, MonoNs now);
    Valuation value(Direction direction, MonoNs now) const;
    QuoteIssue execution_prices(const std::array<Side, leg_count>& sides,
                                const Quantities& quantities, MonoNs now, Prices& prices) const;
    QuoteVector vector() const;
    void roll_simulated_day(std::uint32_t day);
    const ComboSpec& spec() const { return spec_; }
    static std::array<Side, leg_count> sides(Direction direction);

private:
    QuoteIssue health(std::size_t leg, MonoNs now) const;
    QuoteIssue paired(MonoNs now) const;
    bool valid_book(std::size_t leg, const Book& book) const;
    ComboSpec spec_;
    QuotePolicy policy_;
    std::array<Book, leg_count> books_{};
    std::array<bool, leg_count> present_{};
};

}
