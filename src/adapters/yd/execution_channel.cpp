#include "option_arb/adapters/yd/execution_channel.hpp"
#include "option_arb/adapters/numeric.hpp"
#include <limits>
#include <stdexcept>

namespace option_arb::yd {
namespace {
char offset(OpenClose value) {
    if (value == OpenClose::Open)
        return YD_OF_Open;
    if (value == OpenClose::CloseToday)
        return YD_OF_CloseToday;
    return YD_OF_CloseYesterday;
}
char direction(Side side) {
    return side == Side::Buy ? YD_D_Buy : YD_D_Sell;
}
} // namespace
ExecutionAdapter::ExecutionAdapter(ChannelId id, std::uint32_t account, std::uint64_t session,
                                   OrderTransport &transport)
    : id_(id), account_(account), session_(session), transport_(transport), owner_(std::this_thread::get_id()) {
    if (!id || !account || !session)
        throw std::invalid_argument("易达通道身份不能为空");
}
void ExecutionAdapter::check_owner() const {
    if (owner_ != std::this_thread::get_id())
        throw std::logic_error("易达适配器必须由单写者调用");
}
const ExecutionAdapter::Instrument *ExecutionAdapter::instrument(InstrumentId id) const {
    for (std::size_t index = 0; index < instrument_count_; ++index) {
        if (instruments_[index].spec.instrument == id)
            return &instruments_[index];
    }
    return nullptr;
}
// 启动期建立无碰撞合约映射，热路径只访问固定容量表。
void ExecutionAdapter::add_instrument(InstrumentSpec spec, const YDInstrument &native) {
    check_owner();
    if (ready_ || order_count_ || instrument_count_ == instruments_.size() || !spec.instrument ||
        instrument(spec.instrument) || !native.m_pExchange || !adapter::exchange_id(native.m_pExchange->ExchangeID) ||
        adapter::price_units(native.Tick, spec.price_scale) != spec.tick_size || spec.quantity_step != 1 ||
        native.Multiple != static_cast<int>(spec.multiplier)) {
        throw std::invalid_argument("易达合约映射或价格尺度不匹配");
    }
    for (std::size_t index = 0; index < instrument_count_; ++index) {
        if (instruments_[index].native->InstrumentRef == native.InstrumentRef) {
            throw std::invalid_argument("易达原生合约重复映射");
        }
    }
    instruments_[instrument_count_++] = {spec, &native, adapter::exchange_id(native.m_pExchange->ExchangeID)};
}
// 只在登录、合约加载和账户流水追赶完成后调用；不代表生产恢复已核验。
void ExecutionAdapter::activate(int session, int maximum, int account, std::uint32_t day, int user) {
    check_owner();
    if (order_count_ || !instrument_count_ || session < 0 || maximum < 0 || maximum >= 2'000'000'000 || account < 0 ||
        !day || user <= 0)
        throw std::invalid_argument("易达会话初始化不完整");
    native_session_ = session;
    next_ref_ = maximum;
    account_ref_ = account;
    day_ = day;
    user_ref_ = user;
    ready_ = true;
}
ExecutionAdapter::Binding *ExecutionAdapter::find(int reference) {
    for (std::size_t index = 0; index < order_count_; ++index) {
        if (orders_[index].native_ref == reference)
            return &orders_[index];
    }
    return nullptr;
}
// 分配原生委托号前保留内部身份；回报不允许同步重入策略。
SubmitResult ExecutionAdapter::submit(const OutboundOrder &order) {
    check_owner();
    const auto *mapped = instrument(order.instrument);
    if ((order.side != Side::Buy && order.side != Side::Sell) ||
        (order.open_close != OpenClose::Open && order.open_close != OpenClose::CloseToday &&
         order.open_close != OpenClose::CloseYesterday) ||
        !ready_ || !mapped || order_count_ == orders_.size() || order.request.key.account != account_ ||
        order.request.key.session != session_ || !order.request.key.reference || !order.request.intent ||
        order.request.quantity <= 0 || order.request.quantity > max_quantity || order.request.limit_price <= 0 ||
        order.request.limit_price > max_price || order.request.limit_price % mapped->spec.tick_size ||
        next_ref_ == std::numeric_limits<int>::max()) {
        return SubmitResult::NotSent;
    }
    for (std::size_t index = 0; index < order_count_; ++index) {
        if (orders_[index].order.request.key == order.request.key)
            return SubmitResult::NotSent;
    }
    YDInputOrder input{};
    input.Direction = direction(order.side);
    input.OffsetFlag = offset(order.open_close);
    // 非SHFE/INE使用统一平仓；内部仍保留平今/平昨语义供费用与持仓核对。
    if (order.open_close != OpenClose::Open && mapped->exchange != 2 && mapped->exchange != 3)
        input.OffsetFlag = YD_OF_Close;
    input.HedgeFlag = YD_HF_Speculation;
    input.ConnectionSelectionType = YD_CS_Any;
    input.Price = static_cast<double>(order.request.limit_price) / mapped->spec.price_scale;
    input.OrderVolume = static_cast<int>(order.request.quantity);
    input.OrderRef = ++next_ref_;
    input.OrderType = YD_ODT_Limit;
    input.UserRef = user_ref_;
    orders_[order_count_++] = {order, mapped, input.OrderRef};
    if (transport_.insert(input, mapped->native))
        return SubmitResult::AcceptedLocally;
    // 缺少明确未发证据时保守归为未知，不用另一柜台补发。
    ready_ = false;
    return SubmitResult::OutcomeUnknown;
}
// 撤单复用原委托的柜台身份；不通过新订单默认路由重新选择通道。
SubmitResult ExecutionAdapter::cancel(OrderKey key) {
    check_owner();
    for (std::size_t index = 0; index < order_count_; ++index) {
        auto &item = orders_[index];
        if (item.order.request.key != key)
            continue;
        if (!ready_ || item.terminal || (!item.system_id && !item.long_system_id))
            return SubmitResult::NotSent;
        YDCancelOrder input{};
        input.OrderSysID = item.system_id;
        input.LongOrderSysID = item.long_system_id;
        input.ConnectionSelectionType = YD_CS_Any;
        if (transport_.cancel(input, item.instrument->native->m_pExchange))
            return SubmitResult::AcceptedLocally;
        ready_ = false;
        return SubmitResult::OutcomeUnknown;
    }
    return SubmitResult::NotSent;
}
ExecutionEvent ExecutionAdapter::fault(OrderKey key, int code) {
    ready_ = false;
    ExecutionEvent result{};
    result.channel = id_;
    result.order = key;
    result.error = code;
    return result;
}
// 累计成交是订单状态证据，不能代替独立成交回报增加持仓。
std::optional<ExecutionEvent> ExecutionAdapter::on_order(const YDOrder &row, int instrument_ref, int account_ref) {
    check_owner();
    auto *item = find(row.OrderRef);
    if (!item || row.SessionID != native_session_ || row.UserRef != user_ref_ || account_ref != account_ref_)
        return std::nullopt;
    const auto &request = item->order;
    if (instrument_ref != item->instrument->native->InstrumentRef || row.Direction != direction(request.side) ||
        row.OffsetFlag !=
            (request.open_close != OpenClose::Open && item->instrument->exchange != 2 && item->instrument->exchange != 3
                 ? YD_OF_Close
                 : offset(request.open_close)) ||
        row.OrderVolume != request.request.quantity || row.TradeVolume < 0 || row.TradeVolume > row.OrderVolume ||
        (item->long_system_id && row.LongOrderSysID && item->long_system_id != row.LongOrderSysID)) {
        return fault(request.request.key, -1);
    }
    if (row.OrderSysID)
        item->system_id = row.OrderSysID;
    if (row.LongOrderSysID)
        item->long_system_id = row.LongOrderSysID;
    OrderState state;
    switch (row.OrderStatus) {
    case YD_OS_Accepted:
        state = OrderState::PendingSubmit;
        break;
    case YD_OS_Queuing:
        state = row.TradeVolume ? OrderState::PartFilled : OrderState::Working;
        break;
    case YD_OS_Canceled:
        state = OrderState::Canceled;
        break;
    case YD_OS_AllTraded:
        state = OrderState::Filled;
        break;
    case YD_OS_Rejected:
        state = OrderState::Rejected;
        break;
    default:
        return fault(request.request.key, -2);
    }
    ExecutionEvent result{};
    result.channel = id_;
    result.kind = ExecutionEventKind::Order;
    result.order = request.request.key;
    result.error = row.ErrorNo;
    result.update = {result.order, state, row.OrderVolume, row.TradeVolume, std::nullopt};
    if (state == OrderState::Canceled || state == OrderState::Filled || state == OrderState::Rejected) {
        result.update.terminal_unfilled = row.OrderVolume - row.TradeVolume;
        item->terminal = true;
    }
    return result;
}
// 保留交易所成交身份，使实时重复回报只入账一次；映射冲突停用通道。
std::optional<ExecutionEvent> ExecutionAdapter::on_trade(const YDTrade &row) {
    check_owner();
    auto *item = find(row.OrderRef);
    if (!item || row.UserRef != user_ref_ || row.AccountRef != account_ref_)
        return std::nullopt;
    const auto &request = item->order;
    const auto price = adapter::price_units(row.Price, item->instrument->spec.price_scale);
    const auto identity = row.LongTradeID > 0 ? row.LongTradeID : row.TradeID;
    if (!price || identity <= 0 || row.Volume <= 0 || row.Volume > request.request.quantity || row.NoOrderFlag ||
        row.InstrumentRef != item->instrument->native->InstrumentRef || row.Direction != direction(request.side) ||
        row.OffsetFlag !=
            (request.open_close != OpenClose::Open && item->instrument->exchange != 2 && item->instrument->exchange != 3
                 ? YD_OF_Close
                 : offset(request.open_close)) ||
        (item->long_system_id && row.LongOrderSysID && item->long_system_id != row.LongOrderSysID)) {
        return fault(request.request.key, -3);
    }
    // 成交可先于订单到达；通过本次独占OrderRef/UserRef映射，成交身份不包含会话。
    if (row.OrderSysID)
        item->system_id = row.OrderSysID;
    if (row.LongOrderSysID)
        item->long_system_id = row.LongOrderSysID;
    ExecutionEvent result{};
    result.channel = id_;
    result.kind = ExecutionEventKind::Fill;
    result.order = request.request.key;
    result.fill = {
        {account_, item->instrument->exchange, day_, request.instrument, static_cast<std::uint64_t>(identity)},
        result.order,
        request.instrument,
        request.side,
        request.open_close,
        row.Volume,
        *price};
    return result;
}
// 撤单失败不释放预占；由账户核心保留订单并进入核对流程。
std::optional<ExecutionEvent> ExecutionAdapter::on_cancel_error(const YDFailedCancelOrder &row) {
    check_owner();
    if (row.AccountRef != account_ref_)
        return std::nullopt;
    for (std::size_t index = 0; index < order_count_; ++index) {
        const auto &item = orders_[index];
        if (!item.system_id && !item.long_system_id)
            continue;
        if (row.ExchangeRef != item.instrument->native->ExchangeRef ||
            (row.LongOrderSysID ? row.LongOrderSysID != item.long_system_id : row.OrderSysID != item.system_id))
            continue;
        ExecutionEvent result{};
        result.channel = id_;
        result.kind = ExecutionEventKind::CancelRejected;
        result.order = item.order.request.key;
        result.error = row.ErrorNo;
        return result;
    }
    return std::nullopt;
}
Book market_book(const YDMarketData &row, InstrumentSpec spec, FeedIdentity identity, std::uint64_t sequence,
                 std::uint64_t epoch, MonoNs received) {
    Book result{};
    result.instrument = spec.instrument;
    result.sequence = sequence;
    result.clock_epoch = epoch;
    result.received_ns = received;
    result.trading_day = static_cast<std::uint32_t>(row.TradingDay);
    result.exchange_ns = 0;
    result.resolution_ns = std::numeric_limits<std::uint64_t>::max();
    result.feed = {FeedService::Level1, identity.source_id, identity.session_id, true, 0, true, false};
    const auto bid = adapter::price_units(row.BidPrice, spec.price_scale);
    const auto ask = adapter::price_units(row.AskPrice, spec.price_scale);
    if (bid && ask && row.BidVolume > 0 && row.AskVolume > 0) {
        result.bids[0] = {*bid, row.BidVolume};
        result.asks[0] = {*ask, row.AskVolume};
        result.bid_count = result.ask_count = 1;
    }
    // 行情本身没有已核验的连续竞价状态，不能仅凭有买卖报价打开生产门禁。
    result.continuous = false;
    return result;
}
} // namespace option_arb::yd
