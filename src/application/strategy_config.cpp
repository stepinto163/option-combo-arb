#include "option_arb/application/strategy_config.hpp"
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
namespace option_arb {
namespace {
std::string trim(const std::string &text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    return first == std::string::npos ? "" : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}
// 配置不能靠截断小数或忽略尾部文字“成功”读取。
PriceUnits points(const std::string &text) {
    std::size_t used = 0;
    const double value = std::stod(text, &used) * 10;
    if (used != text.size() || !std::isfinite(value) || std::abs(value) > max_price ||
        std::abs(value - std::round(value)) > 1e-8) {
        throw std::invalid_argument("策略价格必须是0.1点的整数倍且在有效范围内");
    }
    return static_cast<PriceUnits>(std::llround(value));
}
} // namespace

StrategyConfig StrategyConfig::read(const std::filesystem::path &path) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("无法打开策略配置");
    }
    StrategyConfig policy;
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
PriceUnits StrategyConfig::scale(PriceUnits tenths, std::uint32_t price_scale) {
    if (!price_scale || std::abs(tenths) > max_price || (tenths * price_scale) % 10)
        throw std::invalid_argument("策略阈值无法精确换算为通道价格单位");
    const auto result = tenths * price_scale / 10;
    if (std::abs(result) > max_price)
        throw std::invalid_argument("策略阈值换算溢出");
    return result;
}
} // namespace option_arb
