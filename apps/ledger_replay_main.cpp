#include "option_arb/simulation/ledger_replay.hpp"
#include "option_arb/reporting/scenario_description.hpp"
#include <exception>
#include <fstream>
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    const auto usage = "用法: option_arb_replay [--report|--trace] <账本事件文件>\n默认在账本轨迹前显示测试目的；--trace只显示原始轨迹。\n";
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    bool description = true;
    const char* path = argc == 2 ? argv[1] : nullptr;
    if (argc == 3) {
        const std::string_view option(argv[1]);
        if (option == "--trace" || option == "--report") {
            description = option == "--report";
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
            std::cerr << "无法打开事件文件\n";
            return 2;
        }
        if (description) {
            option_arb::print_scenario_description(input, std::cout);
        }
        option_arb::replay(input, std::cout);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
