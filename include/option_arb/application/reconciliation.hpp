#pragma once
#include "option_arb/domain/order_ledger.hpp"
#include "option_arb/domain/pricing.hpp"
#include <string_view>
namespace option_arb {
// 柜台/SDK独立视图，不从策略账本反填。这里只恢复新启动时的空仓，未知旧仓明确阻止。
struct BrokerPosition {
    InstrumentId instrument{};
    Quantity long_today{}, long_history{}, short_today{}, short_history{}, frozen{};
    bool operator==(const BrokerPosition &) const = default;
};
struct BrokerSnapshot {
    std::uint64_t request{}, connection_epoch{}, generation{}, ledger_revision{}, cycle{};
    std::uint32_t account{}, trading_day{};
    MonoNs captured_ns{};
    bool orders_complete{}, trades_complete{}, positions_complete{}, funds_complete{}, stable{};
    double available{}, balance{}, margin{}, required_open_funds{};
    double equity{}, commission{}; // 独立SDK账户市值与手续费，不由策略损益反填。
    std::array<BrokerPosition, 3> positions{};
    std::size_t position_count{}, active_orders{}, order_count{}, trade_count{};
    std::array<OrderUpdate, order_capacity> orders{};
    std::array<TradeFill, fill_capacity> trades{};
};
class AccountReconciler;
class BrokerVerification final {
  public:
    const BrokerSnapshot &snapshot() const {
        return *snapshot_;
    }

  private:
    friend class AccountReconciler;
    explicit BrokerVerification(const BrokerSnapshot &snapshot) : snapshot_(&snapshot) {}
    const BrokerSnapshot *snapshot_;
};
// 证明仅在当前回调内使用，不保存裸指针；校验独立持仓、每笔委托和每笔成交。
class AccountReconciler final {
  public:
    static std::optional<BrokerVerification> verify(const BrokerSnapshot &snapshot, const OrderLedger &ledger,
                                                    std::span<const InstrumentId> instruments,
                                                    std::span<const Quantity> expected, std::uint32_t account,
                                                    std::uint32_t day, std::uint64_t epoch, std::uint64_t cycle,
                                                    std::uint64_t revision, MonoNs now);
};
} // namespace option_arb
