#pragma once
#include "option_arb/domain/types.hpp"
#include <cmath>
#include <string_view>

namespace option_arb::adapter {
inline std::optional<PriceUnits> price_units(double price, std::uint32_t scale) {
    const auto scaled = price * scale;
    if (!scale || !std::isfinite(scaled) || scaled <= 0 || scaled > max_price ||
        std::abs(scaled - std::round(scaled)) > 1e-5) {
        return std::nullopt;
    }
    return static_cast<PriceUnits>(std::llround(scaled));
}
inline std::uint32_t exchange_id(std::string_view exchange) {
    if (exchange == "CFFEX")
        return 1;
    if (exchange == "SHFE")
        return 2;
    if (exchange == "INE")
        return 3;
    if (exchange == "DCE")
        return 4;
    if (exchange == "CZCE")
        return 5;
    if (exchange == "GFEX")
        return 6;
    return 0;
}
} // namespace option_arb::adapter
