#pragma once

#include "option_arb/domain/pricing.hpp"
#include <iosfwd>

namespace option_arb {

// 观察器没有TradingPort，不能发单或生成虚假成交/持仓。价差观察不替代策略可执行性检查。
class PriceMonitor final {
public:
    PriceMonitor(std::array<InstrumentSpec, 3> instruments, PriceUnits strike, std::uint32_t day);
    Result accept(const Book& book);
    void invalidate(InstrumentId instrument);
    void print(std::ostream& output, MonoNs now) const;
private:
    std::array<InstrumentSpec, 3> instruments_;
    PriceUnits strike_;
    std::uint32_t day_;
    Quantity option_quantity_;
    std::array<std::optional<Book>, 3> books_{};
    std::array<bool, 3> invalid_{};
    std::uint64_t updates_{};
};

}
