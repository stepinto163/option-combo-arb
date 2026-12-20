#include "option_arb/runtime/host.hpp"
#include "option_arb/runtime/log.hpp"
#include <chrono>
#include <iostream>
#include <thread>
using namespace option_arb::runtime;
namespace {
std::string message(const RuntimeConfig &config, const RuntimeStatus &status, option_arb::MonoNs started) {
    return "INFO service=option_arb_live component=channels state=" +
           std::string(status.complete               ? "run_complete"
                       : status.sessions_initialized ? "sessions_initialized"
                                                     : "starting") +
           " mode=" + std::string(name(config.mode)) + " implementation=" + name(config.market.provider) + "/" +
           name(config.execution.provider) +
           " target=configured-endpoints elapsed_ms=" + std::to_string((now_ns() - started) / 1'000'000) +
           " route_bound=" + std::to_string(status.route_bound) + " trading_day=" + std::to_string(status.trading_day) +
           " received_books=" + std::to_string(status.received_books) +
           " current_books=" + std::to_string(status.current_books) +
           " execution_events=" + std::to_string(status.execution_events) +
           " orders_sent=" + std::to_string(status.trading.orders) +
           " cancels_sent=" + std::to_string(status.trading.cancels) +
           " fills=" + std::to_string(status.trading.fills) +
           " startup_verified=" + std::to_string(status.trading.startup_verified);
}
// 独占目录在连接前创建；崩溃/超时保留，禁止重启后把未知委托当作空白会话。
class RunGuard final {
  public:
    explicit RunGuard(const RuntimeConfig &config) {
        if (config.mode == RunMode::Observe)
            return;
        path_ = config.state_directory / "unresolved-public-run";
        std::filesystem::create_directories(config.state_directory);
        if (!std::filesystem::create_directory(path_))
            throw std::runtime_error("存在未决测试记录；先独立核对柜台订单和持仓，不能直接重启发单");
    }
    void verified_complete() {
        if (!path_.empty() && !std::filesystem::remove(path_))
            throw std::runtime_error("已归零但未决记录清理失败");
    }

  private:
    std::filesystem::path path_;
};
void run(const RuntimeConfig &config, AsyncLog &log, option_arb::MonoNs started) {
    if (config.mode == RunMode::Historical) {
        log.write("INFO service=option_arb_live component=historical_market state=starting mode=historical "
                  "orders_are_simulated=true");
        const auto &output = config.historical->output;
        std::filesystem::create_directories(output);
        if (std::filesystem::exists(output / "orders.csv") ||
            !std::filesystem::create_directory(output / "run-in-progress"))
            throw std::runtime_error("历史输出已存在或仍有运行标记，拒绝覆盖；请使用新输出目录");
        const auto result = run_historical_market(*config.historical);
        if (result.stopped)
            throw std::runtime_error("历史策略停止，输出保留供核对；未宣称完成验收");
        std::filesystem::remove(output / "run-in-progress");
        log.write(std::string("INFO service=option_arb_live component=historical_market state=") +
                  (result.user_stopped ? "replay_stopped" : "replay_complete") + " mode=historical "
                  "orders_are_simulated=true rows=" +
                  std::to_string(result.rows) + " orders=" + std::to_string(result.orders) + " fills=" +
                  std::to_string(result.fills) + " reconciliations=" + std::to_string(result.reconciliations) +
                  " active_combos=" + std::to_string(result.active_combos));
        return;
    }
    RunGuard guard(config);
    auto host = std::make_unique<RuntimeHost>(config, make_native_session,
                                              [&log](const std::string &entry) { log.write(entry); });
    log.write(message(config, host->status(), started));
    std::unique_ptr<ManagementBridge> management;
    if (config.management_enabled)
        management =
            std::make_unique<ManagementBridge>(config.state_directory / "management", started, name(config.mode), config);
    host->start(started);
    option_arb::MonoNs last_report{}, last_management{};
    while (true) {
        const auto now = now_ns();
        if (management) {
            if (management->failed())
                throw std::runtime_error("管理通道失败，保留未决状态");
            while (auto command = management->next())
                management->reply(host->control(*command, now));
        }
        const auto status = host->step(now);
        if (management) {
            host->publish_terminal(*management);
            if (auto reply = host->control_progress())
                management->reply(*reply);
            if (now - last_management >= 200'000'000ULL || status.complete) {
                management->publish(host->management_snapshot());
                last_management = now;
            }
        }
        if (now - last_report >= 1'000'000'000ULL || status.complete) {
            log.write(message(config, status, started));
            last_report = now;
        }
        if (status.complete)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    host->stop();
    guard.verified_complete();
    log.write("INFO service=option_arb_live component=shutdown state=complete mode=" + std::string(name(config.mode)));
}
} // namespace
int main(int argc, char **argv) {
    std::unique_ptr<AsyncLog> log;
    try {
        if ((argc != 3 && argc != 4) || std::string_view(argv[1]) != "--config")
            throw std::invalid_argument("用法：option_arb_live --config 文件 [--check-config|--execute-public-test]");
        const std::string_view flag = argc == 4 ? argv[3] : "";
        if (!flag.empty() && flag != "--check-config" && flag != "--execute-public-test")
            throw std::invalid_argument("未知启动参数");
        const std::string config_argument(argv[2]);
        const auto config_path = std::filesystem::path(std::u8string(config_argument.begin(), config_argument.end()));
        const auto config = read_config(config_path);
        if (flag == "--check-config") {
            std::cout << "CONFIG_OK market=" << name(config.market.provider)
                      << " execution=" << name(config.execution.provider)
                      << " instruments=" << config.instruments.size() << " mode=" << name(config.mode)
                      << " sdk_loaded=false network_connected=false\n";
            return 0;
        }
        if (config.mode != RunMode::Observe && config.mode != RunMode::Historical && flag != "--execute-public-test")
            throw std::invalid_argument("自动测试必须显式传入--execute-public-test");
        const auto started = now_ns();
        log = std::make_unique<AsyncLog>(config.state_directory / ("startup-" + std::to_string(started) + ".log"));
        run(config, *log, started);
        log->finish();
        return 0;
    } catch (const std::exception &error) {
        const auto text =
            std::string(
                "ERROR service=option_arb_live component=startup state=failed positions_unverified=true reason=") +
            error.what();
        try {
            if (log) {
                log->write(text);
                log->finish();
            } else {
                std::cerr << text << '\n';
            }
        } catch (...) {
            std::cerr << "ERROR service=option_arb_live component=log state=failed\n";
        }
        return 2;
    }
}
