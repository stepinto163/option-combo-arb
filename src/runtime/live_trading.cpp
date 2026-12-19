#include "option_arb/runtime/live_trading.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace option_arb::runtime {
LiveTrading::LiveTrading(const RuntimeConfig &config, Session &session, ExecutionRouter &router, RuntimeLog log,
                         MonoNs started)
    : config_(config), session_(session), router_(router), log_(std::move(log)), started_(started) {
    if (config_.mode == RunMode::Observe || config_.instruments.empty() || config_.instruments.size() > 3)
        throw std::invalid_argument("自动交易模式或合约数量无效");
    for (std::size_t i = 0; i < config_.instruments.size(); ++i)
        instruments_[i] = config_.instruments[i].spec.instrument;
    if (config_.mode == RunMode::PublicExecution) {
        execution_ledger_ = std::make_unique<OrderLedger>();
        const auto id = instruments_[0];
        if (execution_ledger_->add_intent({1, 1, config.account_id, id, Side::Buy, OpenClose::Open, 1}) !=
                Result::Applied ||
            execution_ledger_->add_intent({2, 1, config.account_id, id, Side::Sell, OpenClose::CloseToday, 1}) !=
                Result::Applied)
            throw std::runtime_error("自动测试意图初始化失败");
    } else {
        const auto spec = session_.combo_spec();
        if (!spec)
            throw std::runtime_error("服务器尚无完整有效的中金所三腿元数据与价格边界");
        QuotePolicy quotes{2'000'000'000ULL, 500'000'000ULL, 500'000'000ULL, max_price};
        quotes.market_data_mode = MarketDataMode::PublicTestLevel1;
        quotes.depth_limit = 1;
        quotes.feeds.fill({101, 1});
        ExecutionPolicy policy{};
        policy.acknowledgement = SimulationChoice::BrokerReconciled;
        policy.limit_policy = LimitPolicy::TopOfBookOnly;
        policy.version = 1;
        policy.open_threshold = config.open_threshold;
        policy.repair_threshold = 0;
        policy.exit_threshold = config.exit_threshold;
        // 文件用指数点，通道用自身整数尺度；不能直接把回放的0.1点单位用于实盘。
        if (config.strategy) {
            const auto price_scale = spec->contracts[0].spec.price_scale;
            policy.open_threshold = StrategyConfig::scale(config.strategy->open_threshold, price_scale);
            policy.repair_threshold = StrategyConfig::scale(config.strategy->repair_threshold, price_scale);
            policy.exit_threshold = StrategyConfig::scale(config.strategy->exit_thresholds[0], price_scale);
        }
        policy.opening_timeout = 5'000'000'000ULL;
        policy.observation_timeout = 2'000'000'000ULL;
        policy.cancel_timeout = 5'000'000'000ULL;
        policy.exit_timeout = 5'000'000'000ULL;
        policy.verification_timeout = 5'000'000'000ULL;
        policy.max_repairs = 1;
        policy.max_close_rounds = 2;
        policy.submit_budget = 12;
        policy.cancel_budget = 12;
        engine_ = std::make_unique<ComboEngine>(*spec, quotes, policy, config.account_id, 1,
                                                static_cast<TradingPort &>(*this));
    }
    openings_paused_ = config_.terminal_control;
    if (engine_)
        engine_->set_observing(openings_paused_);
    trace("state=awaiting_broker_reconciliation");
}
const OrderLedger &LiveTrading::ledger() const { return engine_ ? engine_->ledger() : *execution_ledger_; }
Quantities LiveTrading::positions() const {
    if (engine_)
        return engine_->positions();
    Quantities result{};
    for (std::size_t i = 0; i < ledger().fill_count(); ++i) {
        const auto &f = ledger().fill_at(i);
        result[0] += f.side == Side::Buy ? f.quantity : -f.quantity;
    }
    return result;
}
std::uint64_t LiveTrading::cycle() const { return engine_ ? engine_->cycle() : 1; }
std::uint64_t LiveTrading::revision() const { return engine_ ? engine_->revision() : revision_; }
void LiveTrading::trace(const std::string &detail) {
    if (log_)
        log_("INFO service=option_arb_live component=trading mode=" + std::string(name(config_.mode)) + " " + detail);
}
bool LiveTrading::funds_ready(MonoNs now) const {
    return proof_ready_ && verified_generation_ == session_.account_generation() && now >= verified_at_ &&
           now - verified_at_ <= 2'000'000'000ULL && std::isfinite(required_funds_) && required_funds_ > 0 &&
           available_ >= std::max(config_.min_available, required_funds_ + 1000.0);
}
void LiveTrading::on_book(const Book &book, MonoNs now) {
    if (engine_) {
        engine_->authorize_open(!stopping_ && funds_ready(now), now);
        engine_->on_book(book, now);
    } else if (book.instrument == instruments_[0])
        quote_ = book;
}
void LiveTrading::on_execution(const ExecutionEvent &event, MonoNs now) {
    if (event.kind == ExecutionEventKind::Fault || !router_.accepts(event.channel, event.order))
        throw std::runtime_error("执行回报不明或来源错误");
    Result applied = Result::Invalid;
    if (event.kind == ExecutionEventKind::Order)
        applied = engine_ ? engine_->on_update(event.update, now) : execution_ledger_->update(event.update);
    else if (event.kind == ExecutionEventKind::Fill)
        applied = engine_ ? engine_->on_fill(event.fill, now) : execution_ledger_->fill(event.fill);
    else if (event.kind == ExecutionEventKind::CancelRejected) {
        if (engine_)
            engine_->on_cancel_failure(event.order, now);
        else
            execution_ledger_->cancel_failed(event.order);
        throw std::runtime_error("撤单被拒，保留未决记录");
    }
    if (applied == Result::Applied) {
        ++revision_;
        if (event.kind == ExecutionEventKind::Fill)
            ++status_.fills;
    }
    if (applied != Result::Applied && applied != Result::Duplicate && applied != Result::Stale)
        throw std::runtime_error("真实订单或成交与本地账本冲突");
    if (ledger().gate() == Gate::Halted)
        throw std::runtime_error("账本已暂停");
    proof_ready_ = false;
    trace("event=" + std::string(event.kind == ExecutionEventKind::Fill ? "fill" : "order") +
          " reference=" + std::to_string(event.order.reference) + " quantity=" +
          std::to_string(event.kind == ExecutionEventKind::Fill ? event.fill.quantity : event.update.cumulative_fill) +
          " price_units=" + std::to_string(event.kind == ExecutionEventKind::Fill ? event.fill.price : 0));
}
bool LiveTrading::needs_snapshot() const {
    if (engine_)
        return !status_.startup_verified || engine_->state() == ComboState::Idle ||
               engine_->state() == ComboState::Holding || verification_requested_;
    return phase_ == Phase::Startup || phase_ == Phase::Canceled || phase_ == Phase::Holding || phase_ == Phase::Flat;
}
void LiveTrading::request_snapshot(MonoNs now) {
    if (pending_snapshot_ || now < next_snapshot_time_ || !needs_snapshot() || ledger().gate() != Gate::Trading)
        return;
    if (session_.request_snapshot(next_snapshot_, cycle(), revision())) {
        pending_snapshot_ = next_snapshot_++;
        requested_at_ = now;
    } else if (now - started_ > 5'000'000'000ULL)
        throw std::runtime_error("交易通道不支持真实对账或查询无法启动");
}
void LiveTrading::on_snapshot(const BrokerSnapshot &snapshot, MonoNs now) {
    if (snapshot.request != pending_snapshot_)
        return;
    pending_snapshot_ = 0;
    next_snapshot_time_ = now + 200'000'000ULL;
    if (snapshot.ledger_revision != revision() || snapshot.cycle != cycle() || !snapshot.stable ||
        snapshot.generation != session_.account_generation())
        return;
    const auto expected = positions();
    const auto proof = AccountReconciler::verify(snapshot, ledger(), {instruments_.data(), config_.instruments.size()},
                                                 {expected.data(), config_.instruments.size()}, config_.account_id,
                                                 session_.trading_day(), 1, cycle(), revision(), now);
    if (!proof)
        throw std::runtime_error("柜台订单/成交/持仓/资金对账不一致，拒绝继续开仓");
    ++status_.verifications;
    funds_snapshot_.funds_valid = true;
    funds_snapshot_.equity = snapshot.equity;
    funds_snapshot_.balance = snapshot.balance;
    funds_snapshot_.margin = snapshot.margin;
    funds_snapshot_.available = snapshot.available;
    funds_snapshot_.commission = snapshot.commission;
    funds_snapshot_.funds_generation = snapshot.generation;
    funds_snapshot_.funds_captured_ns = snapshot.captured_ns;
    funds_snapshot_.broker_positions = snapshot.positions;
    funds_snapshot_.broker_position_count = snapshot.position_count;
    available_ = snapshot.available;
    required_funds_ = snapshot.required_open_funds;
    verified_at_ = snapshot.captured_ns;
    verified_generation_ = snapshot.generation;
    proof_ready_ = true;
    if (engine_ && (!status_.startup_verified || verification_requested_)) {
        if (engine_->on_broker_verification(*proof, now) != Result::Applied)
            throw std::runtime_error("三腿策略拒绝过期对账证明");
        verification_requested_ = false;
    }
    status_.startup_verified = true;
    trace("state=reconciled revision=" + std::to_string(revision()) + " net=" + std::to_string(expected[0]) + "," +
          std::to_string(expected[1]) + "," + std::to_string(expected[2]) + " orders_checked=" +
          std::to_string(snapshot.order_count) + " trades_checked=" + std::to_string(snapshot.trade_count) +
          " funds_sufficient=" + std::to_string(funds_ready(now)));
    if (expected == Quantities{} &&
        ((!engine_ && phase_ == Phase::Flat) ||
         (engine_ && engine_->state() == ComboState::Idle && (engine_->cycle() > 0 || stopping_)))) {
        status_.complete = true;
        phase_ = Phase::Complete;
    }
}
void LiveTrading::place(Side side, OpenClose offset, PriceUnits desired, MonoNs now) {
    if (status_.orders >= 4 || (offset == OpenClose::Open && !funds_ready(now)))
        throw std::runtime_error("自动测试报单预算或资金门禁拒绝");
    auto price = session_.bounded_price(instruments_[0], desired);
    if (!price)
        throw std::runtime_error("无法确认真实涨跌停价格边界");
    active_ = {config_.account_id, 1, ledger().order_count() + 1};
    const OutboundOrder order{
        {active_, offset == OpenClose::Open ? 1ULL : 2ULL, *price, 1}, instruments_[0], side, offset};
    if (execution_ledger_->reserve(order.request) != Result::Applied)
        throw std::runtime_error("报单预占失败");
    const auto result = router_.submit(order, {});
    execution_ledger_->submit_result(active_, result);
    ++revision_;
    ++status_.orders;
    proof_ready_ = false;
    phase_started_ = now;
    trace("action=submit reference=" + std::to_string(active_.reference) + " side=" +
          (side == Side::Buy ? "buy" : "sell") + " offset=" + (offset == OpenClose::Open ? "open" : "close_today") +
          " lots=1 price_units=" + std::to_string(*price) +
          " local_result=" + std::to_string(static_cast<int>(result)));
    if (result != SubmitResult::AcceptedLocally)
        throw std::runtime_error("提交失败或结果不明，禁止重发");
}
void LiveTrading::cancel_active(MonoNs now) {
    if (execution_ledger_->request_cancel(active_) != Result::Applied)
        return;
    const auto result = router_.cancel(active_, {});
    ++status_.cancels;
    ++revision_;
    proof_ready_ = false;
    phase_started_ = now; // 撤单等待从实际撤单时刻起算，不能沿用挂单计时。
    trace("action=cancel reference=" + std::to_string(active_.reference));
    if (result != SubmitResult::AcceptedLocally)
        throw std::runtime_error("撤单结果不明");
}
void LiveTrading::advance_execution(MonoNs now) {
    if (ledger().gate() != Gate::Trading)
        return;
    const auto *order = ledger().order(active_);
    // 总时限到达后先撤尚未终态的开仓单；平仓单仍按自己的等待周期处理。
    if (stopping_ && order && !terminal(order->state) && !order->cancel_pending &&
        (phase_ == Phase::Passive || phase_ == Phase::Opening)) {
        cancel_active(now);
        phase_ = Phase::Canceling;
    }
    if (order && (phase_ == Phase::Passive || phase_ == Phase::Canceling || phase_ == Phase::Opening ||
                  phase_ == Phase::Closing)) {
        if (order->state == OrderState::Rejected)
            throw std::runtime_error("自动测试订单遭拒");
        if (order->filled == 1) {
            phase_ = positions()[0] == 0 ? Phase::Flat : Phase::Holding;
            proof_ready_ = false;
        } else if (order->state == OrderState::Canceled) {
            // 平仓单撤掉不等于仓位归零；有仓位只能回到持仓核对，不能重新开仓。
            phase_ = positions()[0] != 0 ? Phase::Holding : (stopping_ ? Phase::Flat : Phase::Canceled);
            proof_ready_ = false;
        } else if (phase_ == Phase::Passive && order->state == OrderState::Working && !config_.terminal_control) {
            cancel_active(now);
            phase_ = Phase::Canceling;
        } else if ((!openings_paused_ || stopping_ || order->cancel_pending) && now - phase_started_ >
                   (!order->cancel_pending && config_.terminal_control ? 30'000'000'000ULL : 8'000'000'000ULL)) {
            if (!order->cancel_pending) {
                cancel_active(now);
                stopping_ = true;
            } else
                throw std::runtime_error("撤单回报超时，保持未决记录");
        }
    }
    if (openings_paused_ && !stopping_)
        return;
    if (!quote_ || !quote_->bid_count || !quote_->ask_count || quote_->bids[0].quantity < 1 ||
        quote_->asks[0].quantity < 1 || now < quote_->received_ns || now - quote_->received_ns > 2'000'000'000ULL ||
        quote_->bids[0].price > quote_->asks[0].price)
        return;
    const auto tick = config_.instruments[0].spec.tick_size;
    if ((phase_ == Phase::Startup || phase_ == Phase::Canceled) && stopping_) {
        phase_ = Phase::Flat;
        proof_ready_ = false;
        return;
    }
    if ((phase_ == Phase::Startup || phase_ == Phase::Canceled) && !openings_paused_ && funds_ready(now)) {
        const bool passive = phase_ == Phase::Startup;
        place(Side::Buy, OpenClose::Open,
              passive ? quote_->bids[0].price - 20 * tick : quote_->asks[0].price + 2 * tick, now);
        phase_ = passive ? Phase::Passive : Phase::Opening;
    } else if (phase_ == Phase::Holding && (!config_.terminal_control || stopping_) && proof_ready_ &&
               verified_generation_ == session_.account_generation() && now >= verified_at_ &&
               now - verified_at_ <= 2'000'000'000ULL) {
        place(Side::Sell, OpenClose::CloseToday, quote_->bids[0].price - 2 * tick, now);
        phase_ = Phase::Closing;
    }
}
void LiveTrading::advance(MonoNs now) {
    if (now < started_)
        throw std::logic_error("自动执行单调时间倒退");
    if (status_.complete)
        return;
    if (failed_ || router_.halted())
        throw std::runtime_error("策略或通道已进入恢复状态");
    if (pending_snapshot_ && now - requested_at_ > 5'000'000'000ULL)
        throw std::runtime_error("真实对账查询超时");
    if (now - started_ > static_cast<MonoNs>(config_.trading_seconds) * 1'000'000'000ULL) {
        if (!stopping_ && engine_)
            engine_->request_exit(now);
        stopping_ = true;
    }
    if (now - started_ > (static_cast<MonoNs>(config_.trading_seconds) + 15) * 1'000'000'000ULL)
        throw std::runtime_error("自动测试未归零，保留未决记录并停止");
    if (engine_) {
        engine_->authorize_open(!stopping_ && funds_ready(now), now);
        engine_->advance(now);
    } else
        advance_execution(now);
    request_snapshot(now);
}
bool LiveTrading::can_submit(std::size_t count, const ActionContext &context) noexcept {
    // 整批预检一次并预留额度；回报不得同步重入，不能在三腿之间再做异步资金查询。
    const bool closing = engine_ && engine_->state() == ComboState::Closing;
    if (count > 12 - status_.orders || (!closing && (!funds_ready(context.time) || stopping_)) ||
        !router_.can_submit(count, context))
        return false;
    batch_remaining_ = static_cast<unsigned>(count);
    return true;
}
SubmitResult LiveTrading::submit(const OutboundOrder &order, const ActionContext &context) {
    if (!batch_remaining_)
        return SubmitResult::NotSent;
    --batch_remaining_;
    ++status_.orders;
    proof_ready_ = false;
    auto result = router_.submit(order, context);
    trace("action=strategy_submit reference=" + std::to_string(order.request.key.reference) +
          " instrument=" + std::to_string(order.instrument) + " quantity=" + std::to_string(order.request.quantity) +
          " price_units=" + std::to_string(order.request.limit_price));
    return result;
}
SubmitResult LiveTrading::cancel(OrderKey key, const ActionContext &context) {
    ++status_.cancels;
    return router_.cancel(key, context);
}
void LiveTrading::cancel_known_orders() {
    // 异常退出只尝试撤本次已归属在途，不对全账户撤单，也不猜测仓位自动补发。
    for (std::size_t i = 0; i < ledger().order_count(); ++i) {
        const auto &order = ledger().order_at(i);
        if (!terminal(order.state) && !order.cancel_pending && status_.cancels < 12) {
            ++status_.cancels;
            (void)router_.cancel(order.request.key, {});
        }
    }
}
} // namespace option_arb::runtime
