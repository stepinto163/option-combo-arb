#include "option_arb/runtime/management.hpp"
#include "option_arb/runtime/session.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif
namespace option_arb::runtime {
namespace {
// 先完整写入再替换，HTTP读取者不会看到半个JSON。
void atomic_write(const std::filesystem::path &path, const std::string &text) {
    auto temporary = path;
    temporary += ".tmp";
    {
        std::ofstream output(temporary, std::ios::binary);
        output << text;
        output.close();
        if (!output)
            throw std::runtime_error("管理状态写入失败");
    }
#ifdef _WIN32
    if (!MoveFileExW(std::filesystem::path(temporary).c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        throw std::runtime_error("管理状态发布失败");
#else
    std::filesystem::rename(temporary, path);
#endif
}
const char *result_name(ControlResult value) {
    switch (value) {
    case ControlResult::Executing:
        return "executing";
    case ControlResult::Completed:
        return "completed";
    case ControlResult::Rejected:
        return "rejected";
    case ControlResult::Failed:
        return "failed";
    }
    return "unknown";
}
const char *message_name(ControlMessage value) {
    switch (value) {
    case ControlMessage::Paused:
        return "策略已暂停：观察模式；行情与回报继续，自动报撤单停止";
    case ControlMessage::Resumed:
        return "策略已继续，仍受风险门禁约束";
    case ControlMessage::OrdersTerminal:
        return "目标在途委托均已终态，可能包含成交；不表示仓位归零";
    case ControlMessage::FlatVerified:
        return "持仓及在途已通过独立对账归零";
    case ControlMessage::NotReady:
        return "策略或对账未就绪";
    case ControlMessage::StaleCycle:
        return "策略组合周期已变化，拒绝旧命令";
    case ControlMessage::Busy:
        return "已有管理操作执行中或队列容量不足";
    case ControlMessage::Stopping:
        return "策略正在退出，不能继续策略";
    case ControlMessage::Expired:
        return "命令已过期或实例不匹配";
    case ControlMessage::Fault:
        return "策略进入故障状态，操作未完成";
    default:
        return "核心已受理，等待订单回报及必要对账";
    }
}
} // namespace
ManagementBridge::ManagementBridge(std::filesystem::path directory, std::uint64_t epoch, std::string mode)
    : directory_(std::move(directory)), epoch_(epoch), mode_(std::move(mode)) {
    std::filesystem::create_directories(directory_ / "inbox");
    std::filesystem::create_directories(directory_ / "replies");
    worker_ = std::thread([this] { run(); });
}
ManagementBridge::ManagementBridge(std::filesystem::path directory, std::uint64_t epoch, std::string mode,
                                   const RuntimeConfig &config)
    : terminal_directory_(config.terminal_directory), instruments_(config.instruments),
      directory_(std::move(directory)), epoch_(epoch), mode_(std::move(mode)) {
    std::filesystem::create_directories(directory_ / "inbox");
    std::filesystem::create_directories(directory_ / "replies");
    worker_ = std::thread([this] { run(); });
}
void ManagementBridge::event(ManagementEvent value) {
    if (terminal_directory_.empty())
        return;
    value.wall_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    if (!events_.push(value))
        throw std::runtime_error("终端交易事件队列满，停止新交易并保留未决记录");
}
ManagementBridge::~ManagementBridge() {
    stopping_ = true;
    if (worker_.joinable())
        worker_.join();
}
std::optional<ControlCommand> ManagementBridge::next() { return commands_.pop(); }
void ManagementBridge::reply(ControlReply value) {
    if (!replies_.push(value))
        throw std::runtime_error("管理回执队列已满，禁止假报成功");
}
void ManagementBridge::publish(ManagementSnapshot value) {
    value.epoch = epoch_;
    (void)snapshots_.push(value); // 展示快照允许跳帧；命令回执独立排队，不丢失。
}
void ManagementBridge::write_reply(ControlReply value) {
    std::ostringstream text;
    text << "{\"id\":" << value.id << ",\"status\":\"" << result_name(value.result) << "\",\"message\":\""
         << message_name(value.message) << "\"}\n";
    atomic_write(directory_ / "replies" / (std::to_string(value.id) + ".json"), text.str());
    emit("reply", "\"id\":\"" + std::to_string(value.id) + "\",\"status\":\"" + result_name(value.result) +
                      "\",\"message\":\"" + message_name(value.message) + "\"");
}
void ManagementBridge::write_snapshot(ManagementSnapshot value) {
    std::ostringstream text;
    text << std::boolalpha << "{\"epoch\":\"" << epoch_ << "\",\"cycle\":" << value.cycle << ",\"mode\":\"" << mode_
         << "\",\"ready\":" << value.ready << ",\"alive\":" << value.alive << ",\"paused\":" << value.paused
         << ",\"active_orders\":" << value.active_orders << ",\"orders\":" << value.orders
         << ",\"fills\":" << value.fills << ",\"verifications\":" << value.verifications << ",\"positions\":["
         << value.positions[0] << ',' << value.positions[1] << ',' << value.positions[2] << "]}\n";
    atomic_write(directory_ / "snapshot.json", text.str());
}
// 文件只在桥线程消费；失效命令写拒绝回执，不送入核心。
void ManagementBridge::read_commands() {
    for (const auto &entry : std::filesystem::directory_iterator(directory_ / "inbox")) {
        if (entry.path().extension() != ".cmd" || !entry.is_regular_file())
            continue;
        if (entry.file_size() > 256) {
            std::filesystem::remove(entry.path());
            continue;
        }
        std::ifstream input(entry.path());
        ControlCommand command;
        unsigned action{};
        std::uint64_t expires{};
        std::string extra;
        const bool valid =
            static_cast<bool>(input >> command.id >> action >> command.epoch >> command.cycle >> expires) &&
            !(input >> extra);
        input.close();
        std::filesystem::remove(entry.path());
        if (!valid || !command.id)
            continue;
        if (std::find(seen_.begin(), seen_.begin() + seen_count_, command.id) != seen_.begin() + seen_count_)
            continue;
        // 身份不能循环覆盖，否则旧文件可能再次触发交易动作。
        if (seen_count_ == seen_.size()) {
            write_reply({command.id, ControlResult::Rejected, ControlMessage::Busy});
            continue;
        }
        seen_[seen_count_++] = command.id;
        const auto wall =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        if (command.epoch != epoch_ || expires <= static_cast<std::uint64_t>(wall) ||
            expires - static_cast<std::uint64_t>(wall) > 10000 || action < 1 || action > 4) {
            write_reply({command.id, ControlResult::Rejected, ControlMessage::Expired});
            continue;
        }
        command.action = static_cast<ControlAction>(action);
        // 外部墙钟只用于受理期限，进入核心前换成单调时钟。
        command.deadline = now_ns() + (expires - wall) * 1000000ULL;
        if (!commands_.push(command))
            write_reply({command.id, ControlResult::Rejected, ControlMessage::Busy});
    }
}
// 页面读写变慢只影响独立线程；队列积压有界，核心不会等待HTTP或磁盘。
void ManagementBridge::run() {
    ManagementSnapshot latest;
    latest.epoch = epoch_;
    try {
        open_terminal();
        while (!stopping_) {
            read_commands();
            while (auto reply = replies_.pop())
                write_reply(*reply);
            while (auto event = events_.pop())
                write_event(*event);
            bool updated = false;
            while (auto snapshot = snapshots_.pop()) {
                latest = *snapshot;
                updated = true;
            }
            if (updated) {
                write_snapshot(latest);
                write_terminal_snapshot(latest);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        while (auto reply = replies_.pop())
            write_reply(*reply);
        while (auto event = events_.pop())
            write_event(*event);
        while (auto snapshot = snapshots_.pop())
            latest = *snapshot;
        latest.alive = false;
        latest.ready = false;
        write_snapshot(latest);
        write_terminal_snapshot(latest);
    } catch (...) {
        failed_ = true;
    }
}
} // namespace option_arb::runtime
