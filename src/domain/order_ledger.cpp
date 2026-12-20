#include "option_arb/domain/order_ledger.hpp"
#include <algorithm>
#include <stdexcept>

namespace option_arb {

const char* name(Result value) {
    switch (value) {
    case Result::Applied: return "applied";
    case Result::Duplicate: return "duplicate";
    case Result::Stale: return "stale";
    case Result::Blocked: return "blocked";
    case Result::Invalid: return "invalid";
    case Result::Conflict: return "conflict";
    case Result::Capacity: return "capacity";
    case Result::Unowned: return "unowned";
    }
    throw std::logic_error("无效结果类型");
}

const char* name(Gate value) {
    switch (value) {
    case Gate::Trading: return "trading";
    case Gate::Recovering: return "recovering";
    case Gate::Halted: return "halted";
    }
    throw std::logic_error("无效门禁类型");
}

const char* name(OrderState value) {
    switch (value) {
    case OrderState::PendingSubmit: return "pending";
    case OrderState::Working: return "working";
    case OrderState::PartFilled: return "partial";
    case OrderState::Filled: return "filled";
    case OrderState::Canceled: return "canceled";
    case OrderState::Rejected: return "rejected";
    case OrderState::Unknown: return "unknown";
    }
    throw std::logic_error("无效订单状态");
}

OrderLedger::OrderLedger() : owner_(std::this_thread::get_id()) {}

void OrderLedger::check_owner() const {
    if (owner_ != std::this_thread::get_id()) {
        throw std::logic_error("账本只能由所属线程访问");
    }
}

const LegIntent* OrderLedger::intent(IntentId id) const {
    check_owner();
    for (std::size_t index = 0; index < intent_count_; ++index) {
        if (intents_[index].id == id) {
            return &intents_[index];
        }
    }
    return nullptr;
}

const OrderRecord* OrderLedger::order(OrderKey key) const {
    check_owner();
    for (std::size_t index = 0; index < order_count_; ++index) {
        if (orders_[index].request.key == key) {
            return &orders_[index];
        }
    }
    return nullptr;
}

OrderRecord* OrderLedger::mutable_order(OrderKey key) {
    return const_cast<OrderRecord*>(order(key));
}

Result OrderLedger::capacity_failure() {
    ++overflow_count_;
    halted_ = true;
    return Result::Capacity;
}

Result OrderLedger::conflict(OrderRecord* record) {
    recovery_latched_ = true;
    if (record != nullptr) {
        record->conflict = true;
    }
    return Result::Conflict;
}

Result OrderLedger::add_intent(const LegIntent& value) {
    check_owner();
    if (value.id == 0 || value.combo_id == 0 || value.account == 0 || value.instrument == 0 ||
        value.target <= 0 || value.target > max_quantity) {
        return Result::Invalid;
    }
    if (const auto* existing = intent(value.id)) {
        return *existing == value ? Result::Duplicate : conflict(nullptr);
    }
    if (gate() != Gate::Trading) {
        return Result::Blocked;
    }
    if (intent_count_ == intent_capacity) {
        return capacity_failure();
    }
    intents_[intent_count_++] = value;
    return Result::Applied;
}

Quantity OrderLedger::reserved(const OrderRecord& record) const {
    check_owner();
    if (record.submission == SubmitResult::NotSent && !record.conflict) {
        return 0;
    }
    if (terminal(record.state) && record.terminal_fill == record.filled &&
        record.reported_fill == record.filled && !record.uncertain && !record.conflict) {
        return 0;
    }
    // 负的可补量由exposure直接暴露；这里仅表示尚可能成交的原单剩余量。
    return std::max<Quantity>(0, record.request.quantity - record.filled);
}

Exposure OrderLedger::exposure(IntentId id) const {
    check_owner();
    const auto* value = intent(id);
    if (value == nullptr) {
        throw std::invalid_argument("未登记的意图");
    }
    Exposure result;
    for (std::size_t index = 0; index < order_count_; ++index) {
        const auto& record = orders_[index];
        if (record.request.intent == id) {
            result.filled += record.filled;
            result.reserved += reserved(record);
        }
    }
    result.remaining = value->target - result.filled - result.reserved;
    return result;
}

Gate OrderLedger::gate() const {
    check_owner();
    if (halted_) {
        return Gate::Halted;
    }
    if (recovery_latched_) {
        return Gate::Recovering;
    }
    for (std::size_t index = 0; index < order_count_; ++index) {
        const auto& record = orders_[index];
        if (record.uncertain || record.conflict || record.reported_fill > record.filled) {
            return Gate::Recovering;
        }
    }
    return Gate::Trading;
}

Result OrderLedger::reserve(const OrderRequest& value) {
    check_owner();
    const auto* leg = intent(value.intent);
    if (leg == nullptr || value.key.account != leg->account || value.key.session == 0 ||
        value.key.reference == 0 || value.quantity <= 0 || value.quantity > max_quantity ||
        value.limit_price <= 0 || value.limit_price > max_price) {
        return Result::Invalid;
    }
    if (const auto* existing = order(value.key)) {
        return existing->request == value ? Result::Duplicate : conflict(nullptr);
    }
    if (gate() != Gate::Trading || exposure(value.intent).remaining < value.quantity) {
        return Result::Blocked;
    }
    for (std::size_t index = 0; index < order_count_; ++index) {
        const auto& record = orders_[index];
        const auto* other = intent(record.request.intent);
        if (reserved(record) > 0 && other->account == leg->account &&
            other->instrument == leg->instrument && other->side != leg->side) {
            return Result::Blocked;
        }
    }
    if (order_count_ == order_capacity) {
        return capacity_failure();
    }
    OrderRecord new_order;
    new_order.request = value;
    orders_[order_count_++] = new_order;
    return Result::Applied;
}

Result OrderLedger::reserve_batch(std::span<const OrderRequest> requests) {
    check_owner();
    if (requests.empty()) {
        return Result::Invalid;
    }
    if (requests.size() > order_capacity - order_count_) {
        return capacity_failure();
    }
    const auto original_count = order_count_;
    for (const auto& request : requests) {
        const auto result = reserve(request);
        if (result != Result::Applied) {
            // 本方法只预占，尚无外部调用；可以完整撤销本批新增记录。
            order_count_ = original_count;
            return result == Result::Duplicate ? Result::Invalid : result;
        }
    }
    return Result::Applied;
}

std::size_t OrderLedger::intents_available() const {
    check_owner();
    return intent_capacity - intent_count_;
}

Result OrderLedger::submit_result(OrderKey key, SubmitResult result) {
    check_owner();
    auto* record = mutable_order(key);
    if (record == nullptr) {
        return conflict(nullptr);
    }
    if (record->submission.has_value()) {
        return record->submission == result ? Result::Duplicate : conflict(record);
    }
    record->submission = result;
    if (result == SubmitResult::NotSent) {
        if (record->filled != 0 || record->state != OrderState::PendingSubmit) {
            return conflict(record);
        }
        record->state = OrderState::Rejected;
        record->terminal_fill = 0;
    } else if (result == SubmitResult::OutcomeUnknown) {
        record->uncertain = true;
        recovery_latched_ = true;
        if (!terminal(record->state)) {
            record->state = OrderState::Unknown;
        }
    }
    return Result::Applied;
}

Result OrderLedger::request_cancel(OrderKey key) {
    check_owner();
    auto* record = mutable_order(key);
    if (record == nullptr) {
        return Result::Invalid;
    }
    if (terminal(record->state)) {
        return Result::Stale;
    }
    if (record->cancel_pending) {
        return Result::Duplicate;
    }
    record->cancel_pending = true;
    return Result::Applied;
}

Result OrderLedger::cancel_failed(OrderKey key) {
    check_owner();
    auto* record = mutable_order(key);
    if (record == nullptr) {
        return conflict(nullptr);
    }
    record->cancel_pending = false;
    record->uncertain = true;
    recovery_latched_ = true;
    return Result::Applied;
}

Result OrderLedger::update(const OrderUpdate& value) {
    check_owner();
    auto* record = mutable_order(value.order);
    if (record == nullptr) {
        halted_ = true;
        return Result::Unowned;
    }
    if (value.original_quantity != record->request.quantity || value.cumulative_fill < 0 ||
        value.cumulative_fill > value.original_quantity ||
        (value.state == OrderState::Filled && value.cumulative_fill != value.original_quantity) ||
        (value.state == OrderState::Rejected && value.cumulative_fill != 0) ||
        (value.terminal_unfilled.has_value() && (!terminal(value.state) ||
            *value.terminal_unfilled != value.original_quantity - value.cumulative_fill))) {
        return conflict(record);
    }
    record->reported_fill = std::max(record->reported_fill, value.cumulative_fill);
    if (record->submission == SubmitResult::NotSent && value.state != OrderState::Rejected) {
        return conflict(record);
    }
    if (terminal(record->state)) {
        if (!terminal(value.state)) {
            if (record->reported_fill > record->terminal_fill.value_or(0)) {
                return conflict(record);
            }
            return Result::Stale;
        }
        if (record->state != value.state || record->terminal_fill != value.cumulative_fill) {
            return conflict(record);
        }
        return Result::Duplicate;
    }
    if (terminal(value.state)) {
        record->state = value.state;
        record->terminal_fill = value.cumulative_fill;
        record->cancel_pending = false;
        if (record->filled > value.cumulative_fill || record->reported_fill > value.cumulative_fill) {
            return conflict(record);
        }
    } else if (value.state == OrderState::Unknown) {
        record->uncertain = true;
        recovery_latched_ = true;
        record->state = OrderState::Unknown;
    } else if (record->filled > 0 || record->reported_fill > 0) {
        record->state = record->filled == record->request.quantity ? OrderState::Filled : OrderState::PartFilled;
        if (record->state == OrderState::Filled) {
            record->terminal_fill = record->filled;
        }
    } else if (record->state != OrderState::Working || value.state != OrderState::PendingSubmit) {
        record->state = value.state;
    }
    return Result::Applied;
}

Result OrderLedger::fill(const TradeFill& value) {
    check_owner();
    if (value.key.account == 0 || value.key.account != value.order.account || value.key.exchange == 0 ||
        value.key.trading_day == 0 || value.key.scope == 0 || value.key.reference == 0 ||
        value.quantity <= 0 || value.quantity > max_quantity || value.price <= 0 || value.price > max_price) {
        recovery_latched_ = true;
        return Result::Invalid;
    }
    for (std::size_t index = 0; index < fill_count_; ++index) {
        if (fills_[index].key == value.key) {
            return fills_[index] == value ? Result::Duplicate : conflict(mutable_order(value.order));
        }
    }
    if (fill_count_ == fill_capacity) {
        return capacity_failure();
    }
    fills_[fill_count_++] = value;
    auto* record = mutable_order(value.order);
    const auto* leg = record == nullptr ? nullptr : intent(record->request.intent);
    if (leg == nullptr || leg->instrument != value.instrument || leg->side != value.side ||
        leg->open_close != value.open_close) {
        ++orphan_count_;
        halted_ = true;
        return Result::Unowned;
    }
    // 容量和字段上界确保总价量积 <= 1024 * 10^6 * 10^9 < int64上界。
    record->filled += value.quantity;
    record->fill_value += value.quantity * value.price;
    if (record->filled > record->request.quantity || record->submission == SubmitResult::NotSent ||
        (record->terminal_fill.has_value() && record->filled > *record->terminal_fill) ||
        exposure(record->request.intent).remaining < 0) {
        return conflict(record);
    }
    if (!terminal(record->state)) {
        record->state = record->filled == record->request.quantity ? OrderState::Filled : OrderState::PartFilled;
        if (record->state == OrderState::Filled) {
            record->terminal_fill = record->filled;
            record->cancel_pending = false;
        }
    }
    return Result::Applied;
}

void OrderLedger::require_recovery() {
    check_owner();
    recovery_latched_ = true;
}

std::size_t OrderLedger::order_count() const {
    check_owner();
    return order_count_;
}

std::size_t OrderLedger::fill_count() const {
    check_owner();
    return fill_count_;
}

std::size_t OrderLedger::orphan_count() const {
    check_owner();
    return orphan_count_;
}

std::size_t OrderLedger::overflow_count() const {
    check_owner();
    return overflow_count_;
}

const OrderRecord& OrderLedger::order_at(std::size_t index) const {
    check_owner();
    if (index >= order_count_) {
        throw std::out_of_range("订单索引越界");
    }
    return orders_[index];
}

const TradeFill& OrderLedger::fill_at(std::size_t index) const {
    check_owner();
    if (index >= fill_count_) {
        throw std::out_of_range("成交索引越界");
    }
    return fills_[index];
}

}
