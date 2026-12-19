#pragma once
#include "option_arb/domain/types.hpp"
#include <filesystem>
#include <string>
#include <vector>
namespace option_arb::runtime {
enum class Provider { Ctp, Yd };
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
