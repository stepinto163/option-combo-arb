#include "option_arb/runtime/session.hpp"
#include <chrono>
#include <iostream>
#include <thread>
using namespace option_arb;
using namespace option_arb::runtime;
namespace {
// 只读核验不创建交易路由，也不调用submit/cancel；保留失败记录由运维另行归档。
class Verification final : public EventSink {
  public:
    void on_book(const Book &) override {}
    void on_execution(const ExecutionEvent &) override {}
    void on_snapshot(const BrokerSnapshot &snapshot) override {
        complete = snapshot.stable && snapshot.orders_complete && snapshot.trades_complete &&
                   snapshot.positions_complete && snapshot.funds_complete;
        generation = snapshot.generation;
        flat = complete && snapshot.active_orders == 0 && snapshot.position_count == 1;
        for (std::size_t i = 0; i < snapshot.position_count; ++i) {
            const auto &position = snapshot.positions[i];
            flat = flat && !position.long_today && !position.long_history && !position.short_today &&
                   !position.short_history && !position.frozen;
        }
    }
    bool complete{}, flat{};
    std::uint64_t generation{};
};
} // namespace
int main(int argc, char **argv) {
    try {
        if (argc != 3 || std::string_view(argv[1]) != "--config")
            throw std::runtime_error("用法：option_arb_verify_public_flat --config 公共测试配置");
        const auto config = read_config(argv[2]);
        if (config.mode != RunMode::PublicExecution)
            throw std::runtime_error("只允许固定公共测试合约的只读核验");
        auto session = make_native_session({config.execution, config.instruments,
                                            config.state_directory / ("readonly-" + std::to_string(now_ns())), true,
                                            true, config.account_id});
        session->start();
        Verification sink;
        const auto deadline = now_ns() + 45'000'000'000ULL;
        bool requested = false;
        while (now_ns() < deadline) {
            session->poll(sink);
            if (session->initialized() && !requested)
                requested = session->request_snapshot(1, 0, 0);
            if (sink.complete && sink.generation == session->account_generation()) {
                session->stop();
                std::cout << "PUBLIC_FLAT_VERIFICATION complete=1 flat=" << sink.flat
                          << " orders_sent=0 cancels_sent=0 scope=cu2701 generation=" << sink.generation << '\n';
                return sink.flat ? 0 : 3;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        session->stop();
        throw std::runtime_error("只读核验未完成，保留未决标记");
    } catch (const std::exception &error) {
        std::cerr << "PUBLIC_FLAT_VERIFICATION failed reason=" << error.what() << '\n';
        return 2;
    }
}
