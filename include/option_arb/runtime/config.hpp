#pragma once
#include "option_arb/domain/types.hpp"
#include <filesystem>
#include <string>
#include <vector>
#include "option_arb/backtest/session.hpp"
namespace option_arb::runtime {
enum class RunMode { Observe, PublicExecution, PublicStrategy, Historical };
const char *name(RunMode mode);
enum class Provider { Ctp, Yd, Historical, Simulated };
const char *name(Provider provider);
struct ConnectionConfig {
    Provider provider{};
    std::filesystem::path library;
    std::string endpoint, broker, user, investor, password, app_id, auth_code;
    unsigned port{};
    bool operator==(const ConnectionConfig &) const = default;
};
struct InstrumentConfig {
    InstrumentSpec spec{};
    std::string symbol, exchange;
};
struct RuntimeConfig {
    RunMode mode{RunMode::Observe};
    bool management_enabled{};
    bool terminal_control{};
    std::filesystem::path terminal_directory;
    std::optional<HistoricalRunConfig> historical;
    std::optional<StrategyConfig> strategy;
    unsigned trading_seconds{60};
    unsigned replay_wall_timeout_seconds{900};
    double min_available{1000};
    PriceUnits open_threshold{70000}, exit_threshold{-40000};
    ConnectionConfig market, execution;
    std::vector<InstrumentConfig> instruments;
    std::filesystem::path state_directory;
    unsigned startup_timeout_seconds{40};
    unsigned observation_seconds{15};
    std::uint32_t account_id{1};
};
// 只在启动期读取；未知字段、重复键和不支持的实盘模式均拒绝，绝不静默回退。
RuntimeConfig read_config(const std::filesystem::path &path);
} // namespace option_arb::runtime
