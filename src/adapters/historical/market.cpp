#include "option_arb/adapters/historical/market.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
namespace option_arb::historical {
Market::Market(MonoNs latency, bool probabilistic, ProbabilityPolicy probability, CapitalPolicy policy,
               const std::filesystem::path &output, int first_strike, std::int64_t future_fee, std::int64_t option_fee)
    : capital(policy, output, first_strike), latency_(latency), probabilistic_(probabilistic), matcher_(probability),
      future_fee_(future_fee), option_fee_(option_fee) {}
void Market::set_time(SessionTime time) {
    if (time.mono_ns < time_.mono_ns)
        throw std::logic_error("历史市场时钟不能倒退");
    time_ = time;
}
void Market::emit_order(const RestingReplayOrder &resting, OrderState state) {
    ExecutionEvent event;
    event.channel = id();
    event.kind = ExecutionEventKind::Order;
    event.order = resting.order.request.key;
    event.update = {event.order, state, resting.order.request.quantity, resting.filled,
                    terminal(state) ? std::optional<Quantity>(resting.order.request.quantity - resting.filled)
                                    : std::nullopt};
    events_.push_back(event);
}
SubmitResult Market::submit(const OutboundOrder &order) {
    if (!time_.mono_ns || order.request.key.account != account() || order.request.quantity <= 0 ||
        order.request.limit_price <= 0 || orders_.size() >= order_capacity ||
        std::any_of(orders_.begin(), orders_.end(),
                    [&](const auto &o) { return o.order.request.key == order.request.key; }))
        return SubmitResult::NotSent;
    orders_.push_back({order, time_.mono_ns + latency_, 0, 0, true});
    acknowledged_.push_back(false);
    return SubmitResult::AcceptedLocally;
}
SubmitResult Market::cancel(OrderKey key) {
    for (auto &order : orders_)
        if (order.order.request.key == key) {
            if (order.active && !order.cancel_at)
                order.cancel_at = time_.mono_ns + latency_;
            return SubmitResult::AcceptedLocally;
        }
    return SubmitResult::NotSent;
}
void Market::reset_session() {
    if (!events_.empty() || std::any_of(orders_.begin(), orders_.end(), [](const auto &o) { return o.active; }) ||
        std::any_of(costs_.begin(), costs_.end(),
                    [](const auto &p) { return p.second.quantity || p.second.cost_cents; }))
        throw std::runtime_error("历史市场不能重置未归零或未投递完回报的会话");
    orders_.clear();
    acknowledged_.clear();
    fills_.clear();
    positions_.clear();
}
MonoNs Market::next_cancel() const {
    auto next = std::numeric_limits<MonoNs>::max();
    for (const auto &order : orders_)
        if (order.active && order.cancel_at)
            next = std::min(next, order.cancel_at);
    return next;
}
MonoNs Market::next_arrival() const {
    auto next = std::numeric_limits<MonoNs>::max();
    if (probabilistic_)
        for (const auto &order : orders_)
            if (order.active && !order.arrival_processed)
                next = std::min(next, order.eligible_at);
    return next;
}
void Market::acknowledge_cancels() {
    // 本地接受与柜台受理分开；到达虚拟柜台之前不能收到Working回报。
    for (std::size_t i = 0; i < orders_.size(); ++i)
        if (!acknowledged_[i] && orders_[i].eligible_at <= time_.mono_ns) {
            acknowledged_[i] = true;
            emit_order(orders_[i], OrderState::Working);
        }
    for (auto &order : orders_)
        if (order.active && order.cancel_at && order.cancel_at <= time_.mono_ns) {
            order.active = false;
            emit_order(order, OrderState::Canceled);
        }
}
// 模拟柜台独立维护成本、今次成交和账户资金，核对时不复制策略的持仓。
void Market::apply_fill(const TradeFill &fill) {
    if (fills_.size() >= fill_capacity)
        throw std::runtime_error("模拟市场成交身份容量耗尽");
    auto &position = costs_[fill.instrument];
    const auto multiplier = fill.instrument == 1 ? 200 : 100;
    const auto amount = fill.price * multiplier * 10 * fill.quantity;
    std::int64_t realized = 0;
    if (fill.open_close == OpenClose::Open) {
        if (position.quantity && ((position.quantity > 0) != (fill.side == Side::Buy)))
            throw std::runtime_error("历史市场开仓方向冲突");
        position.quantity += fill.side == Side::Buy ? fill.quantity : -fill.quantity;
        position.cost_cents += amount;
    } else {
        if (std::abs(position.quantity) < fill.quantity || ((position.quantity > 0) == (fill.side == Side::Buy)))
            throw std::runtime_error("历史市场超额平仓");
        const auto basis = position.cost_cents * fill.quantity / std::abs(position.quantity);
        realized = position.quantity > 0 ? amount - basis : basis - amount;
        position.quantity += fill.side == Side::Buy ? fill.quantity : -fill.quantity;
        position.cost_cents -= basis;
    }
    const auto fee =
        capital.policy.enabled ? capital.fee(fill) : fill.quantity * (fill.instrument == 1 ? future_fee_ : option_fee_);
    if (capital.policy.enabled)
        capital.on_fill(fill, fee);
    gross_ += realized;
    fees_ += fee;
    positions_[{static_cast<std::size_t>((fill.order.reference >> 32) ? (fill.order.reference >> 32) - 1 : 0),
                fill.instrument}] += fill.side == Side::Buy ? fill.quantity : -fill.quantity;
    fills_.push_back({fill, fee, realized});
    ExecutionEvent event;
    event.channel = id();
    event.kind = ExecutionEventKind::Fill;
    event.order = fill.order;
    event.fill = fill;
    events_.push_back(event);
}
void Market::collect_probability(const std::map<InstrumentId, Book> &known,
                                 const std::map<InstrumentId, Book> &future) {
    for (auto &resting : orders_) {
        const auto &order = resting.order;
        const auto found = known.find(order.instrument);
        if (!resting.active || time_.mono_ns < resting.eligible_at || found == known.end() ||
            resting.last_attempt_book_ns == found->second.received_ns)
            continue;
        const auto right = future.find(order.instrument);
        const auto *next = right == future.end() ? nullptr : &right->second;
        for (const auto &evidence : matcher_.attempt(found->second, next, resting, time_.mono_ns)) {
            if (observe_probability)
                observe_probability(order, found->second, next, evidence);
            if (evidence.filled)
                apply_fill({{1, 1, time_.trading_day, order.request.key.session, ++trade_sequence_},
                            order.request.key,
                            order.instrument,
                            order.side,
                            order.open_close,
                            evidence.filled,
                            evidence.price});
        }
    }
}
void Market::match(const std::vector<Book> &batch, const std::map<InstrumentId, Book> &known, const Feed &feed) {
    std::vector<Quantity> previous;
    for (const auto &order : orders_)
        previous.push_back(order.filled);
    if (probabilistic_)
        collect_probability(known, feed.future_quotes());
    else
        for (const auto &book : batch)
            for (const auto &matched : match_next_quote(book, time_.mono_ns, orders_, matcher_.policy().depth_limit)) {
                const auto &order = orders_[matched.order_index].order;
                apply_fill({{1, 1, time_.trading_day, order.request.key.session, ++trade_sequence_},
                            order.request.key,
                            order.instrument,
                            order.side,
                            order.open_close,
                            matched.quantity,
                            matched.price});
            }
    // 统一Order/Fill回报在全部撮合结束后投递；策略同步反应产生的新单留待下一事件。
    for (std::size_t i = 0; i < orders_.size(); ++i) {
        const auto &order = orders_[i];
        if (order.filled != previous[i])
            emit_order(order, order.active ? OrderState::PartFilled
                                           : (order.filled == order.order.request.quantity ? OrderState::Filled
                                                                                           : OrderState::Canceled));
    }
}
std::vector<ExecutionEvent> Market::take_events() {
    auto events = std::move(events_);
    events_.clear();
    return events;
}
const AccountedFill &Market::accounting(TradeKey key) const {
    for (const auto &fill : fills_)
        if (fill.fill.key == key)
            return fill;
    throw std::logic_error("历史市场成交记账缺失");
}
Quantities Market::positions(std::size_t owner, const ComboSpec &spec) const {
    Quantities result{};
    for (std::size_t leg = 0; leg < 3; ++leg) {
        const auto found = positions_.find({owner, spec.contracts[leg].spec.instrument});
        if (found != positions_.end())
            result[leg] = found->second;
    }
    return result;
}
// 全账户级逐笔核验；保留未平与在途的真实状态，不以“程序跑完”冒充归零。
void Market::audit(const OrderLedger &ledger) const {
    if (ledger.order_count() != orders_.size() || ledger.fill_count() != fills_.size() ||
        ledger.gate() != Gate::Trading)
        throw std::runtime_error("历史柜台与策略订单/成交数量或门禁不一致");
    std::map<InstrumentId, Quantity> actual_positions;
    for (const auto &fill : fills_) {
        bool found = false;
        for (std::size_t i = 0; i < ledger.fill_count(); ++i)
            if (ledger.fill_at(i) == fill.fill) {
                found = true;
                break;
            }
        if (!found)
            throw std::runtime_error("历史柜台逐笔成交与策略不一致");
        actual_positions[fill.fill.instrument] +=
            fill.fill.side == Side::Buy ? fill.fill.quantity : -fill.fill.quantity;
    }
    for (const auto &order : orders_) {
        const auto *local = ledger.order(order.order.request.key);
        if (!local || local->request != order.order.request || local->filled != order.filled ||
            local->reported_fill != order.filled || terminal(local->state) == order.active ||
            ledger.reserved(*local) != (order.active ? order.order.request.quantity - order.filled : 0))
            throw std::runtime_error("历史柜台委托状态/数量/预占与策略不一致");
    }
    for (const auto &[instrument, position] : costs_)
        if (actual_positions[instrument] != position.quantity)
            throw std::runtime_error("历史柜台持仓和成交不一致");
    if (!capital.policy.enabled)
        return;
    const auto funds = capital.value(time_, orders_);
    if ((!std::isfinite(funds.equity) || !std::isfinite(funds.margin) || !std::isfinite(funds.frozen) ||
         funds.margin < 0 || funds.frozen < 0))
        throw std::runtime_error("历史柜台资金快照无效");
}
} // namespace option_arb::historical
