#include "option_arb/runtime/live_trading.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace option_arb::runtime {
// 实盘编排：按 RunMode 构造三腿引擎或公共测试单腿账本，二者互斥。
LiveTrading::LiveTrading(const RuntimeConfig &config, Session &session, ExecutionRouter &router, RuntimeLog log,
                         MonoNs started)
    : config_(config), session_(session), router_(router), log_(std::move(log)), started_(started) {
    // 观察模式不建交易编排；合约数 1 到 3，超过三腿的组合规格未定义。
    if (config_.mode == RunMode::Observe || config_.instruments.empty() || config_.instruments.size() > 3)
        throw std::invalid_argument("自动交易模式或合约数量无效");
    for (std::size_t i = 0; i < config_.instruments.size(); ++i)
        instruments_[i] = config_.instruments[i].spec.instrument;
    // PublicExecution 是有界的公共测试：单合约单手，验证报撤单与归零，不作为策略收益证据。
    if (config_.mode == RunMode::PublicExecution) {
        execution_ledger_ = std::make_unique<OrderLedger>();
        const auto id = instruments_[0];
        // 预置开/平两个意图，使账本能区分开仓与平今的费用和持仓方向。
        if (execution_ledger_->add_intent({1, 1, config.account_id, id, Side::Buy, OpenClose::Open, 1}) !=
                Result::Applied ||
            execution_ledger_->add_intent({2, 1, config.account_id, id, Side::Sell, OpenClose::CloseToday, 1}) !=
                Result::Applied)
            throw std::runtime_error("自动测试意图初始化失败");
    } else {
        // 策略模式必须从柜台拿到完整三腿元数据，拿不到就拒绝启动，不用静态配置凑合。
        const auto spec = session_.combo_spec();
        if (!spec)
            throw std::runtime_error("服务器尚无完整有效的中金所三腿元数据与价格边界");
        // QuotePolicy 的时间与价格参数在此固定；深度 1 对应易达前置一档行情。
        QuotePolicy quotes{2'000'000'000ULL, 500'000'000ULL, 500'000'000ULL, max_price};
        quotes.market_data_mode = MarketDataMode::PublicTestLevel1;
        // PublicTestLevel1 明确声明一档能力，禁止把易达行情冒充 Level-2 五档。
        quotes.depth_limit = 1;
        quotes.feeds.fill({101, 1});
        ExecutionPolicy policy{};
        // BrokerReconciled：只有柜台对账证明通过才允许开仓，本地接口接受不等于成交。
        policy.acknowledgement = SimulationChoice::BrokerReconciled;
        // TopOfBookOnly：信号与下单都只用一档，与易达能力边界一致。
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
        // 五类超时统一 5 秒（观察 2 秒）：虚拟单调时钟，不受系统时间跳变影响。
        policy.opening_timeout = 5'000'000'000ULL;
        policy.observation_timeout = 2'000'000'000ULL;
        policy.cancel_timeout = 5'000'000'000ULL;
        policy.exit_timeout = 5'000'000'000ULL;
        policy.verification_timeout = 5'000'000'000ULL;
        // max_repairs=1、max_close_rounds=2、报单与撤单预算 12：公共测试的有界行为上限。
        policy.max_repairs = 1;
        policy.max_close_rounds = 2;
        policy.submit_budget = 12;
        policy.cancel_budget = 12;
        engine_ = std::make_unique<ComboEngine>(*spec, quotes, policy, config.account_id, 1,
                                                static_cast<TradingPort &>(*this));
    }
    // 终端控制开启时默认暂停开仓，由桌面终端显式放行。
    openings_paused_ = config_.terminal_control;
    if (engine_)
        engine_->set_observing(openings_paused_);
    // 初始状态等待柜台对账，不预先授权开仓。
    trace("state=awaiting_broker_reconciliation");
}
// 账本来源随模式切换：策略模式用引擎内账本，公共测试用独立账本。
const OrderLedger &LiveTrading::ledger() const { return engine_ ? engine_->ledger() : *execution_ledger_; }
// 非策略模式只按成交累加首腿净头寸；组合模式由引擎按三腿方向折算。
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
// 结构化日志走 RuntimeLog 到 AsyncLog 专用线程；队列满显式失败，绝不回退行情线程同步 I/O。
void LiveTrading::trace(const std::string &detail) {
    if (log_)
        // 统一 key=value 格式：service、component、mode 加 detail，便于终端与运维按字段解析。
        log_("INFO service=option_arb_live component=trading mode=" + std::string(name(config_.mode)) + " " + detail);
}
// 资金门禁六要件：有对账证明、代际未变、时间未倒退、2 秒内、所需资金有效且为正、可用资金足够。
bool LiveTrading::funds_ready(MonoNs now) const {
    return proof_ready_ && verified_generation_ == session_.account_generation() && now >= verified_at_ &&
           now - verified_at_ <= 2'000'000'000ULL && std::isfinite(required_funds_) && required_funds_ > 0 &&
           // required_funds_ 加 1000.0 是保守缓冲；可用资金口径须与柜台一致（含持仓亏损扣减）。
           available_ >= std::max(config_.min_available, required_funds_ + 1000.0);
}
// 热路径：只做授权位与引擎转发，禁止在此加同步 I/O 或逐笔日志。
void LiveTrading::on_book(const Book &book, MonoNs now) {
    if (engine_) {
        engine_->authorize_open(!stopping_ && funds_ready(now), now);
        engine_->on_book(book, now);
    // 公共测试模式缓存首腿一档盘口，供状态推进时决定报单价。
    } else if (book.instrument == instruments_[0])
        quote_ = book;
}
// 回报入口：先判故障与路由归属，再按事件类型落到引擎或独立账本。
void LiveTrading::on_execution(const ExecutionEvent &event, MonoNs now) {
    // 任何无法归属当前路由的回报都视为致命错误，禁止当作本策略成交。
    if (event.kind == ExecutionEventKind::Fault || !router_.accepts(event.channel, event.order))
        throw std::runtime_error("执行回报不明或来源错误");
    Result applied = Result::Invalid;
    if (event.kind == ExecutionEventKind::Order)
        applied = engine_ ? engine_->on_update(event.update, now) : execution_ledger_->update(event.update);
    else if (event.kind == ExecutionEventKind::Fill)
        applied = engine_ ? engine_->on_fill(event.fill, now) : execution_ledger_->fill(event.fill);
    // 撤单被拒保留未决记录并抛出：手册明确撤单失败回报不可作为策略依赖。
    else if (event.kind == ExecutionEventKind::CancelRejected) {
        if (engine_)
            engine_->on_cancel_failure(event.order, now);
        else
            execution_ledger_->cancel_failed(event.order);
        throw std::runtime_error("撤单被拒，保留未决记录");
    }
    // 只有 Applied 才推进 revision；Duplicate 与 Stale 属正常重放，不算冲突。
    if (applied == Result::Applied) {
        ++revision_;
        if (event.kind == ExecutionEventKind::Fill)
            ++status_.fills;
    }
    if (applied != Result::Applied && applied != Result::Duplicate && applied != Result::Stale)
        throw std::runtime_error("真实订单或成交与本地账本冲突");
    // Gate::Halted 表示账本进入恢复状态，后续回报不再接受。
    if (ledger().gate() == Gate::Halted)
        throw std::runtime_error("账本已暂停");
    // 任何订单或成交变化都使已有对账证明失效，需重新取证。
    proof_ready_ = false;
    // 逐笔回报记一行日志（非高频行情路径），含委托号、数量与整数价格单位。
    trace("event=" + std::string(event.kind == ExecutionEventKind::Fill ? "fill" : "order") +
          " reference=" + std::to_string(event.order.reference) + " quantity=" +
          std::to_string(event.kind == ExecutionEventKind::Fill ? event.fill.quantity : event.update.cumulative_fill) +
          " price_units=" + std::to_string(event.kind == ExecutionEventKind::Fill ? event.fill.price : 0));
}
// 只在空闲、持仓、启动或显式请求时查快照；开仓/平仓中间态不打断流程。
bool LiveTrading::needs_snapshot() const {
    if (engine_)
        return !status_.startup_verified || engine_->state() == ComboState::Idle ||
               engine_->state() == ComboState::Holding || verification_requested_;
    return phase_ == Phase::Startup || phase_ == Phase::Canceled || phase_ == Phase::Holding || phase_ == Phase::Flat;
}
// 快照请求带 (id, cycle, revision)，且要求账本处于 Gate::Trading。
void LiveTrading::request_snapshot(MonoNs now) {
    if (pending_snapshot_ || now < next_snapshot_time_ || !needs_snapshot() || ledger().gate() != Gate::Trading)
        return;
    if (session_.request_snapshot(next_snapshot_, cycle(), revision())) {
        pending_snapshot_ = next_snapshot_++;
        requested_at_ = now;
        trace("action=snapshot_request request=" + std::to_string(pending_snapshot_) +
              " cycle=" + std::to_string(cycle()) + " revision=" + std::to_string(revision()));
    // 启动 5 秒后仍无法发起查询，说明通道不支持真实对账，直接失败而非降级为本地推断。
    } else if (now - started_ > 5'000'000'000ULL)
        throw std::runtime_error("交易通道不支持真实对账或查询无法启动");
}
// 回复先做四重版本核对：请求号、账本版本、周期、账户代际，任一不符即丢弃。
void LiveTrading::on_snapshot(const BrokerSnapshot &snapshot, MonoNs now) {
    if (snapshot.request != pending_snapshot_)
        return;
    pending_snapshot_ = 0;
    next_snapshot_time_ = now + 200'000'000ULL;
    if (snapshot.ledger_revision != revision() || snapshot.cycle != cycle() || !snapshot.stable ||
        snapshot.generation != session_.account_generation()) {
        trace("state=snapshot_stale request=" + std::to_string(snapshot.request) +
              " revision=" + std::to_string(snapshot.ledger_revision) +
              " expected_revision=" + std::to_string(revision()) +
              " stable=" + std::to_string(snapshot.stable));
        return;
    }
    const auto expected = positions();
    // AccountReconciler::verify 逐项比对订单、成交、持仓与资金；不一致则拒绝继续开仓。
    const auto proof = AccountReconciler::verify(snapshot, ledger(), {instruments_.data(), config_.instruments.size()},
                                                 {expected.data(), config_.instruments.size()}, config_.account_id,
                                                 session_.trading_day(), 1, cycle(), revision(), now);
    if (!proof)
        throw std::runtime_error("柜台订单/成交/持仓/资金对账不一致，拒绝继续开仓");
    // 快照字段落进 funds_snapshot_ 供终端展示，不改变策略决策口径。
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
    // 首次或显式请求的对账证明交给引擎，供 BrokerReconciled 门禁使用。
    if (engine_ && (!status_.startup_verified || verification_requested_)) {
        if (engine_->on_broker_verification(*proof, now) != Result::Applied)
            throw std::runtime_error("三腿策略拒绝过期对账证明");
        verification_requested_ = false;
    }
    status_.startup_verified = true;
    // 对账成功记一行：版本、三腿净头寸、检查条数与资金是否充足。
    trace("state=reconciled revision=" + std::to_string(revision()) + " net=" + std::to_string(expected[0]) + "," +
          std::to_string(expected[1]) + "," + std::to_string(expected[2]) + " orders_checked=" +
          std::to_string(snapshot.order_count) + " trades_checked=" + std::to_string(snapshot.trade_count) +
          " funds_sufficient=" + std::to_string(funds_ready(now)));
    // 归零完成条件：净头寸为空且停在 Idle/Flat，不能只凭撤单成功判定。
    if (expected == Quantities{} &&
        ((!engine_ && phase_ == Phase::Flat) ||
         (engine_ && engine_->state() == ComboState::Idle && (engine_->cycle() > 0 || stopping_)))) {
        status_.complete = true;
        phase_ = Phase::Complete;
    }
}
// 公共测试单腿报单：预算 4 单，开仓必须先过资金门禁。
void LiveTrading::place(Side side, OpenClose offset, PriceUnits desired, MonoNs now) {
    if (status_.orders >= 4 || (offset == OpenClose::Open && !funds_ready(now)))
        throw std::runtime_error("自动测试报单预算或资金门禁拒绝");
    // 报单价先用柜台涨跌停边界夹紧，缺边界时不发起报单。
    auto price = session_.bounded_price(instruments_[0], desired);
    if (!price)
        throw std::runtime_error("无法确认真实涨跌停价格边界");
    // 内部 OrderKey 用 (账户, 会话, 账本订单数+1)，与易达 OrderRef 是两套编号。
    active_ = {config_.account_id, 1, ledger().order_count() + 1};
    const OutboundOrder order{
        {active_, offset == OpenClose::Open ? 1ULL : 2ULL, *price, 1}, instruments_[0], side, offset};
    // 先在本地账本预占再送通道：预占失败不得调用 submit。
    if (execution_ledger_->reserve(order.request) != Result::Applied)
        throw std::runtime_error("报单预占失败");
    const auto result = router_.submit(order, {});
    // 提交结果写回账本；结果不明时禁止重发，转交对账与人工核对。
    execution_ledger_->submit_result(active_, result);
    ++revision_;
    ++status_.orders;
    proof_ready_ = false;
    phase_started_ = now;
    // 报单日志含方向、开平、手数、整数价格与本地结果，便于与柜台日志勾稽。
    trace("action=submit reference=" + std::to_string(active_.reference) + " side=" +
          (side == Side::Buy ? "buy" : "sell") + " offset=" + (offset == OpenClose::Open ? "open" : "close_today") +
          " lots=1 price_units=" + std::to_string(*price) +
          " local_result=" + std::to_string(static_cast<int>(result)));
    if (result != SubmitResult::AcceptedLocally)
        throw std::runtime_error("提交失败或结果不明，禁止重发");
}
// 撤单复用原 OrderKey 与柜台系统号，不新建订单身份。
void LiveTrading::cancel_active(MonoNs now) {
    if (execution_ledger_->request_cancel(active_) != Result::Applied)
        return;
    const auto result = router_.cancel(active_, {});
    ++status_.cancels;
    ++revision_;
    proof_ready_ = false;
    // 撤单等待从实际撤单时刻起算，不沿用挂单计时。
    phase_started_ = now; // 撤单等待从实际撤单时刻起算，不能沿用挂单计时。
    trace("action=cancel reference=" + std::to_string(active_.reference));
    if (result != SubmitResult::AcceptedLocally)
        throw std::runtime_error("撤单结果不明");
}
// 公共测试状态推进：先看在途订单，再看盘口是否可报，最后决定下一动作。
void LiveTrading::advance_execution(MonoNs now) {
    if (ledger().gate() != Gate::Trading)
        return;
    const auto *order = ledger().order(active_);
    // 总时限到达后先撤未终态的开仓单；平仓单按自己的等待周期处理。
    // 总时限到达后先撤尚未终态的开仓单；平仓单仍按自己的等待周期处理。
    if (stopping_ && order && !terminal(order->state) && !order->cancel_pending &&
        (phase_ == Phase::Passive || phase_ == Phase::Opening)) {
        cancel_active(now);
        phase_ = Phase::Canceling;
    }
    if (order && (phase_ == Phase::Passive || phase_ == Phase::Canceling || phase_ == Phase::Opening ||
                  phase_ == Phase::Closing)) {
        // 已成交一手即回到持仓/归零判定，仓位从账本成交推导而非本地猜测。
        if (order->state == OrderState::Rejected)
            throw std::runtime_error("自动测试订单遭拒");
        if (order->filled == 1) {
            phase_ = positions()[0] == 0 ? Phase::Flat : Phase::Holding;
            proof_ready_ = false;
        } else if (order->state == OrderState::Canceled) {
            // 平仓单被撤不等于仓位归零，有仓位只能回到持仓核对。
            // 平仓单撤掉不等于仓位归零；有仓位只能回到持仓核对，不能重新开仓。
            phase_ = positions()[0] != 0 ? Phase::Holding : (stopping_ ? Phase::Flat : Phase::Canceled);
            proof_ready_ = false;
        } else if (phase_ == Phase::Passive && order->state == OrderState::Working && !config_.terminal_control) {
            cancel_active(now);
            phase_ = Phase::Canceling;
        // 挂单超时：终端控制模式 30 秒，否则 8 秒；已在撤单中则报超时并保留未决记录。
        } else if ((!openings_paused_ || stopping_ || order->cancel_pending) && now - phase_started_ >
                   (!order->cancel_pending && config_.terminal_control ? 30'000'000'000ULL : 8'000'000'000ULL)) {
            if (!order->cancel_pending) {
                cancel_active(now);
                stopping_ = true;
            } else
                throw std::runtime_error("撤单回报超时，保持未决记录");
        }
    }
    // 行情门禁：双边有量、时间戳新鲜（2 秒内）、买一不高于卖一，否则不报单。
    if (openings_paused_ && !stopping_)
        return;
    if (!quote_ || !quote_->bid_count || !quote_->ask_count || quote_->bids[0].quantity < 1 ||
        quote_->asks[0].quantity < 1 || now < quote_->received_ns || now - quote_->received_ns > 2'000'000'000ULL ||
        quote_->bids[0].price > quote_->asks[0].price)
        return;
    // 首轮用被动价（买一减 20 tick），撤后重报用主动价（卖一加 2 tick），固定单手。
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
    // 持仓平仓用买一减 2 tick 的主动可成交价，但不允许无限追价。
    } else if (phase_ == Phase::Holding && (!config_.terminal_control || stopping_) && proof_ready_ &&
               verified_generation_ == session_.account_generation() && now >= verified_at_ &&
               now - verified_at_ <= 2'000'000'000ULL) {
        place(Side::Sell, OpenClose::CloseToday, quote_->bids[0].price - 2 * tick, now);
        phase_ = Phase::Closing;
    }
}
// 主循环推进：先查超时与停止条件，再推进引擎或公共测试状态，最后请求快照。
void LiveTrading::advance(MonoNs now) {
    if (now < started_)
        throw std::logic_error("自动执行单调时间倒退");
    if (status_.complete)
        return;
    if (failed_ || router_.halted())
        throw std::runtime_error("策略或通道已进入恢复状态");
    // 快照 5 秒未回视为真实对账查询超时，保留未决记录并停止。
    if (pending_snapshot_ && now - requested_at_ > 5'000'000'000ULL)
        throw std::runtime_error("真实对账查询超时");
    // 到达交易时长先请求退出并置 stopping_，再给 15 秒归零窗口。
    if (now - started_ > static_cast<MonoNs>(config_.trading_seconds) * 1'000'000'000ULL) {
        if (!stopping_)
            trace("state=stopping reason=trading_seconds_elapsed");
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
    // 预算 12 单；非平仓还需资金门禁与非停止状态，且路由器同意整批提交。
    if (count > 12 - status_.orders || (!closing && (!funds_ready(context.time) || stopping_)) ||
        !router_.can_submit(count, context))
        return false;
    batch_remaining_ = static_cast<unsigned>(count);
    return true;
}
// 策略三腿报单：按批次额度逐笔送出，每次送出都使对账证明失效。
SubmitResult LiveTrading::submit(const OutboundOrder &order, const ActionContext &context) {
    if (!batch_remaining_)
        return SubmitResult::NotSent;
    --batch_remaining_;
    ++status_.orders;
    proof_ready_ = false;
    auto result = router_.submit(order, context);
    // 策略提交记日志：委托号、合约、手数、整数价格单位。
    trace("action=strategy_submit reference=" + std::to_string(order.request.key.reference) +
          " instrument=" + std::to_string(order.instrument) + " quantity=" + std::to_string(order.request.quantity) +
          " price_units=" + std::to_string(order.request.limit_price));
    return result;
}
// 策略撤单只计数并转发路由器，不在此改账本状态（由真实回报驱动）。
SubmitResult LiveTrading::cancel(OrderKey key, const ActionContext &context) {
    ++status_.cancels;
    trace("action=strategy_cancel reference=" + std::to_string(key.reference));
    return router_.cancel(key, context);
}
void LiveTrading::cancel_known_orders() {
    // 异常退出只尝试撤本次已归属在途，不对全账户撤单，也不猜测仓位自动补发。
    for (std::size_t i = 0; i < ledger().order_count(); ++i) {
        const auto &order = ledger().order_at(i);
        if (!terminal(order.state) && !order.cancel_pending && status_.cancels < 12) {
            ++status_.cancels;
            trace("action=shutdown_cancel reference=" + std::to_string(order.request.key.reference));
            (void)router_.cancel(order.request.key, {});
        }
    }
}
} // namespace option_arb::runtime
