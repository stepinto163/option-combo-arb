#include "option_arb/simulation/combo_simulation.hpp"
#include "option_arb/reporting/scenario_description.hpp"
#include <exception>
#include <fstream>
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    const auto usage = "用法: option_arb_sim [--report|--trace] <组合仿真事件文件>\n默认显示交易员报告；--trace保留原始调试轨迹。\n";
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    auto mode = option_arb::ReportMode::Trader;
    const char* path = argc == 2 ? argv[1] : nullptr;
    if (argc == 3) {
        const std::string_view option(argv[1]);
        if (option == "--trace" || option == "--report") {
            mode = option == "--trace" ? option_arb::ReportMode::Trace : option_arb::ReportMode::Trader;
            path = argv[2];
        }
    }
    if (path == nullptr || std::string_view(path).starts_with("--")) {
        std::cerr << usage;
        return 2;
    }
    try {
        std::ifstream input(path);
        if (!input) {
            std::cerr << "无法打开仿真文件\n";
            return 2;
        }
        if (mode == option_arb::ReportMode::Trader) {
            option_arb::print_scenario_description(input, std::cout);
        }
        option_arb::simulate(input, std::cout, mode);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
