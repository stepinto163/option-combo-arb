#include "option_arb/runtime/host.hpp"
#include <chrono>
#include <algorithm>
#include <stdexcept>
namespace option_arb::runtime {
// 单调纳秒时钟：所有事件时间与截止时间同源，不受系统时间调整影响。
MonoNs now_ns() {
    return static_cast<MonoNs>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}
// 运行器持有会话工厂、执行路由器与日志；合约上限 64。
RuntimeHost::RuntimeHost(RuntimeConfig config, SessionFactory factory, RuntimeLog log)
    : config_(std::move(config)), factory_(factory), router_(config_.account_id, *this), log_(std::move(log)) {
    if (!factory_ || config_.instruments.empty() || config_.instruments.size() > 64) {
        throw std::invalid_argument("运行器缺少会话工厂或合约");
    }
}
RuntimeHost::~RuntimeHost() {
    stop();
}
// 行情会话先建；易达若行情与执行同配置则共享一个 SDK 会话，否则建两个会话。
void RuntimeHost::start(MonoNs now) {
    if (started_flag_) {
        throw std::logic_error("运行器不能重复启动");
    }
    started_flag_ = true;
    started_ = now;
    // 每次运行用 now 作状态目录名，避免覆盖上一次的运行证据。
    const auto root = config_.state_directory / std::to_string(now);
    // shared 的条件：provider 为 Yd 且行情与执行连接配置完全相同。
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
    // 所有会话 start() 之后才进入 step 循环；启动失败由异常传播，不静默降级。
    for (auto &session : sessions_) {
        session->start();
    }
    if (log_)
        log_("INFO service=option_arb_live component=host state=sessions_started sessions=" +
             std::to_string(sessions_.size()) + " shared=" + std::to_string(shared));
}
// 单线程事件循环：先 poll 各会话取回报，再推进时间、门禁与交易编排。
RuntimeStatus RuntimeHost::step(MonoNs now) {
    if (!started_flag_ || stopped_ || now < started_) {
        throw std::logic_error("运行器状态或单调时间错误");
    }
    // event_time_ 取收到的行情/快照时间戳与本地时间的较大者，保证事件时间单调。
    event_time_ = std::max(event_time_, now);
    for (auto &session : sessions_) {
        session->poll(*this);
    }
    now = event_time_;
    // 两个会话都 initialized 后才做一次性初始化：交易日一致、执行通道就绪、绑定路由。
    if (!status_.sessions_initialized && market_->initialized() && execution_->initialized()) {
        const auto day = market_->trading_day();
        // 行情与交易登录交易日不一致直接失败，避免跨日账本混算。
        if (!day || day != execution_->trading_day()) {
            throw std::runtime_error("行情和交易登录交易日不一致");
        }
        auto *channel = execution_->execution();
        if (!channel || !channel->ready()) {
            throw std::runtime_error("交易协议会话未就绪");
        }
        // 路由器绑定通道与槽位 0；后续回报必须能归属该通道才被接受。
        router_.add(*channel);
        router_.bind(0, channel->id());
        status_.route_bound = true;
        status_.trading_day = day;
        // 初始化失效事件只用于观察选择器，不伪造有效行情或生产策略恢复。
        for (const auto &item : config_.instruments) {
            (void)mux_.select(item.spec.instrument, {101, 1}, day, 1, now);
        }
        status_.sessions_initialized = true;
        if (log_)
            log_("INFO service=option_arb_live component=host state=sessions_initialized trading_day=" +
                 std::to_string(day) + " route_bound=true");
    }
    status_.observed_all = status_.sessions_initialized;
    // observed_all 要求每个合约在 5 秒内收到过行情，否则不启动自动交易。
    for (const auto &item : config_.instruments) {
        if (!last_received_[item.spec.instrument] || now < last_received_[item.spec.instrument] ||
            now - last_received_[item.spec.instrument] > 5'000'000'000ULL) {
            status_.observed_all = false;
        }
    }
    // 非观察模式且行情齐备才创建 LiveTrading；创建时机即资金门禁生效之时。
    if (config_.mode != RunMode::Observe && status_.observed_all && !trading_) {
        trading_ = std::make_unique<LiveTrading>(config_, *execution_, router_, log_, now);
    }
    if (trading_) {
        trading_->advance(now);
        status_.trading = trading_->status();
        status_.complete = status_.trading.complete;
        return status_;
    }
    // 观察模式：先等行情齐备，再持续 observation_seconds；期间行情中断即失败。
    if (!observation_started_) {
        if (status_.observed_all) {
            observation_started_ = now;
        // 启动超时（登录、合约查询、路由或各合约行情）不静默等待，直接抛错。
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
// 行情身份校验：合约号、feed(101,1)、clock_epoch=1，任一不符视为身份错配。
void RuntimeHost::on_book(const Book &book) {
    if (!book.instrument || book.instrument > config_.instruments.size() || book.feed.source_id != 101 ||
        book.feed.session_id != 1 || book.clock_epoch != 1) {
        throw std::runtime_error("行情身份不匹配");
    }
    // 事件时间取行情 received_ns 与当前值的较大者，防止回调乱序导致时间倒退。
    event_time_ = std::max(event_time_, book.received_ns);
    ++status_.received_books;
    last_received_[book.instrument] = book.received_ns;
    if (status_.sessions_initialized) {
        // mux_ 负责归一化与丢帧检测；只有双边有量且未标记丢帧才计入有效盘口。
        const auto normalized = mux_.accept(book);
        if (normalized && normalized->bid_count && normalized->ask_count && !normalized->feed.loss_detected) {
            ++status_.current_books;
        }
        // 策略模式把归一化盘口交给编排；公共测试模式使用原始一档盘口。
        if (normalized && trading_ && config_.mode == RunMode::PublicStrategy)
            trading_->on_book(*normalized, event_time_);
    }
    if (trading_ && config_.mode == RunMode::PublicExecution)
        trading_->on_book(book, event_time_);
    // 历史测试行情仍计入接收统计，但不得改交易日或能力字段使其通过生产门禁。
}
// 有交易编排时全部回报交给它；否则只允许观察，且回报必须能归属已绑定路由。
void RuntimeHost::on_execution(const ExecutionEvent &event) {
    ++status_.execution_events;
    if (trading_) {
        trading_->on_execution(event, event_time_);
        return;
    }
    if (event.kind == ExecutionEventKind::Fault) {
        throw std::runtime_error("交易适配器报告故障，停止观察");
    }
    if (!status_.route_bound || !router_.accepts(event.channel, event.order)) {
        throw std::runtime_error("收到无法归属当前路由的执行事件，禁止当作本策略成交");
    }
}
// 柜台快照直接转给编排做对账，运行器自身不解释资金字段。
void RuntimeHost::on_snapshot(const BrokerSnapshot &snapshot) {
    event_time_ = std::max(event_time_, snapshot.captured_ns);
    if (trading_)
        trading_->on_snapshot(snapshot, event_time_);
}
// 停止顺序：先尝试撤本次已归属在途，再逆序停止各会话。
void RuntimeHost::stop() {
    if (stopped_) {
        return;
    }
    stopped_ = true;
    if (log_)
        log_("INFO service=option_arb_live component=host state=stopping complete=" +
             std::to_string(trading_ && trading_->status().complete));
    // 未完成归零只做有限撤单尝试；异常吞掉但保留未决标记，不冒充归零。
    if (trading_ && !trading_->status().complete) {
        try {
            trading_->cancel_known_orders();
        } catch (...) { /* 未决标记保留，不能冒充归零。 */
        }
    }
    // 会话逆序停止：后创建的执行会话先停，避免仍向已停的行情会话写回报。
    for (auto iterator = sessions_.rbegin(); iterator != sessions_.rend(); ++iterator) {
        (*iterator)->stop();
    }
}
} // namespace option_arb::runtime
