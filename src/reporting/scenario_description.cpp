#include "option_arb/reporting/scenario_description.hpp"
#include <array>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace option_arb {
void print_scenario_description(std::istream& input, std::ostream& output) {
    const auto position = input.tellg();
    if (position == std::istream::pos_type(-1)) {
        throw std::runtime_error("无法保存场景文件读取位置");
    }
    constexpr std::array<std::string_view, 4> keys{"TEST: ", "WHY: ", "USE_CASE: ", "EXPECTED: "};
    std::array<std::string, 4> values;
    std::string line;
    // 第一行是既有版本头；其后的注释保存用户可读说明。
    std::getline(input, line);
    while (std::getline(input, line)) {
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos) {
            continue;
        }
        if (line[first] != '#') {
            break;
        }
        const auto start = line.find_first_not_of(" \t", first + 1);
        if (start == std::string::npos) {
            continue;
        }
        const auto field = std::string_view(line).substr(start);
        for (std::size_t index = 0; index < keys.size(); ++index) {
            if (field.starts_with(keys[index])) {
                values[index] = field.substr(keys[index].size());
                if (!values[index].empty() && values[index].back() == '\r') {
                    values[index].pop_back();
                }
            }
        }
    }
    const bool read_failed = input.bad();
    input.clear();
    input.seekg(position);
    if (read_failed || !input) {
        throw std::runtime_error("场景说明读取失败或无法恢复回放位置");
    }
    output << "============================================================\n"
           << "TEST CASE: " << (values[0].empty() ? "Custom scenario" : values[0]) << '\n'
           << "Why needed: " << (values[1].empty() ? "Not specified in this scenario." : values[1]) << '\n'
           << "Trading situation: " << (values[2].empty() ? "Not specified in this scenario." : values[2]) << '\n'
           << "Expected: " << (values[3].empty() ? "Not specified; inspect the scenario assertions." : values[3]) << '\n'
           << "OFFLINE SIMULATION | Expected describes the test goal, not a passed result.\n"
           << "Actual events and results follow below.\n"
           << "============================================================\n\n";
}
}
