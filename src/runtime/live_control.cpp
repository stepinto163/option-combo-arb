#include "option_arb/runtime/host.hpp"
#include <algorithm>
namespace option_arb::runtime {
// 单写者事件线程执行管理动作；受理与后续完成分开，退出不能绕过真实对账。
ControlReply LiveTrading::control(const ControlCommand &command, MonoNs now) {
    const auto reject = [&](ControlMessage message) {
        return ControlReply{command.id, ControlResult::Rejected, message};
    };
    // 桥接层校验实例；核心再次用事件时间及周期拒绝排队后过期的操作。
    if (now > command.deadline)
        return reject(ControlMessage::Expired);
    if (!status_.startup_verified || status_.complete || failed_ || router_.halted() ||
        ledger().gate() != Gate::Trading)
        return reject(ControlMessage::NotReady);
    if (command.cycle != cycle())
        return reject(ControlMessage::StaleCycle);
    if (pending_control_.id)
        return reject(ControlMessage::Busy);
    // 暂停不撤销风险许可，否则会把旧仓补齐误变成人工退出。
    if (command.action == ControlAction::Pause || command.action == ControlAction::Resume) {
        if (command.action == ControlAction::Resume && stopping_)
            return reject(ControlMessage::Stopping);
        openings_paused_ = command.action == ControlAction::Pause;
        if (engine_)
            engine_->pause_openings(openings_paused_);
        return {command.id, ControlResult::Completed,
                openings_paused_ ? ControlMessage::Paused : ControlMessage::Resumed};
    }
    if (command.action != ControlAction::Cancel && command.action != ControlAction::Exit)
        return reject(ControlMessage::NotReady);
    // 固定受理瞬间的委托集合；之后策略正常补报不能使本次撤单永远不结束。
    control_target_count_ = 0;
    for (std::size_t index = 0; index < ledger().order_count(); ++index) {
        const auto &order = ledger().order_at(index);
        if (!terminal(order.state))
            control_targets_[control_target_count_++] = order.request.key;
    }
    pending_control_ = command;
    openings_paused_ = true;
    if (engine_)
        engine_->pause_openings(true);
    if (command.action == ControlAction::Cancel) {
        if (engine_)
            engine_->cancel_active_orders(now);
        else
            for (std::size_t i = 0; i < control_target_count_; ++i) {
                active_ = control_targets_[i];
                cancel_active(now);
                phase_ = Phase::Canceling;
            }
    } else {
        stopping_ = true;
        openings_paused_ = true;
        if (engine_) {
            engine_->pause_openings(true);
            engine_->request_exit(now);
        } else if (control_target_count_)
            cancel_active(now);
        else if (positions() == Quantities{}) {
            phase_ = Phase::Flat;
            proof_ready_ = false;
        }
    }
    return {command.id, ControlResult::Executing, ControlMessage::Pending};
}
// 仅由状态机推进后调用；终态回执和受理回执分开，部分完成仍保持执行中。
std::optional<ControlReply> LiveTrading::control_progress() {
    if (!pending_control_.id)
        return std::nullopt;
    ControlReply reply{pending_control_.id, ControlResult::Executing, ControlMessage::Pending};
    if (failed_ || router_.halted() || ledger().gate() == Gate::Halted) {
        reply.result = ControlResult::Failed;
        reply.message = ControlMessage::Fault;
    } else if (pending_control_.action == ControlAction::Exit) {
        // complete只能由独立订单、成交、持仓和资金核对设置，本地零仓不够。
        if (!status_.complete || positions() != Quantities{})
            return std::nullopt;
        reply.result = ControlResult::Completed;
        reply.message = ControlMessage::FlatVerified;
    } else {
        // 满成委托缺独立成交时，账本门禁阻止撤单提前报告完成。
        if (ledger().gate() != Gate::Trading)
            return std::nullopt;
        for (std::size_t i = 0; i < control_target_count_; ++i) {
            const auto *order = ledger().order(control_targets_[i]);
            if (!order || !terminal(order->state))
                return std::nullopt;
        }
        reply.result = ControlResult::Completed;
        reply.message = ControlMessage::OrdersTerminal;
    }
    pending_control_ = {};
    return reply;
}
// 展示状态仅复制本核心所有的仓位和订单，不查询柜台、不接管其他账户仓位。
ManagementSnapshot LiveTrading::management_snapshot() const {
    ManagementSnapshot snapshot = funds_snapshot_;
    snapshot.finished = status_.complete;
    snapshot.trading_day = session_.trading_day();
    snapshot.funds_current = proof_ready_ && verified_generation_ == session_.account_generation();
    snapshot.ready = status_.startup_verified && !status_.complete && !failed_ && !router_.halted() &&
                     ledger().gate() == Gate::Trading;
    snapshot.cycle = cycle();
    snapshot.paused = openings_paused_;
    snapshot.positions = positions();
    snapshot.orders = status_.orders;
    snapshot.fills = status_.fills;
    snapshot.verifications = status_.verifications;
    for (std::size_t i = 0; i < ledger().order_count(); ++i)
        snapshot.active_orders += !terminal(ledger().order_at(i).state);
    for (std::size_t index = 0; index < ledger().fill_count(); ++index) {
        const auto &fill = ledger().fill_at(index);
        for (std::size_t leg = 0; leg < config_.instruments.size(); ++leg) {
            if (fill.instrument == instruments_[leg] && fill.open_close == OpenClose::Open)
                snapshot.average_prices[leg] =
                    static_cast<double>(fill.price) / config_.instruments[leg].spec.price_scale;
        }
    }
    return snapshot;
}
ControlReply RuntimeHost::control(const ControlCommand &command, MonoNs now) {
    if (!config_.management_enabled || !trading_)
        return {command.id, ControlResult::Rejected, ControlMessage::NotReady};
    return trading_->control(command, std::max(now, event_time_));
}
std::optional<ControlReply> RuntimeHost::control_progress() {
    return trading_ ? trading_->control_progress() : std::nullopt;
}
ManagementSnapshot RuntimeHost::management_snapshot() const {
    return trading_ ? trading_->management_snapshot() : ManagementSnapshot{};
}
} // namespace option_arb::runtime
