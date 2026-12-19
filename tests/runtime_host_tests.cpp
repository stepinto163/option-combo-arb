#include "option_arb/runtime/host.hpp"
#include <iostream>
#include <stdexcept>
using namespace option_arb;
using namespace option_arb::runtime;
#define CHECK(value)                                                                                                   \
    do {                                                                                                               \
        if (!(value)) {                                                                                                \
            throw std::runtime_error(#value);                                                                          \
        }                                                                                                              \
    } while (false)
namespace {
std::vector<SessionRequest> requests;
unsigned stopped{}, sent{};
bool mismatched_day{}, disconnected{}, no_quotes{};
MonoNs clock_time{1'000'000'000};
class Wire final : public ExecutionChannel {
  public:
    ChannelId id() const noexcept override {
        return 201;
    }
    std::uint32_t account() const noexcept override {
        return 1;
    }
    bool ready() const noexcept override {
        return true;
    }
    SubmitResult submit(const OutboundOrder &) override {
        ++sent;
        return SubmitResult::AcceptedLocally;
    }
    SubmitResult cancel(OrderKey) override {
        ++sent;
        return SubmitResult::AcceptedLocally;
    }
};
class FakeSession final : public Session {
  public:
    explicit FakeSession(SessionRequest request) : request_(std::move(request)) {
        requests.push_back(request_);
    }
    void start() override {
        started_ = true;
    }
    void poll(EventSink &sink) override {
        if (disconnected) {
            throw std::runtime_error("测试断线");
        }
        if (!request_.market || no_quotes) {
            return;
        }
        for (const auto &item : request_.instruments) {
            Book book{};
            book.instrument = item.spec.instrument;
            book.sequence = ++sequence_;
            book.trading_day = trading_day();
            book.clock_epoch = 1;
            book.received_ns = clock_time;
            book.exchange_ns = static_cast<std::int64_t>(clock_time);
            book.feed = {FeedService::Level1, 101, 1, false, 500'000'000, true, false};
            book.bid_count = book.ask_count = 1;
            book.bids[0] = {100, 1};
            book.asks[0] = {101, 1};
            sink.on_book(book);
        }
    }
    bool initialized() const override {
        return started_;
    }
    std::uint32_t trading_day() const override {
        return mismatched_day && request_.execution ? 20261217 : 20261218;
    }
    ExecutionChannel *execution() override {
        return request_.execution ? &wire_ : nullptr;
    }
    void stop() override {
        if (started_) {
            ++stopped;
            started_ = false;
        }
    }

  private:
    SessionRequest request_;
    Wire wire_;
    bool started_{};
    std::uint64_t sequence_{};
};
std::unique_ptr<Session> factory(const SessionRequest &request) {
    return std::make_unique<FakeSession>(request);
}
RuntimeConfig configuration(Provider market, Provider execution) {
    RuntimeConfig config;
    config.market.provider = market;
    config.execution.provider = execution;
    config.state_directory = "unused-test-state";
    config.instruments.push_back({{1, 10, 2, 200, 1}, "IM2703", "CFFEX"});
    config.startup_timeout_seconds = 1;
    config.observation_seconds = 1;
    return config;
}
void reset() {
    requests.clear();
    stopped = sent = 0;
    mismatched_day = disconnected = no_quotes = false;
    clock_time = 1'000'000'000;
}
// 同一个Host走四种选择，只改变配置；确保行情从选定来源到达且没有自动报单。
void four_combinations() {
    for (const auto market : {Provider::Ctp, Provider::Yd}) {
        for (const auto execution : {Provider::Ctp, Provider::Yd}) {
            reset();
            auto host = std::make_unique<RuntimeHost>(configuration(market, execution), factory);
            host->start(clock_time);
            const bool shared = market == Provider::Yd && execution == Provider::Yd;
            CHECK(requests.size() == (shared ? 1 : 2));
            CHECK(requests.front().connection.provider == market);
            CHECK(requests.back().connection.provider == execution);
            CHECK(requests.front().market && requests.back().execution);
            CHECK(host->step(clock_time).route_bound);
            clock_time += 1'000'000'000;
            const auto result = host->step(clock_time);
            CHECK(result.complete && result.current_books == 1 && sent == 0);
            host->stop();
            CHECK(stopped == requests.size());
        }
    }
}
void failure_boundaries() {
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        reset();
        auto host = std::make_unique<RuntimeHost>(configuration(Provider::Ctp, Provider::Yd), factory);
        host->start(clock_time);
        if (scenario == 0) {
            mismatched_day = true;
        }
        if (scenario == 1) {
            no_quotes = true;
            clock_time += 1'000'000'000;
        }
        if (scenario == 2) {
            disconnected = true;
        }
        bool rejected = false;
        try {
            (void)host->step(clock_time);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        CHECK(rejected && sent == 0);
        host.reset();
        CHECK(stopped == 2);
    }
    reset();
    auto config = configuration(Provider::Yd, Provider::Yd);
    config.execution.user = "another-user";
    auto host = std::make_unique<RuntimeHost>(config, factory);
    host->start(clock_time);
    CHECK(requests.size() == 2); // 同厂商但不同连接/账号不得复用。
}
} // namespace
int main() {
    try {
        four_combinations();
        failure_boundaries();
        std::cout << "PASS 四种独立通道配置、同连接复用、异账户隔离、日期/超时/断线及零报单\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
