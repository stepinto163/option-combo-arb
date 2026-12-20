#include "option_arb/adapters/yd/execution_channel.hpp"
#include "option_arb/adapters/numeric.hpp"
#include <limits>
#include <stdexcept>

namespace option_arb::yd {
namespace {
// 把内部开平语义映射到易达 YD_OF_* 常量。
char offset(OpenClose value) {
    if (value == OpenClose::Open)
        return YD_OF_Open;
    if (value == OpenClose::CloseToday)
        return YD_OF_CloseToday;
    return YD_OF_CloseYesterday;
}
// 买卖方向映射到易达 YD_D_Buy / YD_D_Sell。
char direction(Side side) {
    return side == Side::Buy ? YD_D_Buy : YD_D_Sell;
}
} // namespace
// 通道在构造时记录所属线程，后续所有操作都在单写者线程上。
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
// 固定容量表按内部合约 ID 查找映射，热路径不做动态分配。
const ExecutionAdapter::Instrument *ExecutionAdapter::instrument(InstrumentId id) const {
    for (std::size_t index = 0; index < instrument_count_; ++index) {
        if (instruments_[index].spec.instrument == id)
            return &instruments_[index];
    }
    return nullptr;
}
// 启动期建立无碰撞合约映射，热路径只访问固定容量表。
// 启动期建立无碰撞合约映射，校验交易所、Tick、乘数与数量步长。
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
    // 同一原生合约不得重复映射，避免回报归属歧义。
    instruments_[instrument_count_++] = {spec, &native, adapter::exchange_id(native.m_pExchange->ExchangeID)};
}
// 只在登录、合约加载和账户流水追赶完成后调用；不代表生产恢复已核验。
// 只在登录、合约加载和账户流水追赶完成后调用；不代表生产恢复已核验。
void ExecutionAdapter::activate(int session, int maximum, int account, std::uint32_t day, int user) {
    check_owner();
    if (order_count_ || !instrument_count_ || session < 0 || maximum < 0 || maximum >= 2'000'000'000 || account < 0 ||
        !day || user <= 0)
        throw std::invalid_argument("易达会话初始化不完整");
    // next_ref_ 从柜台最大 OrderRef 开始，保证不与当日已有委托号碰撞。
    native_session_ = session;
    next_ref_ = maximum;
    account_ref_ = account;
    day_ = day;
    user_ref_ = user;
    ready_ = true;
}
// 按易达 OrderRef 反查内部绑定；成交可能先于订单回报到达。
ExecutionAdapter::Binding *ExecutionAdapter::find(int reference) {
    for (std::size_t index = 0; index < order_count_; ++index) {
        if (orders_[index].native_ref == reference)
            return &orders_[index];
    }
    return nullptr;
}
// 分配原生委托号前保留内部身份；回报不允许同步重入策略。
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
    // YDInputOrder 全字段显式赋值，不依赖零值默认语义。
    YDInputOrder input{};
    input.Direction = direction(order.side);
    input.OffsetFlag = offset(order.open_close);
    // 非SHFE/INE使用统一平仓；内部仍保留平今/平昨语义供费用与持仓核对。
    if (order.open_close != OpenClose::Open && mapped->exchange != 2 && mapped->exchange != 3)
        input.OffsetFlag = YD_OF_Close;
    // 投机标志与席位选择 YD_CS_Any：当前未使用指定席位或席位优选。
    input.HedgeFlag = YD_HF_Speculation;
    input.ConnectionSelectionType = YD_CS_Any;
    // 内部整数价格按 price_scale 还原成易达 double 价格。
    input.Price = static_cast<double>(order.request.limit_price) / mapped->spec.price_scale;
    input.OrderVolume = static_cast<int>(order.request.quantity);
    // OrderRef 单调递增，与内部 OrderKey 的 reference 是两套编号。
    input.OrderRef = ++next_ref_;
    input.OrderType = YD_ODT_Limit;
    // UserRef 固定 718，作为本策略在柜台侧的自定义分类标识。
    input.UserRef = user_ref_;
    // 先登记绑定再调用通道；失败时不能撤回登记（结果可能已发出）。
    orders_[order_count_++] = {order, mapped, input.OrderRef};
    if (transport_.insert(input, mapped->native))
        return SubmitResult::AcceptedLocally;
    // 缺少明确未发证据时保守归为未知，不用另一柜台补发。
    ready_ = false;
    return SubmitResult::OutcomeUnknown;
}
// 撤单复用原委托的柜台身份；不通过新订单默认路由重新选择通道。
// 撤单复用原委托的柜台身份（OrderSysID / LongOrderSysID）。
SubmitResult ExecutionAdapter::cancel(OrderKey key) {
    check_owner();
    for (std::size_t index = 0; index < order_count_; ++index) {
        auto &item = orders_[index];
        if (item.order.request.key != key)
            continue;
        if (!ready_ || item.terminal || (!item.system_id && !item.long_system_id))
            return SubmitResult::NotSent;
        // YDCancelOrder 只填系统号与席位选择，不重新构造订单身份。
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
// 映射冲突即停用通道并产生故障事件，绝不猜测订单归属。
ExecutionEvent ExecutionAdapter::fault(OrderKey key, int code) {
    ready_ = false;
    ExecutionEvent result{};
    result.channel = id_;
    result.order = key;
    result.error = code;
    return result;
}
// 累计成交是订单状态证据，不能代替独立成交回报增加持仓。
// 累计成交是订单状态证据，不能代替独立成交回报增加持仓。
std::optional<ExecutionEvent> ExecutionAdapter::on_order(const YDOrder &row, int instrument_ref, int account_ref) {
    check_owner();
    auto *item = find(row.OrderRef);
    // 用 SessionID、UserRef、账户 Ref 三重确认回报属于本通道。
    if (!item || row.SessionID != native_session_ || row.UserRef != user_ref_ || account_ref != account_ref_)
        return std::nullopt;
    const auto &request = item->order;
    // 合约、方向、开平、数量与系统号任一不符即判故障。
    if (instrument_ref != item->instrument->native->InstrumentRef || row.Direction != direction(request.side) ||
        row.OffsetFlag !=
            (request.open_close != OpenClose::Open && item->instrument->exchange != 2 && item->instrument->exchange != 3
                 ? YD_OF_Close
                 : offset(request.open_close)) ||
        row.OrderVolume != request.request.quantity || row.TradeVolume < 0 || row.TradeVolume > row.OrderVolume ||
        (item->long_system_id && row.LongOrderSysID && item->long_system_id != row.LongOrderSysID)) {
        return fault(request.request.key, -1);
    }
    // 记录柜台系统号，供后续撤单使用。
    if (row.OrderSysID)
        item->system_id = row.OrderSysID;
    if (row.LongOrderSysID)
        item->long_system_id = row.LongOrderSysID;
    OrderState state;
    // 易达订单状态到内部 OrderState 的映射；未知状态直接故障。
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
    // 终态记录 terminal_unfilled，供账本释放预占。
    if (state == OrderState::Canceled || state == OrderState::Filled || state == OrderState::Rejected) {
        result.update.terminal_unfilled = row.OrderVolume - row.TradeVolume;
        item->terminal = true;
    }
    return result;
}
// 保留交易所成交身份，使实时重复回报只入账一次；映射冲突停用通道。
// 保留交易所成交身份，使实时重复回报只入账一次；映射冲突停用通道。
std::optional<ExecutionEvent> ExecutionAdapter::on_trade(const YDTrade &row) {
    check_owner();
    auto *item = find(row.OrderRef);
    if (!item || row.UserRef != user_ref_ || row.AccountRef != account_ref_)
        return std::nullopt;
    const auto &request = item->order;
    const auto price = adapter::price_units(row.Price, item->instrument->spec.price_scale);
    // 优先用 LongTradeID 作成交身份，避免不同柜台编号空间冲突。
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
    // 成交事件带账户、交易所、交易日与成交号，供账本去重。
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
// 撤单失败不释放预占；由账户核心保留订单并进入核对流程。
std::optional<ExecutionEvent> ExecutionAdapter::on_cancel_error(const YDFailedCancelOrder &row) {
    check_owner();
    if (row.AccountRef != account_ref_)
        return std::nullopt;
    for (std::size_t index = 0; index < order_count_; ++index) {
        const auto &item = orders_[index];
        if (!item.system_id && !item.long_system_id)
            continue;
        // 按交易所与系统号匹配在途绑定，找不到则忽略而非猜测。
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
// 易达一档行情转成内部 Book；只填一档，不对其声明 Level-2 能力。
Book market_book(const YDMarketData &row, InstrumentSpec spec, FeedIdentity identity, std::uint64_t sequence,
                 std::uint64_t epoch, MonoNs received) {
    Book result{};
    result.instrument = spec.instrument;
    result.sequence = sequence;
    result.clock_epoch = epoch;
    result.received_ns = received;
    // 交易所时间戳与本地到达时间是两种口径，这里只记本地 received_ns。
    result.trading_day = static_cast<std::uint32_t>(row.TradingDay);
    result.exchange_ns = 0;
    result.resolution_ns = std::numeric_limits<std::uint64_t>::max();
    // feed 标为 Level1；resolution_ns 取最大值表示无亚毫秒精度声明。
    result.feed = {FeedService::Level1, identity.source_id, identity.session_id, true, 0, true, false};
    const auto bid = adapter::price_units(row.BidPrice, spec.price_scale);
    const auto ask = adapter::price_units(row.AskPrice, spec.price_scale);
    if (bid && ask && row.BidVolume > 0 && row.AskVolume > 0) {
        result.bids[0] = {*bid, row.BidVolume};
        result.asks[0] = {*ask, row.AskVolume};
        result.bid_count = result.ask_count = 1;
    }
    // 行情本身没有已核验的连续竞价状态，不能仅凭有买卖报价打开生产门禁。
    // continuous 置 false：易达行情本身没有已核验的连续竞价状态。
    result.continuous = false;
    return result;
}
} // namespace option_arb::yd
