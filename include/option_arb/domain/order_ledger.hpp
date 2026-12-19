#pragma once

#include "option_arb/domain/types.hpp"
#include <array>
#include <thread>
#include <span>

namespace option_arb {

struct OrderRecord {
    OrderRequest request;
    OrderState state{OrderState::PendingSubmit};
    std::optional<SubmitResult> submission;
    Quantity filled{};
    Quantity reported_fill{};
    PriceUnits fill_value{};
    std::optional<Quantity> terminal_fill;
    bool cancel_pending{};
    bool uncertain{};
    bool conflict{};
};

// 当前用于离线及受控接入验收。构造表示空白离线会话，不是生产启动对账成功的证明。
// 所有读取及修改均由构造线程完成；固定容量到达后停止，不淘汰成交身份。
class OrderLedger final {
public:
    OrderLedger();
    OrderLedger(const OrderLedger&) = delete;
    OrderLedger& operator=(const OrderLedger&) = delete;
    Result add_intent(const LegIntent& intent);
    Result reserve(const OrderRequest& request);
    Result reserve_batch(std::span<const OrderRequest> requests);
    std::size_t intents_available() const;
    Result submit_result(OrderKey key, SubmitResult result);
    Result update(const OrderUpdate& update);
    Result fill(const TradeFill& fill);
    Result request_cancel(OrderKey key);
    Result cancel_failed(OrderKey key);
    void require_recovery();
    Gate gate() const;
    Exposure exposure(IntentId id) const;
    const OrderRecord* order(OrderKey key) const;
    const LegIntent* intent(IntentId id) const;
    std::size_t order_count() const;
    std::size_t fill_count() const;
    std::size_t orphan_count() const;
    std::size_t overflow_count() const;
    const OrderRecord& order_at(std::size_t index) const;
    const TradeFill& fill_at(std::size_t index) const;
    Quantity reserved(const OrderRecord& order) const;

private:
    void check_owner() const;
    OrderRecord* mutable_order(OrderKey key);
    Result capacity_failure();
    Result conflict(OrderRecord* order);
    std::thread::id owner_;
    std::array<LegIntent, intent_capacity> intents_{};
    std::array<OrderRecord, order_capacity> orders_{};
    std::array<TradeFill, fill_capacity> fills_{};
    std::size_t intent_count_{};
    std::size_t order_count_{};
    std::size_t fill_count_{};
    std::size_t orphan_count_{};
    std::size_t overflow_count_{};
    bool recovery_latched_{};
    bool halted_{};
};

}
