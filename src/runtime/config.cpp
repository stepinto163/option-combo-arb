#include "option_arb/runtime/config.hpp"
#include <charconv>
#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
namespace option_arb::runtime {
namespace {
using Fields = std::map<std::string, std::string>;
std::string trim(std::string value) {
    const auto begin = value.find_first_not_of(" \t\r\n");
    return begin == std::string::npos ? "" : value.substr(begin, value.find_last_not_of(" \t\r\n") - begin + 1);
}
// 错误只包含键名及行号，不回显密码、授权字段或原始配置行。
Fields parse(const std::filesystem::path &path) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("无法读取启动配置文件");
    }
    Fields fields;
    std::string section, line;
    unsigned number = 0;
    std::size_t total = 0;
    while (std::getline(input, line)) {
        ++number;
        total += line.size();
        if (total > 131072) {
            throw std::runtime_error("配置文件超过128KiB上限");
        }
        if (number == 1 && line.starts_with("\xEF\xBB\xBF")) {
            line.erase(0, 3);
        }
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        if (line.size() > 4096 || line.find('\0') != std::string::npos) {
            throw std::runtime_error("配置行无效，行号=" + std::to_string(number));
        }
        if (line.front() == '[' && line.back() == ']') {
            section = trim(line.substr(1, line.size() - 2));
            if (section.empty()) {
                throw std::runtime_error("配置节名为空");
            }
            continue;
        }
        const auto separator = line.find('=');
        if (section.empty() || separator == std::string::npos) {
            throw std::runtime_error("配置格式错误，行号=" + std::to_string(number));
        }
        const auto key = section + '.' + trim(line.substr(0, separator));
        if (!fields.emplace(key, trim(line.substr(separator + 1))).second) {
            throw std::runtime_error("配置键重复：" + key);
        }
    }
    return fields;
}
std::string take(Fields &fields, const std::string &key, const std::string &fallback = "") {
    const auto found = fields.find(key);
    if (found == fields.end()) {
        return fallback;
    }
    auto value = found->second;
    fields.erase(found);
    return value;
}
std::string required(Fields &fields, const std::string &key, std::size_t maximum = 255) {
    auto value = take(fields, key);
    if (value.empty() || value.size() > maximum || value.find_first_of("\r\n\0", 0, 3) != std::string::npos) {
        throw std::runtime_error("必填配置为空或长度无效：" + key);
    }
    return value;
}
unsigned integer(Fields &fields, const std::string &key, unsigned minimum, unsigned maximum, unsigned fallback = 0) {
    auto value = take(fields, key, fallback ? std::to_string(fallback) : "");
    unsigned result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || result < minimum || result > maximum) {
        throw std::runtime_error("整数配置范围无效：" + key);
    }
    return result;
}
std::filesystem::path resolve(const std::filesystem::path &root, const std::string &value) {
    // C++20显式UTF-8路径，兼容Windows中文目录和GCC 15，避免已弃用的u8path。
    const auto path = std::filesystem::path(std::u8string(value.begin(), value.end()));
    return std::filesystem::absolute(path.is_absolute() ? path : root / path).lexically_normal();
}
ConnectionConfig connection(Fields &fields, const std::string &section, const std::filesystem::path &root,
                            bool trading) {
    const auto prefix = section + '.';
    ConnectionConfig result;
    const auto provider = required(fields, prefix + "provider");
    if (provider != "ctp" && provider != "yd") {
        throw std::runtime_error("provider只支持ctp或yd：" + section);
    }
    result.provider = provider == "ctp" ? Provider::Ctp : Provider::Yd;
    result.library = resolve(root, required(fields, prefix + "library", 2048));
    result.endpoint = required(fields, prefix + "endpoint");
    result.user = required(fields, prefix + "user", 15);
    result.password = required(fields, prefix + "password", 40);
    if (result.provider == Provider::Ctp) {
        const auto colon = result.endpoint.rfind(':');
        unsigned port{};
        const auto port_text =
            colon == std::string::npos ? std::string_view{""} : std::string_view(result.endpoint).substr(colon + 1);
        const auto parsed = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
        if (!result.endpoint.starts_with("tcp://") || colon == std::string::npos || colon <= 6 ||
            result.endpoint.find_first_of(" \t@") != std::string::npos || parsed.ec != std::errc{} ||
            parsed.ptr != port_text.data() + port_text.size() || port == 0 || port > 65535) {
            throw std::runtime_error("CTP端点必须是tcp://主机:有效端口：" + section);
        }
        result.broker = required(fields, prefix + "broker", 10);
        if (trading) {
            result.investor = required(fields, prefix + "investor", 12);
            result.app_id = required(fields, prefix + "app_id", 32);
            result.auth_code = required(fields, prefix + "auth_code", 16);
        }
    } else {
        result.port = integer(fields, prefix + "port", 1, 65535);
        result.investor = required(fields, prefix + "investor", 32);
        result.app_id = required(fields, prefix + "app_id", 64);
        result.auth_code = required(fields, prefix + "auth_code", 256);
        // SDK使用逐行配置，主机字段禁止配置注入及带凭据URL。
        if (result.endpoint.find_first_of("= /\\\t@") != std::string::npos) {
            throw std::runtime_error("易达endpoint应为主机名或IP：" + section);
        }
    }
    return result;
}
// 解析全部已声明通道，再校验两个选择器的角色；不因当前未选中就忽略拼错字段。
void select_connections(Fields &fields, const std::filesystem::path &root, RuntimeConfig &result,
                        const std::string &market_name, const std::string &execution_name) {
    std::set<std::string> profile_names;
    for (const auto &[key, value] : fields) {
        (void)value;
        if (key.starts_with("channel.")) {
            const auto end = key.find('.', 8);
            if (end == std::string::npos || end == 8) {
                throw std::runtime_error("通道配置节名无效");
            }
            profile_names.insert(key.substr(8, end - 8));
        }
    }
    bool market_found = false, execution_found = false;
    for (const auto &profile : profile_names) {
        const auto section = "channel." + profile;
        const auto role = required(fields, section + ".role");
        if (role != "market" && role != "execution" && role != "both") {
            throw std::runtime_error("通道role无效");
        }
        auto configured = connection(fields, section, root, role != "market");
        if (configured.provider == Provider::Ctp && role == "both") {
            throw std::runtime_error("CTP行情和交易使用不同SDK库，须分开定义通道");
        }
        if (profile == market_name) {
            if (role == "execution") {
                throw std::runtime_error("行情选择了仅交易通道");
            }
            result.market = configured;
            market_found = true;
        }
        if (profile == execution_name) {
            if (role == "market") {
                throw std::runtime_error("交易选择了仅行情通道");
            }
            result.execution = configured;
            execution_found = true;
        }
    }
    if (!market_found || !execution_found) {
        throw std::runtime_error("选择的行情或交易通道未定义");
    }
}
// 整数价格单位在启动时确定，两个柜台共用同一套编号和尺度。
void read_instruments(Fields &fields, unsigned count, RuntimeConfig &result) {
    std::set<std::string> symbols;
    for (unsigned index = 1; index <= count; ++index) {
        const auto prefix = "instrument." + std::to_string(index) + '.';
        InstrumentConfig item;
        item.spec.instrument = index;
        item.symbol = required(fields, prefix + "symbol", 30);
        item.exchange = required(fields, prefix + "exchange", 8);
        item.spec.price_scale = integer(fields, prefix + "price_scale", 1, 1000000);
        item.spec.tick_size = integer(fields, prefix + "tick_size", 1, static_cast<unsigned>(max_price));
        item.spec.multiplier = integer(fields, prefix + "multiplier", 1, 1000000);
        item.spec.quantity_step = 1;
        if (!symbols.insert(item.symbol).second) {
            throw std::runtime_error("合约重复");
        }
        if (result.market.provider == Provider::Ctp && item.exchange != "CFFEX") {
            throw std::runtime_error("当前CTP行情日期转换仅支持CFFEX合约");
        }
        result.instruments.push_back(item);
    }
}
// 只解析历史市场所需字段；真实柜台配置不能混入，禁止读文件失败后回退实盘。
void historical_config(Fields &fields, const std::filesystem::path &root, RuntimeConfig &result) {
    if (required(fields, "runtime.market_channel") != "historical" ||
        required(fields, "runtime.execution_channel") != "simulated")
        throw std::runtime_error("历史市场必须显式选择historical行情与simulated交易");
    const auto flag = [&](const char *key, const char *fallback) {
        const auto value = take(fields, key, fallback);
        if (value != "true" && value != "false")
            throw std::invalid_argument(std::string(key) + "须为true或false");
        return value == "true";
    };
    result.replay_wall_timeout_seconds = integer(fields, "replay.wall_timeout_seconds", 1, 86400, 900);
    HistoricalRunConfig config;
    config.terminal_enabled = flag("replay.terminal_enabled", "false");
    config.start_paused = flag("replay.start_paused", "false");
    config.pause_on_order = flag("replay.pause_on_order", "false");
    if (config.pause_on_order)
        throw std::runtime_error("首批报单断点已移除，请将replay.pause_on_order设为false");
    config.data_root = resolve(root, required(fields, "replay.data_root", 2048));
    config.output = resolve(root, required(fields, "replay.output", 2048));
    config.from = integer(fields, "replay.from", 20000101, 20991231);
    config.through = integer(fields, "replay.through", 20000101, 20991231);
    config.latency_ns = static_cast<MonoNs>(integer(fields, "simulation.latency_us", 1, 5000000, 500)) * 1000;
    const auto weight = take(fields, "simulation.loss_weight", "1");
    const auto shared = take(fields, "simulation.shared_fraction", "0.5");
    const auto real = [](const std::string &value, double maximum) {
        std::size_t used{};
        auto number = std::stod(value, &used);
        if (used != value.size() || !std::isfinite(number) || number < 0 || number > maximum)
            throw std::runtime_error("模拟概率参数无效");
        return number;
    };
    config.replay_speed = real(take(fields, "replay.speed", "600"), 100000);
    config.probability.loss_weight = real(weight, 100);
    config.probability.shared_fraction = real(shared, 1);
    config.probability.seed = integer(fields, "simulation.seed", 0, 4294967295U, 20261201);
    config.probability.max_gap_ns =
        static_cast<MonoNs>(integer(fields, "simulation.max_gap_ms", 1, 5000, 1000)) * 1000000;
    config.retained_percent = integer(fields, "simulation.depth_retained_percent", 1, 100, 100);
    config.strategy = StrategyConfig::read(resolve(root, required(fields, "strategy.config", 2048)));
    config.capital = CapitalPolicy::read(resolve(root, required(fields, "account.config", 2048)));
    config.probability.depth_limit = config.strategy.quote_depth;
    const auto universe = take(fields, "replay.universe");
    if (!universe.empty())
        config.universe = BacktestUniverse::read(resolve(root, universe));
    const auto filter = take(fields, "strategy.entry_filter");
    if (!filter.empty())
        config.entry_filter = resolve(root, filter);
    const auto exit = take(fields, "strategy.exit_mode", "spread-only");
    if (exit != "spread-only" && exit != "scheduled")
        throw std::runtime_error("退出模式无效");
    config.scheduled_exit_enabled = exit == "scheduled";
    if (config.from > config.through || config.through >= config.universe.expiry)
        throw std::runtime_error("回放日期或到期范围无效");
    result.market.provider = Provider::Historical;
    result.execution.provider = Provider::Simulated;
    result.historical = std::move(config);
}
} // namespace
const char *name(Provider provider) {
    switch (provider) {
    case Provider::Ctp:
        return "ctp";
    case Provider::Yd:
        return "yd";
    case Provider::Historical:
        return "historical";
    case Provider::Simulated:
        return "simulated";
    }
    throw std::logic_error("未知通道类型");
}
const char *name(RunMode mode) {
    switch (mode) {
    case RunMode::Historical:
        return "historical";
    case RunMode::Observe:
        return "observe";
    case RunMode::PublicExecution:
        return "yd_test_execution";
    case RunMode::PublicStrategy:
        return "yd_test_strategy";
    }
    throw std::logic_error("未知模式");
}
RuntimeConfig read_config(const std::filesystem::path &path) {
    auto fields = parse(path);
    const auto root = std::filesystem::absolute(path).parent_path();
    RuntimeConfig result;
    const auto mode = required(fields, "runtime.mode");
    if (mode == "historical")
        result.mode = RunMode::Historical;
    else if (mode == "observe")
        result.mode = RunMode::Observe;
    else if (mode == "yd_test_execution")
        result.mode = RunMode::PublicExecution;
    else if (mode == "yd_test_strategy")
        result.mode = RunMode::PublicStrategy;
    else
        throw std::runtime_error("运行模式无效；自动发单仅开放显式易达公共测试模式");
    result.state_directory = resolve(root, required(fields, "runtime.state_directory", 2048));
    result.startup_timeout_seconds = integer(fields, "runtime.startup_timeout_seconds", 1, 120, 40);
    result.observation_seconds = integer(fields, "runtime.observation_seconds", 1, 3600, 15);
    const auto management = take(fields, "management.enabled", "false");
    if (management != "true" && management != "false")
        throw std::invalid_argument("management.enabled须为true或false");
    result.management_enabled = management == "true";
    const auto terminal_directory = take(fields, "management.terminal_directory");
    if (!terminal_directory.empty()) {
        if (!result.management_enabled || result.mode != RunMode::PublicExecution)
            throw std::invalid_argument("终端测试桥仅开放已启用管理的公共执行模式");
        result.terminal_directory = resolve(root, terminal_directory);
    }
    const auto terminal_control = take(fields, "trading.terminal_control", "false");
    if (terminal_control != "true" && terminal_control != "false")
        throw std::invalid_argument("trading.terminal_control须为true或false");
    result.terminal_control = terminal_control == "true";
    if (result.terminal_control && (result.terminal_directory.empty() || result.mode != RunMode::PublicExecution))
        throw std::invalid_argument("人工分阶段测试必须启用公共执行终端桥");
    if (result.management_enabled && result.mode == RunMode::Observe)
        throw std::invalid_argument("观察模式没有交易控制对象，请关闭management.enabled");
    if (result.management_enabled && result.mode == RunMode::Historical)
        throw std::invalid_argument("历史运行使用任务停止，不能混入真实策略控制目录");
    if (result.mode == RunMode::Historical) {
        historical_config(fields, root, result);
        if (!fields.empty())
            throw std::runtime_error("历史模式存在未知配置键：" + fields.begin()->first);
        return result;
    }
    const auto strategy_file = take(fields, "strategy.config");
    if (!strategy_file.empty())
        result.strategy = StrategyConfig::read(resolve(root, strategy_file));
    result.account_id = integer(fields, "runtime.account_id", 1, 1000000, 1);
    const auto count = integer(fields, "runtime.instrument_count", 1, 64);
    const auto market_name = required(fields, "runtime.market_channel", 64);
    const auto execution_name = required(fields, "runtime.execution_channel", 64);
    select_connections(fields, root, result, market_name, execution_name);
    read_instruments(fields, count, result);
    if (result.mode != RunMode::Observe) {
        const auto &c = result.execution;
        if (result.market != c || c.provider != Provider::Yd || c.endpoint != "118.190.175.212" || (c.port != 41600 && c.port != 40600) ||
            c.user != "001" || c.investor != "001")
            throw std::runtime_error("自动测试仅允许固定公共易达环境同一行情交易会话");
        // 中金所公共环境只允许股指期货单手执行验收；不扩大到私人端点。
        const auto &first = result.instruments[0];
        const bool index_future = first.symbol.size() == 6 &&
            (first.symbol.substr(0, 2) == "IM" || first.symbol.substr(0, 2) == "IF" ||
             first.symbol.substr(0, 2) == "IH") && first.symbol.find_first_not_of("0123456789", 2) == std::string::npos;
        const bool public_instrument = c.port == 41600 ?
            (first.symbol == "cu2701" && first.exchange == "SHFE") :
            (index_future && first.exchange == "CFFEX" && first.spec.price_scale == 10 &&
             first.spec.tick_size == 2 && first.spec.multiplier == (first.symbol.substr(0, 2) == "IM" ? 200 : 300));
        if (c.port == 40600) {
            for (const auto &instrument : result.instruments) {
                if (instrument.exchange != "CFFEX")
                    throw std::runtime_error("中金所公共环境不能配置其他交易所合约");
            }
        }
        if ((result.mode == RunMode::PublicExecution && (count != 1 || !public_instrument)) ||
            (result.mode == RunMode::PublicStrategy && count != 3))
            throw std::runtime_error("自动测试合约数量或作用域错误");
        result.min_available = integer(fields, "trading.min_available_yuan", 1, 1000000000, 1000);
        result.trading_seconds = integer(fields, "trading.max_seconds", 5, 120, 60);
        if (result.mode == RunMode::PublicStrategy && result.strategy) {
            if (result.strategy->quote_depth != 1)
                throw std::runtime_error("易达公共一档测试不能使用多档策略配置");
        }
        if (result.mode == RunMode::PublicStrategy && !result.strategy) {
            result.open_threshold =
                integer(fields, "trading.open_threshold_units", 1, static_cast<unsigned>(max_price));
            const auto value = required(fields, "trading.exit_threshold_units");
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result.exit_threshold);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
                result.exit_threshold < -max_price || result.exit_threshold > max_price)
                throw std::runtime_error("平仓阈值无效");
        }
    }
    if (!fields.empty()) {
        throw std::runtime_error("未知或不适用配置键：" + fields.begin()->first);
    }
    return result;
}
} // namespace option_arb::runtime
