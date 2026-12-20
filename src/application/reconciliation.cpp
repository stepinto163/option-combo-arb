#include "option_arb/application/reconciliation.hpp"
#include <cmath>
#include <algorithm>
namespace option_arb {
std::optional<BrokerVerification> AccountReconciler::verify(const BrokerSnapshot &snapshot, const OrderLedger &ledger,
                                                            std::span<const InstrumentId> instruments,
                                                            std::span<const Quantity> expected, std::uint32_t account,
                                                            std::uint32_t day, std::uint64_t epoch, std::uint64_t cycle,
                                                            std::uint64_t revision, MonoNs now) {
    if (!account || !day || !epoch || snapshot.account != account || snapshot.trading_day != day ||
        snapshot.connection_epoch != epoch || snapshot.cycle != cycle || snapshot.ledger_revision != revision ||
        !snapshot.request || !snapshot.stable || !snapshot.orders_complete || !snapshot.trades_complete ||
        !snapshot.positions_complete || !snapshot.funds_complete || !snapshot.captured_ns ||
        now < snapshot.captured_ns || now - snapshot.captured_ns > 3'000'000'000ULL ||
        !std::isfinite(snapshot.available) || !std::isfinite(snapshot.balance) || !std::isfinite(snapshot.margin) ||
        snapshot.balance < 0 || snapshot.margin < 0 || snapshot.active_orders != 0 ||
        snapshot.order_count != ledger.order_count() || snapshot.trade_count != ledger.fill_count() ||
        snapshot.order_count > order_capacity || snapshot.trade_count > fill_capacity || instruments.empty() ||
        instruments.size() > 3 || instruments.size() != expected.size() ||
        snapshot.position_count != instruments.size() || ledger.gate() != Gate::Trading) {
        return std::nullopt;
    }
    // 净仓相等还不够：同方向真实总量、反向仓位和冻结量都要符合预期。
    for (std::size_t i = 0; i < instruments.size(); ++i) {
        const auto &p = snapshot.positions[i];
        if (!instruments[i] || expected[i] < -max_quantity || expected[i] > max_quantity ||
            p.instrument != instruments[i] || p.long_today < 0 || p.long_history < 0 || p.short_today < 0 ||
            p.short_history < 0 || p.long_today > max_quantity || p.long_history > max_quantity ||
            p.short_today > max_quantity || p.short_history > max_quantity || p.frozen != 0 ||
            p.long_today + p.long_history != std::max<Quantity>(expected[i], 0) ||
            p.short_today + p.short_history != std::max<Quantity>(-expected[i], 0)) {
            return std::nullopt;
        }
    }
    for (std::size_t i = 0; i < snapshot.order_count; ++i) {
        const auto &actual = snapshot.orders[i];
        const auto *local = ledger.order(actual.order);
        if (!local || !terminal(local->state) || actual.state != local->state ||
            actual.original_quantity != local->request.quantity || actual.cumulative_fill != local->filled ||
            local->reported_fill != local->filled || ledger.reserved(*local) != 0) {
            return std::nullopt;
        }
        for (std::size_t previous = 0; previous < i; ++previous) {
            if (snapshot.orders[previous].order == actual.order) {
                return std::nullopt;
            }
        }
    }
    for (std::size_t i = 0; i < snapshot.trade_count; ++i) {
        bool found = false;
        for (std::size_t j = 0; j < ledger.fill_count(); ++j) {
            if (snapshot.trades[i] == ledger.fill_at(j)) {
                found = true;
                break;
            }
        }
        if (!found) {
            return std::nullopt;
        }
        for (std::size_t previous = 0; previous < i; ++previous) {
            if (snapshot.trades[previous].key == snapshot.trades[i].key) {
                return std::nullopt;
            }
        }
    }
    return BrokerVerification(snapshot);
}
} // namespace option_arb
