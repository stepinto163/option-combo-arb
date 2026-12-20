#pragma once
#include "option_arb/application/reconciliation.hpp"
#include "option_arb/domain/order_ledger.hpp"
#include "option_arb/domain/pricing.hpp"
#include "option_arb/runtime/config.hpp"
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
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
    std::uint32_t trading_day{};
    bool finished{}, funds_valid{}, funds_current{};
    double balance{}, equity{}, margin{}, available{}, commission{};
    std::uint64_t funds_generation{}, funds_captured_ns{};
    std::array<double, 3> average_prices{};
    std::array<BrokerPosition, 3> broker_positions{};
    std::size_t broker_position_count{};
};
// 回报展示只复制定长值；写盘线程按序输出，不能在行情线程串行化JSON。
struct ManagementEvent {
    bool trade{};
    OrderRecord order{};
    LegIntent intent{};
    TradeFill fill{};
    std::int64_t wall_ms{};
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
    ManagementBridge(std::filesystem::path directory, std::uint64_t epoch, std::string mode,
                     const RuntimeConfig &config);
    ~ManagementBridge();
    void event(ManagementEvent value);
    std::optional<ControlCommand> next();
    void reply(ControlReply value);
    void publish(ManagementSnapshot value);
    bool failed() const { return failed_.load(); }

  private:
    void run();
    void open_terminal();
    void write_event(const ManagementEvent &value);
    void write_terminal_snapshot(const ManagementSnapshot &value);
    void emit(const char *type, const std::string &fields);
    std::filesystem::path terminal_directory_;
    std::vector<InstrumentConfig> instruments_;
    std::ofstream terminal_stream_;
    std::uint64_t sequence_{};
    ManagementQueue<ManagementEvent, 256> events_;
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
