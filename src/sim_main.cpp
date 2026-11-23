#include "option_arb/simulation.hpp"
#include <exception>
#include <fstream>
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "用法: option_arb_sim <P1仿真事件文件>\n";
        return 2;
    }
    try {
        std::ifstream input(argv[1]);
        if (!input) {
            std::cerr << "无法打开仿真文件\n";
            return 2;
        }
        option_arb::simulate(input, std::cout);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
