#pragma once
#include "option_arb/domain/pricing.hpp"
#include <string_view>

namespace option_arb {
enum class ProductFamilyId { IF_IO, IH_HO, IM_MO };
struct ProductFamily {
    ProductFamilyId id;
    std::string_view future_product;
    std::string_view option_product;
    std::string_view exchange;
    std::uint32_t future_multiplier;
    std::uint32_t option_multiplier;
};
const ProductFamily &product_family(ProductFamilyId id);
ProductFamilyId product_family(std::string_view future, std::string_view option);
// 合约目录由适配器提供；字符串仅用于启动校验，不进入逐tick计算。
struct ListedContract {
    Contract contract;
    std::string_view product;
    std::string_view exchange;
};
ComboSpec make_combo(ProductFamilyId family, const std::array<ListedContract, leg_count> &contracts,
                     std::uint32_t trading_day, std::uint64_t clock_epoch, Quantity units = 1);
} // namespace option_arb
