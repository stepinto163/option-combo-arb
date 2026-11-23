#pragma once

#include <iosfwd>

namespace option_arb {
// 读取场景开头的展示元数据并恢复输入位置，不影响回放事件。
void print_scenario_description(std::istream& input, std::ostream& output);
}
