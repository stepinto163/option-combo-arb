#include "option_arb/runtime/log.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
namespace option_arb::runtime {
AsyncLog::AsyncLog(const std::filesystem::path &path) {
    std::filesystem::create_directories(path.parent_path());
    output_.open(path, std::ios::out | std::ios::app);
    if (!output_) {
        throw std::runtime_error("启动日志文件无法打开");
    }
    worker_ = std::thread([this] { run(); });
}
AsyncLog::~AsyncLog() {
    stopping_ = true;
    if (worker_.joinable()) {
        worker_.join();
    }
}
void AsyncLog::write(std::string_view text) {
    if (stopping_ || failed_ || text.size() >= Line{}.text.size()) {
        throw std::runtime_error("启动日志输出失败或行超长");
    }
    Line line;
    std::copy(text.begin(), text.end(), line.text.begin());
    if (!queue_.push(line)) {
        throw std::runtime_error("启动日志队列已满");
    }
}
void AsyncLog::run() {
    while (!stopping_ || !queue_.empty()) {
        if (auto line = queue_.pop()) {
            std::cout << line->text.data() << std::endl;
            output_ << line->text.data() << std::endl;
            if (!std::cout || !output_) {
                failed_ = true;
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
}
void AsyncLog::finish() {
    stopping_ = true;
    if (worker_.joinable()) {
        worker_.join();
    }
    if (failed_ || queue_.dropped()) {
        throw std::runtime_error("启动日志未完整写出");
    }
}
} // namespace option_arb::runtime
