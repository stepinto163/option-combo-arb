#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace option_arb {

using Quantity = std::int64_t;
using PriceUnits = std::int64_t;
using InstrumentId = std::uint32_t;
using IntentId = std::uint64_t;
using MonoNs = std::uint64_t;

inline constexpr Quantity max_quantity = 1'000'000;
inline constexpr PriceUnits max_price = 1'000'000'000;
inline constexpr std::size_t intent_capacity = 64;
inline constexpr std::size_t order_capacity = 128;
inline constexpr std::size_t fill_capacity = 1024;
inline constexpr std::size_t timer_capacity = 64;

static_assert(max_price <= std::numeric_limits<PriceUnits>::max() / max_quantity / fill_capacity);
static_assert(max_quantity <= std::numeric_limits<Quantity>::max() / fill_capacity);

// 标识为离线规范化索引；接入层必须无碰撞映射原始标识，不能截断字符串或只用哈希。
struct OrderKey {
    std::uint32_t account{};
    std::uint64_t session{};
    std::uint64_t reference{};
    bool operator==(const OrderKey&) const = default;
};

// 同一成交的实时与查询回报使用相同键；连接重建不能改变其去重身份。
struct TradeKey {
    std::uint32_t account{};
    std::uint32_t exchange{};
    std::uint32_t trading_day{};
    std::uint64_t scope{};
    std::uint64_t reference{};
    bool operator==(const TradeKey&) const = default;
};

enum class Side { Buy, Sell };
enum class OpenClose { Open, CloseToday, CloseYesterday };
enum class OrderState { PendingSubmit, Working, PartFilled, Filled, Canceled, Rejected, Unknown };
enum class SubmitResult { AcceptedLocally, NotSent, OutcomeUnknown };
enum class Gate { Trading, Recovering, Halted };
enum class Result { Applied, Duplicate, Stale, Blocked, Invalid, Conflict, Capacity, Unowned };

struct EventHeader {
    std::uint32_t schema_version{1};
    std::uint32_t source_id{};
    std::uint64_t connection_epoch{};
    std::optional<std::uint64_t> source_sequence;
    std::uint64_t core_sequence{};
    std::uint64_t clock_epoch{};
    MonoNs receive_mono_ns{};
    std::optional<std::int64_t> exchange_time;
    std::uint32_t trading_day{};
    std::uint32_t quality_flags{};
};

struct InstrumentSpec {
    InstrumentId instrument{};
    std::uint32_t price_scale{};
    PriceUnits tick_size{};
    std::uint32_t multiplier{};
    Quantity quantity_step{};
};

// P0意图仅表示一条腿的累计成交预算，不等同于账户持仓或完整组合状态。
struct LegIntent {
    IntentId id{};
    std::uint64_t combo_id{};
    std::uint32_t account{};
    InstrumentId instrument{};
    Side side{};
    OpenClose open_close{};
    Quantity target{};
    bool operator==(const LegIntent&) const = default;
};

struct OrderRequest {
    OrderKey key;
    IntentId intent{};
    PriceUnits limit_price{};
    Quantity quantity{};
    bool operator==(const OrderRequest&) const = default;
};

struct TradeFill {
    TradeKey key;
    OrderKey order;
    InstrumentId instrument{};
    Side side{};
    OpenClose open_close{};
    Quantity quantity{};
    PriceUnits price{};
    bool operator==(const TradeFill&) const = default;
};

struct OrderUpdate {
    OrderKey order;
    OrderState state{};
    Quantity original_quantity{};
    Quantity cumulative_fill{};
    std::optional<Quantity> terminal_unfilled;
};

struct Exposure {
    Quantity filled{};
    Quantity reserved{};
    Quantity remaining{};
};

constexpr bool terminal(OrderState state) {
    return state == OrderState::Filled || state == OrderState::Canceled || state == OrderState::Rejected;
}

const char* name(Result value);
const char* name(Gate value);
const char* name(OrderState value);

}
