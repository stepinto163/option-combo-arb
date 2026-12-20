#pragma once
#include "option_arb/infrastructure/gateway.hpp"
#include <atomic>
#include <filesystem>
#include <fstream>
#include <string_view>
namespace option_arb::runtime {
// 控制台与文件由专用线程输出；满队列显式失败，绝不回退到行情线程同步I/O。
class AsyncLog final {
  public:
    explicit AsyncLog(const std::filesystem::path &path);
    ~AsyncLog();
    void write(std::string_view text);
    void finish();

  private:
    struct Line {
        std::array<char, 1024> text{};
    };
    void run();
    CallbackQueue<Line, 256> queue_;
    std::ofstream output_;
    std::thread worker_;
    std::atomic<bool> stopping_{}, failed_{};
};
} // namespace option_arb::runtime
