#pragma once
#include "option_arb/pricing.hpp"
#include <filesystem>
#include <string>
#include <vector>

namespace option_arb {

// 离线录制合约范围；旧调用保留IM2606口径，新数据必须显式提供到期日。
struct BacktestUniverse {
    std::string future_symbol{"IM2606"};
    std::string option_month{"MO2606"};
    int first_strike{7600};
    int last_strike{9500};
    std::uint32_t expiry{20260622};
    bool allow_empty_options{};
    static BacktestUniverse read(const std::filesystem::path& path);
    std::vector<std::string> symbols() const;
};

// 离线策略参数。内部价格单位为0.1点；配置文件使用指数点，读取时精确校验。
struct BacktestStrategyPolicy {
    std::size_t quote_depth{1};
    PriceUnits open_threshold{50};
    PriceUnits repair_threshold{30};
    std::array<PriceUnits, 4> exit_thresholds{-5, -10, -15, -20};
    static BacktestStrategyPolicy read(const std::filesystem::path& path);
};

}
