#include "option_arb/runtime/host.hpp"
#include <chrono>
#include <stdexcept>
namespace option_arb::runtime {
MonoNs now_ns() {
    return static_cast<MonoNs>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}
RuntimeHost::RuntimeHost(RuntimeConfig config, SessionFactory factory)
    : config_(std::move(config)), factory_(factory), router_(config_.account_id, *this) {
    if (!factory_ || config_.instruments.empty() || config_.instruments.size() > 64) {
        throw std::invalid_argument("运行器缺少会话工厂或合约");
    }
}
RuntimeHost::~RuntimeHost() {
    stop();
}
void RuntimeHost::start(MonoNs now) {
    if (started_flag_) {
        throw std::logic_error("运行器不能重复启动");
    }
    started_flag_ = true;
    started_ = now;
    const auto root = config_.state_directory / std::to_string(now);
    const bool shared = config_.market.provider == Provider::Yd && config_.market == config_.execution;
    sessions_.push_back(
        factory_({config_.market, config_.instruments, root / "market", true, shared, config_.account_id}));
    if (!sessions_.back()) {
        throw std::runtime_error("行情会话创建失败");
    }
    market_ = sessions_.back().get();
    if (shared) {
        execution_ = market_;
    } else {
        sessions_.push_back(
            factory_({config_.execution, config_.instruments, root / "execution", false, true, config_.account_id}));
        if (!sessions_.back()) {
            throw std::runtime_error("交易会话创建失败");
        }
        execution_ = sessions_.back().get();
    }
    for (auto &session : sessions_) {
        session->start();
    }
}
RuntimeStatus RuntimeHost::step(MonoNs now) {
    if (!started_flag_ || stopped_ || now < started_) {
        throw std::logic_error("运行器状态或单调时间错误");
    }
    for (auto &session : sessions_) {
        session->poll(*this);
    }
    if (!status_.sessions_initialized && market_->initialized() && execution_->initialized()) {
        const auto day = market_->trading_day();
        if (!day || day != execution_->trading_day()) {
            throw std::runtime_error("行情和交易登录交易日不一致");
        }
        auto *channel = execution_->execution();
        if (!channel || !channel->ready()) {
            throw std::runtime_error("交易协议会话未就绪");
        }
        router_.add(*channel);
        router_.bind(0, channel->id());
        status_.route_bound = true;
        status_.trading_day = day;
        // 初始化失效事件只用于观察选择器，不伪造有效行情或生产策略恢复。
        for (const auto &item : config_.instruments) {
            (void)mux_.select(item.spec.instrument, {101, 1}, day, 1, now);
        }
        status_.sessions_initialized = true;
    }
    status_.observed_all = status_.sessions_initialized;
    for (const auto &item : config_.instruments) {
        if (!last_received_[item.spec.instrument] || now < last_received_[item.spec.instrument] ||
            now - last_received_[item.spec.instrument] > 5'000'000'000ULL) {
            status_.observed_all = false;
        }
    }
    if (!observation_started_) {
        if (status_.observed_all) {
            observation_started_ = now;
        } else if (now - started_ >= static_cast<MonoNs>(config_.startup_timeout_seconds) * 1'000'000'000ULL) {
            throw std::runtime_error("启动超时：登录、合约查询、路由或各合约行情未完整到达");
        }
    } else {
        if (!status_.observed_all) {
            throw std::runtime_error("观察中行情中断或过期，会话未完成验收");
        }
        status_.complete =
            now - observation_started_ >= static_cast<MonoNs>(config_.observation_seconds) * 1'000'000'000ULL;
    }
    return status_;
}
void RuntimeHost::on_book(const Book &book) {
    if (!book.instrument || book.instrument > config_.instruments.size() || book.feed.source_id != 101 ||
        book.feed.session_id != 1 || book.clock_epoch != 1) {
        throw std::runtime_error("行情身份不匹配");
    }
    ++status_.received_books;
    last_received_[book.instrument] = book.received_ns;
    if (status_.sessions_initialized) {
        const auto normalized = mux_.accept(book);
        if (normalized && normalized->bid_count && normalized->ask_count && !normalized->feed.loss_detected) {
            ++status_.current_books;
        }
    }
    // 历史测试行情仍计入接收统计，但不得改交易日或能力字段使其通过生产门禁。
}
void RuntimeHost::on_execution(const ExecutionEvent &event) {
    ++status_.execution_events;
    if (event.kind == ExecutionEventKind::Fault) {
        throw std::runtime_error("交易适配器报告故障，停止观察");
    }
    if (!status_.route_bound || !router_.accepts(event.channel, event.order)) {
        throw std::runtime_error("收到无法归属当前路由的执行事件，禁止当作本策略成交");
    }
}
void RuntimeHost::stop() {
    if (stopped_) {
        return;
    }
    stopped_ = true;
    for (auto iterator = sessions_.rbegin(); iterator != sessions_.rend(); ++iterator) {
        (*iterator)->stop();
    }
}
} // namespace option_arb::runtime
