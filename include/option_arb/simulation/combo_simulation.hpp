#pragma once
#include <iosfwd>
#include "option_arb/reporting/trader_report.hpp"

namespace option_arb {
void simulate(std::istream& input, std::ostream& output, ReportMode mode = ReportMode::Trace);
}
