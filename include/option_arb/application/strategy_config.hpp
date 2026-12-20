#pragma once
#include "option_arb/domain/pricing.hpp"
#include <filesystem>
namespace option_arb {
// 配置使用指数点，内部保存0.1点；接入不同价格尺度时必须精确转换。
struct StrategyConfig {
    std::size_t quote_depth{1};
    PriceUnits open_threshold{50};
    PriceUnits repair_threshold{30};
    std::array<PriceUnits, 4> exit_thresholds{-5, -10, -15, -20};
    static StrategyConfig read(const std::filesystem::path &path);
    static PriceUnits scale(PriceUnits tenths, std::uint32_t price_scale);
};
} // namespace option_arb
