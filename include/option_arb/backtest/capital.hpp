#pragma once

#include "option_arb/backtest/csv_replay.hpp"
#include <map>

namespace option_arb {

// 仅用于离线回测。资金以分计量；利率为年化小数，保证金参数不能当作账户实际标准。
struct CapitalPolicy {
    bool enabled{};
    long double initial_cents{100'000'000};
    long double borrowed_cents{100'000'000};
    long double annual_rate{.03L};
    long double funding_spread_bps{};
    long double day_basis{365};
    long double future_margin_rate{.15L};
    long double option_margin_rate{.15L};
    long double option_floor{.5L};
    long double open_utilization{.70L};
    long double warning_utilization{.80L};
    long double liquidation_utilization{.90L};
    long double stress_utilization{.95L};
    long double stress_move{.10L};
    long double stress_time_value_multiplier{1.5L};
    long double stress_margin_multiplier{1.3L};
    long double future_fee_rate{.000023L};
    long double future_close_today_rate{.00023L};
    long double option_fee_cents{1500};
    long double max_batch_units{5};
    static CapitalPolicy read(const std::filesystem::path& path);
};

struct CapitalPosition {
    Quantity quantity{};
    long double cost{};
};

struct CapitalSnapshot {
    long double collateral{};
    long double equity{};
    long double margin{};
    long double frozen{};
    long double stress_available{};
    long double stress_utilization{};
    long double interest{};
    bool stale{};
};

class BacktestCapital final {
public:
    BacktestCapital(CapitalPolicy policy, const std::filesystem::path& output, int first_strike = 7600);
    const CapitalPolicy policy;
    void observe(const std::map<InstrumentId, Book>& books, SessionTime time);
    std::int64_t fee(const TradeFill& fill) const;
    void on_fill(const TradeFill& fill, std::int64_t fee_cents);
    CapitalSnapshot value(SessionTime time, const std::vector<RestingReplayOrder>& orders) const;
    std::int64_t opening_reservation(const CandidateConfig& config) const;
    void record(SessionTime time, const CapitalSnapshot& value, std::uint64_t fills,
                std::uint64_t order_events, bool trigger, bool latched);
    bool breach(const CapitalSnapshot& value) const;
    void finish();
private:
    long double strike(InstrumentId instrument) const;
    int first_strike_{7600};
    long double margin(InstrumentId instrument, Quantity quantity, long double price,
                       long double underlying, long double multiplier = 1) const;
    long double quote(InstrumentId instrument, bool ask) const;
    long double stressed_price(InstrumentId instrument, long double price,
                               long double underlying, long double stressed_underlying) const;
    long double interest(SessionTime time) const;
    std::map<InstrumentId, Book> books_;
    std::map<InstrumentId, CapitalPosition> positions_;
    long double option_cash_{};
    long double future_realized_{};
    long double fees_{};
    long double start_seconds_{-1};
    long double maximum_margin_{};
    long double minimum_available_{1e30L};
    long double maximum_utilization_{};
    long double maximum_stress_utilization_{};
    unsigned triggers_{};
    unsigned margin_call_frames_{};
    std::uint64_t frame_{};
    std::uint64_t last_fills_{~0ULL};
    std::uint64_t last_orders_{~0ULL};
    MonoNs last_minute_{~0ULL};
    SessionTime last_time_{};
    CapitalSnapshot last_{};
    bool last_latched_{};
    std::ofstream snapshots_;
    std::ofstream marks_;
    std::filesystem::path output_;
};

}
