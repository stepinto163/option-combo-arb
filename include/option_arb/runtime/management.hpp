#pragma once
#include "option_arb/domain/pricing.hpp"
#include <array>
#include <atomic>
#include <filesystem>
#include <optional>
#include <thread>
namespace option_arb::runtime {
enum class ControlAction : unsigned { Pause = 1, Resume, Cancel, Exit };
enum class ControlResult : unsigned { Executing, Completed, Rejected, Failed };
enum class ControlMessage : unsigned {
    Pending,
    Paused,
    Resumed,
    OrdersTerminal,
    FlatVerified,
    NotReady,
    StaleCycle,
    Busy,
    Stopping,
    Expired,
    Fault
};
struct ControlCommand {
    std::uint64_t id{}, epoch{}, cycle{};
    ControlAction action{};
    MonoNs deadline{};
};
struct ControlReply {
    std::uint64_t id{};
    ControlResult result{ControlResult::Rejected};
    ControlMessage message{ControlMessage::NotReady};
};
struct ManagementSnapshot {
    std::uint64_t epoch{}, cycle{};
    bool ready{}, paused{}, alive{true};
    unsigned active_orders{}, orders{}, fills{}, verifications{};
    Quantities positions{};
};
// 每条队列只有一个生产者与消费者；核心只复制定长内存，不等待文件或HTTP。
template <class T, std::size_t N> class ManagementQueue {
  public:
    bool push(const T &value) {
        const auto write = write_.load(std::memory_order_relaxed);
        const auto next = (write + 1) % N;
        if (next == read_.load(std::memory_order_acquire))
            return false;
        values_[write] = value;
        write_.store(next, std::memory_order_release);
        return true;
    }
    std::optional<T> pop() {
        const auto read = read_.load(std::memory_order_relaxed);
        if (read == write_.load(std::memory_order_acquire))
            return std::nullopt;
        const auto value = values_[read];
        read_.store((read + 1) % N, std::memory_order_release);
        return value;
    }

  private:
    std::array<T, N> values_{};
    std::atomic<std::size_t> read_{}, write_{};
};
// 文件交换只在专用线程发生；实例世代、过期时间及核心周期共同限制旧指令重放。
class ManagementBridge final {
  public:
    ManagementBridge(std::filesystem::path directory, std::uint64_t epoch, std::string mode);
    ~ManagementBridge();
    std::optional<ControlCommand> next();
    void reply(ControlReply value);
    void publish(ManagementSnapshot value);
    bool failed() const {
        return failed_.load();
    }

  private:
    void run();
    void read_commands();
    void write_reply(ControlReply value);
    void write_snapshot(ManagementSnapshot value);
    std::filesystem::path directory_;
    std::uint64_t epoch_;
    std::string mode_;
    std::array<std::uint64_t, 256> seen_{};
    std::size_t seen_count_{};
    ManagementQueue<ControlCommand, 32> commands_;
    ManagementQueue<ControlReply, 64> replies_;
    ManagementQueue<ManagementSnapshot, 8> snapshots_;
    std::atomic<bool> stopping_{}, failed_{};
    std::thread worker_;
};
} // namespace option_arb::runtime
