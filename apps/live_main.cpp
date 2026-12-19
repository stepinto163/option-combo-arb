#include "option_arb/runtime/host.hpp"
#include "option_arb/runtime/log.hpp"
#include <chrono>
#include <iostream>
#include <thread>
using namespace option_arb::runtime;
namespace {
std::string message(const RuntimeConfig &config, const RuntimeStatus &status, option_arb::MonoNs started) {
    return "INFO service=option_arb_live component=channels state=" +
           std::string(status.complete               ? "observation_complete"
                       : status.sessions_initialized ? "sessions_initialized"
                                                     : "starting") +
           " mode=observe implementation=" + name(config.market.provider) + "/" + name(config.execution.provider) +
           " target=configured-endpoints elapsed_ms=" + std::to_string((now_ns() - started) / 1'000'000) +
           " route_bound=" + std::to_string(status.route_bound) + " trading_day=" + std::to_string(status.trading_day) +
           " received_books=" + std::to_string(status.received_books) +
           " current_books=" + std::to_string(status.current_books) +
           " execution_events=" + std::to_string(status.execution_events) +
           " orders_sent=0 trading_enabled=false recovery_verified=false";
}
} // namespace
int main(int argc, char **argv) {
    std::unique_ptr<AsyncLog> log;
    try {
        if ((argc != 3 && argc != 4) || std::string_view(argv[1]) != "--config" ||
            (argc == 4 && std::string_view(argv[3]) != "--check-config")) {
            throw std::invalid_argument("用法：option_arb_live --config 文件 [--check-config]");
        }
        const auto config = read_config(std::filesystem::u8path(argv[2]));
        if (argc == 4) {
            std::cout << "CONFIG_OK market=" << name(config.market.provider)
                      << " execution=" << name(config.execution.provider)
                      << " instruments=" << config.instruments.size()
                      << " mode=observe sdk_loaded=false network_connected=false\n";
            return 0;
        }
        const auto started = now_ns();
        log = std::make_unique<AsyncLog>(config.state_directory / ("startup-" + std::to_string(started) + ".log"));
        auto host = std::make_unique<RuntimeHost>(config, make_native_session);
        log->write(message(config, host->status(), started));
        host->start(started);
        option_arb::MonoNs last_report{};
        while (true) {
            const auto now = now_ns();
            const auto status = host->step(now);
            if (now - last_report >= 1'000'000'000ULL || status.complete) {
                log->write(message(config, status, started));
                last_report = now;
            }
            if (status.complete) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        host->stop();
        log->write("INFO service=option_arb_live component=shutdown state=complete mode=observe orders_sent=0");
        log->finish();
        return 0;
    } catch (const std::exception &error) {
        const auto text =
            std::string("ERROR service=option_arb_live component=startup state=failed mode=observe reason=") +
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
