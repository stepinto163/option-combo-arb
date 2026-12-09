#include "option_arb/backtest_strategy.hpp"
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>

namespace option_arb {
namespace {
std::string trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    return first == std::string::npos ? "" : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// 配置不能靠截断小数或忽略尾部文字“成功”读取。
PriceUnits points(const std::string& text) {
    std::size_t used = 0;
    const double value = std::stod(text, &used) * 10;
    if (used != text.size() || !std::isfinite(value) || std::abs(value) > max_price ||
        std::abs(value - std::round(value)) > 1e-8) {
        throw std::invalid_argument("策略价格必须是0.1点的整数倍且在有效范围内");
    }
    return static_cast<PriceUnits>(std::llround(value));
}
}

// 只接受已知且唯一的键；漏拼键名应立即失败，不能静默使用缺省策略。
BacktestUniverse BacktestUniverse::read(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) { throw std::runtime_error("无法打开回测合约配置"); }
    BacktestUniverse result;
    std::set<std::string> seen;
    std::string line;
    while (std::getline(input, line)) {
        line = trim(line.substr(0, line.find('#')));
        if (line.empty()) { continue; }
        const auto separator = line.find('=');
        const auto key = trim(line.substr(0, separator));
        if (separator == std::string::npos || !seen.insert(key).second) {
            throw std::invalid_argument("合约配置缺等号或键重复");
        }
        const auto value = trim(line.substr(separator + 1));
        if (key == "future_symbol") { result.future_symbol = value; }
        else if (key == "option_month") { result.option_month = value; }
        else {
            if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos) {
                throw std::invalid_argument("合约行权价和到期日必须为正整数");
            }
            const auto number = std::stoul(value);
            if (number > 20991231) { throw std::invalid_argument("合约配置数值越界"); }
            if (key == "first_strike") { result.first_strike = static_cast<int>(number); }
            else if (key == "last_strike") { result.last_strike = static_cast<int>(number); }
            else if (key == "expiry") { result.expiry = static_cast<std::uint32_t>(number); }
            else { throw std::invalid_argument("未知合约配置项"); }
        }
    }
    if (input.bad() || seen.size() != 5 || result.future_symbol.size() != 6 ||
        !result.future_symbol.starts_with("IM") || result.future_symbol.substr(2).find_first_not_of("0123456789") != std::string::npos ||
        result.option_month != "MO" + result.future_symbol.substr(2) || result.first_strike <= 0 ||
        result.first_strike % 100 || result.last_strike % 100 || result.last_strike < result.first_strike + 400 ||
        result.last_strike > 100000 || result.expiry < 20000101 ||
        result.expiry / 100 != 200000U + static_cast<unsigned>(std::stoul(result.future_symbol.substr(2)))) {
        throw std::invalid_argument("合约配置必须为同月份IM/MO、连续100点行权价及有效到期月份");
    }
    result.allow_empty_options = true;
    return result;
}

std::vector<std::string> BacktestUniverse::symbols() const {
    std::vector<std::string> result{future_symbol};
    for (int strike = first_strike; strike <= last_strike; strike += 100) {
        result.push_back(option_month + "-C-" + std::to_string(strike));
        result.push_back(option_month + "-P-" + std::to_string(strike));
    }
    return result;
}

BacktestStrategyPolicy BacktestStrategyPolicy::read(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("无法打开策略配置");
    }
    BacktestStrategyPolicy policy;
    std::set<std::string> seen;
    std::string line;
    while (std::getline(input, line)) {
        line = trim(line.substr(0, line.find('#')));
        if (line.empty()) {
            continue;
        }
        const auto separator = line.find('=');
        const auto key = trim(line.substr(0, separator));
        if (separator == std::string::npos || !seen.insert(key).second) {
            throw std::invalid_argument("策略配置缺少等号或存在重复键: " + key);
        }
        const auto value = points(trim(line.substr(separator + 1)));
        if (key == "quote_depth") {
            if (value < 10 || value > 50 || value % 10 != 0) {
                throw std::invalid_argument("quote_depth必须是1到5的整数");
            }
            policy.quote_depth = static_cast<std::size_t>(value / 10);
        } else if (key == "open_threshold_points") {
            policy.open_threshold = value;
        } else if (key == "repair_threshold_points") {
            policy.repair_threshold = value;
        } else if (key == "exit_threshold_points") {
            policy.exit_thresholds[0] = value;
        } else if (key == "exit_1030_points") {
            policy.exit_thresholds[1] = value;
        } else if (key == "exit_1330_points") {
            policy.exit_thresholds[2] = value;
        } else if (key == "exit_1430_points") {
            policy.exit_thresholds[3] = value;
        } else {
            throw std::invalid_argument("未知策略配置项: " + key);
        }
    }
    if (input.bad() || seen.size() != 7 || policy.open_threshold < 0 || policy.repair_threshold < 0) {
        throw std::invalid_argument("策略配置必须完整提供7项有效参数");
    }
    return policy;
}
}
