#pragma once

#include <iosfwd>

namespace option_arb {

// 输入解析、格式化和文件IO属于离线驱动，不进入未来的交易热路径。
void replay(std::istream& input, std::ostream& output);

}
