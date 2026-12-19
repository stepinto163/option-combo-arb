#include "option_arb/domain/product_family.hpp"
#include <numeric>
#include <stdexcept>

namespace option_arb {
namespace {
constexpr std::array families{ProductFamily{ProductFamilyId::IF_IO, "IF", "IO", "CFFEX", 300, 100},
                              ProductFamily{ProductFamilyId::IH_HO, "IH", "HO", "CFFEX", 300, 100},
                              ProductFamily{ProductFamilyId::IM_MO, "IM", "MO", "CFFEX", 200, 100}};
}
const ProductFamily &product_family(ProductFamilyId id) {
    for (const auto &family : families) {
        if (family.id == id) {
            return family;
        }
    }
    throw std::invalid_argument("未知品种族");
}
ProductFamilyId product_family(std::string_view future, std::string_view option) {
    for (const auto &family : families) {
        if (family.future_product == future && family.option_product == option) {
            return family.id;
        }
    }
    throw std::invalid_argument("期货与期权不属于同一支持的品种族");
}
ComboSpec make_combo(ProductFamilyId id, const std::array<ListedContract, leg_count> &listed, std::uint32_t day,
                     std::uint64_t epoch, Quantity units) {
    const auto &family = product_family(id);
    const auto divisor = std::gcd(family.future_multiplier, family.option_multiplier);
    const auto future_lots = family.option_multiplier / divisor;
    const auto option_lots = family.future_multiplier / divisor;
    // 沿用核心每腿最多10手的容量契约，先检查再乘，避免数量溢出。
    if (units < 1 || units > 10 / option_lots || units > 10 / future_lots) {
        throw std::invalid_argument("组合份数超出核心容量");
    }
    ComboSpec result{};
    result.target = {units * future_lots, units * option_lots, units * option_lots};
    result.trading_day = day;
    result.clock_epoch = epoch;
    for (std::size_t leg = 0; leg < leg_count; ++leg) {
        const auto &item = listed[leg];
        if (item.exchange != family.exchange ||
            item.product != (leg == 0 ? family.future_product : family.option_product) ||
            item.contract.spec.multiplier != (leg == 0 ? family.future_multiplier : family.option_multiplier)) {
            throw std::invalid_argument("挂牌产品、交易所或乘数与品种族不一致");
        }
        result.contracts[leg] = item.contract;
    }
    // 复用核心校验月份、行权价、标的、价格尺度、合约身份和数量配比。
    const QuotePolicy validation{1, 1, 1, max_price};
    (void)QuoteCalculator(result, validation);
    return result;
}
} // namespace option_arb
