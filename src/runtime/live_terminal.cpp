#include "option_arb/runtime/host.hpp"
namespace option_arb::runtime {
// 扫描有界账本，只有变化的订单和首次独立成交进入异步展示队列。
void LiveTrading::publish_terminal(ManagementBridge &bridge) {
    for (std::size_t index = 0; index < ledger().order_count(); ++index) {
        const auto &order = ledger().order_at(index);
        const auto &old = published_orders_[index];
        if (index >= published_order_count_ || old.state != order.state || old.filled != order.filled ||
            old.cancel_pending != order.cancel_pending || old.uncertain != order.uncertain) {
            const auto *intent = ledger().intent(order.request.intent);
            if (!intent)
                throw std::runtime_error("展示委托缺少腿意图");
            ManagementEvent event;
            event.order = order;
            event.intent = *intent;
            bridge.event(event);
            published_orders_[index] = order;
        }
    }
    published_order_count_ = ledger().order_count();
    while (published_fill_count_ < ledger().fill_count()) {
        ManagementEvent event;
        event.trade = true;
        event.fill = ledger().fill_at(published_fill_count_);
        bridge.event(event);
        ++published_fill_count_;
    }
}
void RuntimeHost::publish_terminal(ManagementBridge &bridge) {
    if (trading_)
        trading_->publish_terminal(bridge);
}
} // namespace option_arb::runtime
