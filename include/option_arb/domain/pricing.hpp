#pragma once

#include "option_arb/domain/types.hpp"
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

enum class MarketDataMode { RequireLevel2, OfflineSimulation, PublicTestLevel1 };
enum class FeedService { Unknown, Level1, Level2 };

struct FeedIdentity {
    std::uint64_t source_id{};
    std::uint64_t session_id{};
};

// 由适配器依据已核实的服务契约提供；不能由档位数量或相邻回调间隔推断。
// 这里只接收完整盘口；增量源必须先恢复为完整盘口，丢包期间标记不可用。
struct FeedEvidence {
    FeedService service{FeedService::Unknown};
    std::uint64_t source_id{};
    std::uint64_t session_id{};
    bool verified{};
    std::uint64_t publication_interval_ns{};
    bool complete_snapshot{};
    bool loss_detected{};
};

struct QuotePolicy {
    MonoNs freshness_ns{};
    std::uint64_t max_exchange_skew_ns{};
    std::uint64_t max_timestamp_resolution_ns{};
    PriceUnits max_spread{};
    MarketDataMode market_data_mode{MarketDataMode::RequireLevel2};
    // 0表示尚未确认，严格模式禁止使用行情；与三腿时间差、新鲜度分别配置。
    std::uint64_t max_publication_interval_ns{};
    // 启动时绑定各腿的已核实来源和会话；更换来源不能沿用旧盘口。
    std::array<FeedIdentity, leg_count> feeds{};
    // 策略可见且可交易的最大档数；计算成本和生成限价必须使用同一值。
    std::size_t depth_limit{book_depth};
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
    FeedEvidence feed;
};

struct RationalLine {
    std::int64_t numerator{};
    std::int64_t denominator{1};
    bool at_least(PriceUnits threshold) const { return numerator >= threshold * denominator; }
};

// 共享整数价差公式；整批价量积按实际两腿数量归一化。调用方负责行情质量与执行许可。
RationalLine parity_line_from_costs(Direction direction, PriceUnits strike,
                                   Quantity option_quantity, const Prices& costs, Quantity future_quantity = 1);

enum class QuoteIssue { None, Missing, Invalid, Stale, Timestamp, Insufficient, NeedsDepth,
                        FeedUnverified, FeedMismatch, Level2Required, Frequency, IncompleteFeed };
const char* name(QuoteIssue issue);

struct Valuation {
    QuoteIssue issue{QuoteIssue::Missing};
    RationalLine line;
    Prices limits{};
    bool top_sufficient{};
    // 与line同一次估值的三腿价量积，供离线解释加权价格。
    Prices costs{};
};

// 输入必须已转换为相同指数点尺度；按乘数匹配整批数量，每腿最多10手同月份合约。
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
    std::size_t depth_limit() const { return policy_.depth_limit; }
    void set_target(Quantities target);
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
