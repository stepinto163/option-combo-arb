#include "option_arb/application/channels.hpp"
#include <limits>
#include <algorithm>
#include <stdexcept>

namespace option_arb {
ExecutionRouter::ExecutionRouter(std::uint32_t account, TradingPort &observer)
    : owner_(std::this_thread::get_id()), account_(account), observer_(observer) {
    if (!account) {
        throw std::invalid_argument("路由必须绑定非零账户");
    }
}
bool ExecutionRouter::owner() const noexcept {
    return owner_ == std::this_thread::get_id();
}
ExecutionChannel *ExecutionRouter::channel(ChannelId id) const noexcept {
    for (auto *value : channels_) {
        if (value && value->id() == id) {
            return value;
        }
    }
    return nullptr;
}
const ExecutionRouter::Pin *ExecutionRouter::pin(OrderKey key) const noexcept {
    for (std::size_t index = 0; index < used_; ++index) {
        if (pins_[index].key == key) {
            return &pins_[index];
        }
    }
    return nullptr;
}
void ExecutionRouter::add(ExecutionChannel &value) {
    if (!owner() || used_ || !value.id() || value.account() != account_ || channel(value.id())) {
        throw std::invalid_argument("通道必须在发单前注册且账户一致、身份唯一");
    }
    for (auto &slot : channels_) {
        if (!slot) {
            slot = &value;
            return;
        }
    }
    throw std::length_error("交易通道容量耗尽");
}
void ExecutionRouter::bind(std::uint32_t strategy, ChannelId id) {
    if (!owner())
        throw std::logic_error("路由配置必须由单写者调用");
    auto *selected = channel(id);
    if (strategy >= routes_.size() || !selected) {
        throw std::invalid_argument("策略路由不存在或线程不匹配");
    }
    // 只改变后续新订单；已发订单始终通过pins定位原通道。
    routes_[strategy] = selected;
}
bool ExecutionRouter::can_submit(std::size_t count, const ActionContext &context) noexcept {
    return owner() && !halted_ && count > 0 && count <= pins_.size() - used_ && context.strategy_id < routes_.size() &&
           routes_[context.strategy_id] && routes_[context.strategy_id]->ready();
}
SubmitResult ExecutionRouter::submit(const OutboundOrder &order, const ActionContext &context) {
    if (!can_submit(1, context) || order.request.key.account != account_ || pin(order.request.key)) {
        return SubmitResult::NotSent;
    }
    auto *selected = routes_[context.strategy_id];
    pins_[used_++] = {order.request.key, selected};
    SubmitResult result = SubmitResult::OutcomeUnknown;
    try {
        result = selected->submit(order);
    } catch (...) {
        // SDK调用抛异常不能证明未发出；保留原通道身份，停止新增而非换柜台重试。
    }
    if (result == SubmitResult::OutcomeUnknown) {
        halted_ = true;
    }
    return result;
}
SubmitResult ExecutionRouter::cancel(OrderKey key, const ActionContext &) {
    if (!owner()) {
        return SubmitResult::NotSent;
    }
    const auto *record = pin(key);
    if (!record) {
        return SubmitResult::NotSent;
    }
    try {
        const auto result = record->channel->cancel(key);
        if (result == SubmitResult::OutcomeUnknown)
            halted_ = true;
        return result;
    } catch (...) {
        halted_ = true;
        return SubmitResult::OutcomeUnknown;
    }
}
bool ExecutionRouter::accepts(ChannelId source, OrderKey key) const noexcept {
    if (!owner()) {
        return false;
    }
    const auto *record = pin(key);
    return record && record->channel->id() == source;
}
void ExecutionRouter::decision(const Decision &value, const ActionContext &context) noexcept {
    observer_.decision(value, context);
}
void ExecutionRouter::verify(ComboState state, const ActionContext &context) noexcept {
    observer_.verify(state, context);
}
void ExecutionRouter::transition(ComboState state, const ActionContext &context) noexcept {
    observer_.transition(state, context);
}
void ExecutionRouter::alert(const char *reason, const ActionContext &context) noexcept {
    observer_.alert(reason, context);
}

MarketDataMux::MarketDataMux() : owner_(std::this_thread::get_id()) {}
Book MarketDataMux::select(InstrumentId instrument, FeedIdentity feed, std::uint32_t day, std::uint64_t epoch,
                           MonoNs now) {
    if (owner_ != std::this_thread::get_id() || instrument == 0 || instrument >= slots_.size() || !feed.source_id ||
        !feed.session_id || !day || !epoch) {
        throw std::invalid_argument("行情选择的身份或线程无效");
    }
    auto &slot = slots_[instrument];
    if (slot.output_sequence == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("行情输出序号耗尽");
    }
    if (slot.feed.source_id != feed.source_id || slot.feed.session_id != feed.session_id) {
        slot.source_sequence = 0;
    }
    slot.feed = feed;
    slot.selected_ns = now;
    slot.received_ns = now;
    if (slot.day != day)
        slot.exchange_ns = 0;
    slot.day = day;
    slot.clock_epoch = epoch;
    // 调用方必须投递该失效事件，旧盘口立即失效；严格核心还需重建来源绑定。
    Book invalid{};
    invalid.instrument = instrument;
    invalid.sequence = ++slot.output_sequence;
    invalid.clock_epoch = epoch;
    invalid.received_ns = now;
    invalid.exchange_ns = slot.exchange_ns;
    invalid.trading_day = day;
    invalid.feed.source_id = feed.source_id;
    invalid.feed.session_id = feed.session_id;
    invalid.feed.loss_detected = true;
    return invalid;
}
std::optional<Book> MarketDataMux::accept(const Book &book) {
    if (owner_ != std::this_thread::get_id() || !book.instrument || book.instrument >= slots_.size()) {
        return std::nullopt;
    }
    auto &slot = slots_[book.instrument];
    if (!slot.feed.source_id || book.feed.source_id != slot.feed.source_id ||
        book.feed.session_id != slot.feed.session_id || book.trading_day != slot.day ||
        book.clock_epoch != slot.clock_epoch || book.sequence <= slot.source_sequence ||
        book.received_ns < slot.selected_ns || slot.output_sequence == std::numeric_limits<std::uint64_t>::max()) {
        return std::nullopt;
    }
    slot.source_sequence = book.sequence;
    Book result = book;
    result.sequence = ++slot.output_sequence;
    // 不完整/丢包事件也要投递以失效旧盘，绝不能过滤后继续使用旧有效报价。
    if (!book.feed.complete_snapshot || book.feed.loss_detected || book.exchange_ns < slot.exchange_ns ||
        book.received_ns < slot.received_ns) {
        result.continuous = false;
        result.bid_count = result.ask_count = 0;
        result.feed.loss_detected = true;
        // 失效事件必须能覆盖旧有效盘，不能因缺少交易所时间被核心当成旧包忽略。
        result.exchange_ns = std::max(slot.exchange_ns, book.exchange_ns);
        result.received_ns = std::max(slot.received_ns, book.received_ns);
    }
    slot.exchange_ns = result.exchange_ns;
    slot.received_ns = result.received_ns;
    return result;
}
} // namespace option_arb
