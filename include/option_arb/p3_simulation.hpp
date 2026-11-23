#pragma once
#include "option_arb/portfolio.hpp"
#include <iosfwd>
#include "option_arb/trader_report.hpp"

namespace option_arb {

// 编译进离线驱动的人工场景配置，绝不作为生产默认配置。
struct P3SyntheticProfile {
    PortfolioPolicy policy;
    std::array<CandidateConfig, 10> candidates;
};
P3SyntheticProfile synthetic_p3_v1();
void simulate_portfolio(std::istream& input, std::ostream& output, ReportMode mode = ReportMode::Trace);

}
