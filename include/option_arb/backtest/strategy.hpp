#pragma once
#include "option_arb/domain/pricing.hpp"
#include "option_arb/application/strategy_config.hpp"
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
    // 非连续录制清单只读取真实合约；ID保留100点网格的空洞，不补造行情。
    std::vector<int> strikes;
    static BacktestUniverse read(const std::filesystem::path& path);
    std::vector<std::string> symbols() const;
    InstrumentId instrument_id(std::size_t index) const;
};

// 历史调用兼容名；文件和价格单位契约由应用层统一定义。
using BacktestStrategyPolicy = StrategyConfig;
}
