#include "option_arb/adapters/ctp/execution_channel.hpp"
#include "option_arb/adapters/numeric.hpp"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <stdexcept>

namespace option_arb::ctp {
namespace {
template <std::size_t N> std::string_view view(const char (&text)[N]) {
    const auto *end = std::find(text, text + N, '\0');
    return end == text + N ? std::string_view{} : std::string_view(text, static_cast<std::size_t>(end - text));
}
template <std::size_t N> void copy(char (&target)[N], std::string_view text) {
    if (text.size() >= N || text.find('\0') != text.npos)
        throw std::invalid_argument("CTP字段超长或含空字符");
    std::fill(std::begin(target), std::end(target), '\0');
    std::copy(text.begin(), text.end(), target);
}
char direction(Side side) {
    return side == Side::Buy ? THOST_FTDC_D_Buy : THOST_FTDC_D_Sell;
}
char offset(OpenClose value, std::uint32_t exchange) {
    if (value == OpenClose::Open)
        return THOST_FTDC_OF_Open;
    if (exchange != 2 && exchange != 3)
        return THOST_FTDC_OF_Close;
    return value == OpenClose::CloseToday ? THOST_FTDC_OF_CloseToday : THOST_FTDC_OF_CloseYesterday;
}
std::optional<std::uint64_t> number(std::string_view text) {
    const auto first = text.find_first_not_of(' ');
    if (first == text.npos)
        return std::nullopt;
    text.remove_prefix(first);
    std::uint64_t result{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
        return std::nullopt;
    return result;
}
} // namespace
// 通道身份与所属线程在构造时固定，运行期不切换。
ExecutionAdapter::ExecutionAdapter(ExecutionIdentity identity, OrderTransport &transport)
    : identity_(std::move(identity)), transport_(transport), owner_(std::this_thread::get_id()) {
    CThostFtdcInputOrderField test{};
    copy(test.BrokerID, identity_.broker);
    copy(test.InvestorID, identity_.investor);
    copy(test.UserID, identity_.user);
    if (!id() || !account() || !identity_.logical_session || identity_.broker.empty() || identity_.investor.empty()) {
        throw std::invalid_argument("CTP账户与通道身份不完整");
    }
}
// 单写者检查：CTP 适配器同样只允许构造线程调用。
// 单写者约束与易达通道一致，适配器回报必须排队。
void ExecutionAdapter::check_owner() const {
    if (owner_ != std::this_thread::get_id())
        throw std::logic_error("CTP适配器必须由单写者调用");
}
const ExecutionAdapter::Instrument *ExecutionAdapter::instrument(InstrumentId id) const {
    for (std::size_t index = 0; index < instrument_count_; ++index) {
        if (instruments_[index].spec.instrument == id)
            return &instruments_[index];
    }
    return nullptr;
}
// 启动期建立无碰撞合约映射，热路径只访问固定容量表。
// 启动期建立内部合约 ID 到交易所代码、合约代码的映射。
// 合约映射校验价格尺度与乘数，避免内部整数价与柜台报价错位。
void ExecutionAdapter::add_instrument(InstrumentSpec spec, std::string_view symbol, std::string_view exchange) {
    check_owner();
    if (ready_ || order_count_ || instrument_count_ == instruments_.size() || !spec.instrument ||
        instrument(spec.instrument) || symbol.empty() || !adapter::exchange_id(exchange) || !spec.price_scale ||
        spec.tick_size <= 0 || spec.tick_size > max_price || spec.quantity_step != 1 || !spec.multiplier) {
        throw std::invalid_argument("CTP合约映射无效");
    }
    for (std::size_t index = 0; index < instrument_count_; ++index) {
        if (view(instruments_[index].symbol) == symbol && view(instruments_[index].exchange) == exchange) {
            throw std::invalid_argument("CTP合约重复映射");
        }
    }
    Instrument item{};
    item.spec = spec;
    copy(item.symbol, symbol);
    copy(item.exchange, exchange);
    item.exchange_id = adapter::exchange_id(exchange);
    instruments_[instrument_count_++] = item;
}
// 只在登录、合约加载和账户流水追赶完成后调用；不代表生产恢复已核验。
// activate 传入前台、会话、最大报单引用、交易日与时间起点。
// activate 只在查询与订阅完成后调用，不代表生产恢复已核验。
void ExecutionAdapter::activate(int front, int session, std::uint64_t maximum, std::uint32_t day, std::uint64_t epoch) {
    check_owner();
    // maximum 上界校验：报单引用必须是可分配的正整数，不与柜台既有编号冲突。
    if (order_count_ || !instrument_count_ || front <= 0 || session <= 0 || maximum >= 999'999'999'999ULL || !day ||
        !epoch) {
        throw std::invalid_argument("CTP会话初始化不完整");
    }
    connection_epoch_ = epoch;
    front_ = front;
    session_ = session;
    next_ref_ = maximum;
    day_ = day;
    ready_ = true;
}
ExecutionAdapter::Binding *ExecutionAdapter::find(std::string_view reference) {
    for (std::size_t index = 0; index < order_count_; ++index) {
        if (view(orders_[index].reference) == reference)
            return &orders_[index];
    }
    return nullptr;
}
// 分配原生委托号前保留内部身份；回报不允许同步重入策略。
// 报单前校验身份、价格、手数与限价字段，任一不符返回 NotSent。
// 限价单字段按 CTP 原生结构填充，价格为 double、内部为整数 PriceUnits。
SubmitResult ExecutionAdapter::submit(const OutboundOrder &order) {
    check_owner();
    const auto *mapped = instrument(order.instrument);
    // 报单字段合法性集中校验，避免把非法请求送到柜台后再依赖拒单处理。
    if ((order.side != Side::Buy && order.side != Side::Sell) ||
        (order.open_close != OpenClose::Open && order.open_close != OpenClose::CloseToday &&
         order.open_close != OpenClose::CloseYesterday) ||
        !ready_ || !mapped || order_count_ == orders_.size() || order.request.key.account != account() ||
        // CThostFtdcInputOrderField 全字段显式赋值，避免零值被柜台解释为其他语义。
        order.request.key.session != identity_.logical_session || !order.request.key.reference ||
        !order.request.intent || order.request.quantity <= 0 || order.request.quantity > max_quantity ||
        order.request.limit_price <= 0 || order.request.limit_price > max_price ||
        order.request.limit_price % mapped->spec.tick_size || next_ref_ >= 999'999'999'999ULL)
        return SubmitResult::NotSent;
    for (std::size_t index = 0; index < order_count_; ++index) {
        if (orders_[index].order.request.key == order.request.key)
            return SubmitResult::NotSent;
    }
    CThostFtdcInputOrderField input{};
    copy(input.BrokerID, identity_.broker);
    copy(input.InvestorID, identity_.investor);
    copy(input.UserID, identity_.user);
    copy(input.InstrumentID, view(mapped->symbol));
    copy(input.ExchangeID, view(mapped->exchange));
    std::to_chars(input.OrderRef, input.OrderRef + sizeof(input.OrderRef) - 1, ++next_ref_);
    input.OrderPriceType = THOST_FTDC_OPT_LimitPrice;
    input.Direction = direction(order.side);
    input.CombOffsetFlag[0] = offset(order.open_close, mapped->exchange_id);
    input.CombHedgeFlag[0] = THOST_FTDC_HF_Speculation;
    input.LimitPrice = static_cast<double>(order.request.limit_price) / mapped->spec.price_scale;
    input.VolumeTotalOriginal = static_cast<int>(order.request.quantity);
    input.TimeCondition = THOST_FTDC_TC_GFD;
    input.VolumeCondition = THOST_FTDC_VC_AV;
    input.MinVolume = 1;
    input.ContingentCondition = THOST_FTDC_CC_Immediately;
    input.ForceCloseReason = THOST_FTDC_FCC_NotForceClose;
    auto &binding = orders_[order_count_++];
    binding.order = order;
    binding.instrument = mapped;
    copy(binding.reference, view(input.OrderRef));
    // CTP非零返回是本地请求未排入发送队列；0仅为本地接受，不是成交。
    return transport_.insert(input, ++request_) == 0 ? SubmitResult::AcceptedLocally : SubmitResult::NotSent;
}
// 撤单复用原委托的柜台身份；不通过新订单默认路由重新选择通道。
// 撤单用原交易所系统号与 OrderRef，不新建订单身份。
// 撤单请求携带原交易所系统号，结果不明时禁止重发。
SubmitResult ExecutionAdapter::cancel(OrderKey key) {
    check_owner();
    for (std::size_t index = 0; index < order_count_; ++index) {
        const auto &item = orders_[index];
        if (item.order.request.key != key)
            continue;
        if (!ready_ || item.terminal)
            return SubmitResult::NotSent;
        CThostFtdcInputOrderActionField input{};
        copy(input.BrokerID, identity_.broker);
        copy(input.InvestorID, identity_.investor);
        copy(input.UserID, identity_.user);
        copy(input.InstrumentID, view(item.instrument->symbol));
        copy(input.ExchangeID, view(item.instrument->exchange));
        copy(input.OrderRef, view(item.reference));
        copy(input.OrderSysID, view(item.system_id));
        input.FrontID = front_;
        input.SessionID = session_;
        input.ActionFlag = THOST_FTDC_AF_Delete;
        return transport_.cancel(input, ++request_) == 0 ? SubmitResult::AcceptedLocally : SubmitResult::NotSent;
    }
    return SubmitResult::NotSent;
}
// 故障事件停用通道并保留订单号，供上层转人工核对。
// 故障事件带错误码，供报告归因与柜台日志勾稽。
ExecutionEvent ExecutionAdapter::fault(OrderKey key, int error) {
    ready_ = false;
    ExecutionEvent result{};
    result.channel = id();
    result.order = key;
    result.error = error;
    return result;
}
// 累计成交是订单状态证据，不能代替独立成交回报增加持仓。
// 订单回报按 OrderRef、FrontID、SessionID 反查内部绑定。
std::optional<ExecutionEvent> ExecutionAdapter::on_order(const CThostFtdcOrderField &row) {
    // 回报处理同样检查单写者，适配器回调必须排队。
    check_owner();
    // 用回报中的 OrderRef 反查内部绑定，找不到即忽略而非猜测归属。
    auto *item = find(view(row.OrderRef));
    if (!item || row.FrontID != front_ || row.SessionID != session_ || view(row.BrokerID) != identity_.broker ||
        view(row.InvestorID) != identity_.investor)
        return std::nullopt;
    const auto &request = item->order;
    if (view(row.ExchangeID) != view(item->instrument->exchange) || number(view(row.TradingDay)) != day_ ||
        view(row.InstrumentID) != view(item->instrument->symbol) || row.Direction != direction(request.side) ||
        row.CombOffsetFlag[0] != offset(request.open_close, item->instrument->exchange_id) ||
        row.VolumeTotalOriginal != request.request.quantity || row.VolumeTraded < 0 ||
        row.VolumeTraded > row.VolumeTotalOriginal ||
        (!view(item->system_id).empty() && !view(row.OrderSysID).empty() &&
         view(item->system_id) != view(row.OrderSysID))) {
        return fault(request.request.key, -1);
    }
    if (!view(row.OrderSysID).empty())
        copy(item->system_id, view(row.OrderSysID));
    OrderState state = OrderState::Unknown;
    if (row.OrderSubmitStatus == THOST_FTDC_OSS_InsertRejected)
        state = OrderState::Rejected;
    else
        switch (row.OrderStatus) {
        case THOST_FTDC_OST_AllTraded:
            state = OrderState::Filled;
            break;
        case THOST_FTDC_OST_PartTradedQueueing:
            state = OrderState::PartFilled;
            break;
        case THOST_FTDC_OST_NoTradeQueueing:
            state = OrderState::Working;
            break;
        case THOST_FTDC_OST_PartTradedNotQueueing:
        case THOST_FTDC_OST_NoTradeNotQueueing:
        case THOST_FTDC_OST_Canceled:
            state = OrderState::Canceled;
            break;
        default:
            break;
        }
    ExecutionEvent result{};
    result.channel = id();
    result.kind = ExecutionEventKind::Order;
    result.order = request.request.key;
    result.update = {result.order, state, row.VolumeTotalOriginal, row.VolumeTraded, std::nullopt};
    if (state == OrderState::Filled || state == OrderState::Canceled || state == OrderState::Rejected) {
        result.update.terminal_unfilled = row.VolumeTotalOriginal - row.VolumeTraded;
        item->terminal = true;
    }
    return result;
}
// 保留交易所成交身份，使实时重复回报只入账一次；映射冲突停用通道。
// 成交回报保留 TradeID 作唯一身份，重复回报只入账一次。
std::optional<ExecutionEvent> ExecutionAdapter::on_trade(const CThostFtdcTradeField &row) {
    check_owner();
    // 成交回报同样先按 OrderRef 反查绑定。
    auto *item = find(view(row.OrderRef));
    if (!item || view(row.BrokerID) != identity_.broker || view(row.InvestorID) != identity_.investor)
        return std::nullopt;
    const auto &request = item->order;
    const auto identity = number(view(row.TradeID));
    const auto day = number(view(row.TradingDay));
    const auto price = adapter::price_units(row.Price, item->instrument->spec.price_scale);
    if (!identity || !*identity || !day || *day != day_ || !price || row.Volume <= 0 ||
        row.Volume > request.request.quantity || row.Direction != direction(request.side) ||
        row.OffsetFlag != offset(request.open_close, item->instrument->exchange_id) ||
        view(row.InstrumentID) != view(item->instrument->symbol) ||
        view(row.ExchangeID) != view(item->instrument->exchange) ||
        (!view(item->system_id).empty() && view(row.OrderSysID) != view(item->system_id))) {
        return fault(request.request.key, -3);
    }
    if (!view(row.OrderSysID).empty())
        copy(item->system_id, view(row.OrderSysID));
    ExecutionEvent result{};
    result.channel = id();
    result.kind = ExecutionEventKind::Fill;
    result.order = request.request.key;
    result.fill = {{account(), item->instrument->exchange_id, day_, request.instrument, *identity},
                   result.order,
                   request.instrument,
                   request.side,
                   request.open_close,
                   row.Volume,
                   *price};
    return result;
}
// 报单被拒要记错误码，供报告归因与柜台日志勾稽。
std::optional<ExecutionEvent> ExecutionAdapter::on_insert_error(const CThostFtdcInputOrderField &row, int error) {
    check_owner();
    auto *item = find(view(row.OrderRef));
    // 报单错误先校验 BrokerID、InvestorID 与所属绑定，避免误归属他人回报。
    if (!error || !item || view(row.BrokerID) != identity_.broker || view(row.InvestorID) != identity_.investor)
        return std::nullopt;
    ExecutionEvent result{};
    result.channel = id();
    result.kind = ExecutionEventKind::Order;
    result.order = item->order.request.key;
    result.error = error;
    result.update = {result.order, OrderState::Rejected, item->order.request.quantity, 0, item->order.request.quantity};
    item->terminal = true;
    return result;
}
// 撤单失败不释放预占；由账户核心保留订单并进入核对流程。
// 撤单错误回报同样只作故障证据，不可作为策略依赖。
std::optional<ExecutionEvent> ExecutionAdapter::on_cancel_error(std::string_view ref, int front, int session,
                                                                int error) {
    check_owner();
    auto *item = find(ref);
    if (!error || !item || front != front_ || session != session_)
        return std::nullopt;
    ExecutionEvent result{};
    result.channel = id();
    // 撤单被拒只生成 CancelRejected 事件，预占由账户核心保留。
    result.kind = ExecutionEventKind::CancelRejected;
    result.order = item->order.request.key;
    result.error = error;
    return result;
}
} // namespace option_arb::ctp
