#pragma once
#include "option_arb/application/portfolio.hpp"
#include <iosfwd>
#include "option_arb/reporting/trader_report.hpp"

namespace option_arb {

// 编译进离线驱动的人工场景配置，绝不作为生产默认配置。
struct PortfolioSimulationProfile {
    PortfolioPolicy policy;
    std::array<CandidateConfig, 10> candidates;
};
PortfolioSimulationProfile synthetic_portfolio_v1();
void simulate_portfolio(std::istream& input, std::ostream& output, ReportMode mode = ReportMode::Trace);

}
