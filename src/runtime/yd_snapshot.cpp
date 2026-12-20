#include "option_arb/runtime/yd_snapshot.hpp"
#include "option_arb/runtime/session.hpp"
#include <chrono>
#include <cmath>
#include <algorithm>
#include <memory>
#include <stdexcept>
namespace option_arb::runtime {
namespace {
// 易达查询结果对象由 SDK 分配，必须调用 destroy() 释放。
template <class T> struct QueryDeleter {
    void operator()(YDQueryResult<T> *result) const {
        if (result)
            result->destroy();
    }
};
// 空结果对象直接抛错，避免用零行冒充完整查询。
template <class T> auto managed(YDQueryResult<T> *value) {
    if (!value)
        throw std::runtime_error("易达快照查询返回空结果对象");
    return std::unique_ptr<YDQueryResult<T>, QueryDeleter<T>>(value);
}
} // namespace
// 快照线程独立调用扩展接口查询；最多三腿，避免交易热路径同步 I/O。
YdSnapshotWorker::YdSnapshotWorker(YDExtendedApi &api, const YDAccount &account,
                                   std::vector<std::pair<InstrumentId, const YDInstrument *>> instruments,
                                   std::uint32_t logical_account, std::atomic<std::uint64_t> &generation)
    : api_(api), account_(account), instruments_(std::move(instruments)), logical_account_(logical_account),
      generation_(generation) {
    if (instruments_.empty() || instruments_.size() > 3)
        throw std::invalid_argument("对账最多三腿");
    // 工作线程在构造时启动，析构时 join。
    worker_ = std::thread([this] { run(); });
}
YdSnapshotWorker::~YdSnapshotWorker() {
    stop();
}
// 停止标志与 join，保证 SDK 调用不在析构后继续。
void YdSnapshotWorker::stop() {
    stopping_ = true;
    if (worker_.joinable())
        worker_.join();
}
// pending_ 保证同一时刻只有一个在途查询；队列满时回滚标志。
bool YdSnapshotWorker::request(SnapshotRequest request) {
    if (stopping_ || pending_.exchange(true))
        return false;
    if (!requests_.push(request)) {
        pending_ = false;
        return false;
    }
    return true;
}
// 取到回复才清除 pending_，允许后续查询。
std::shared_ptr<RawYdSnapshot> YdSnapshotWorker::pop() {
    auto result = responses_.pop();
    if (result)
        pending_ = false;
    return result ? *result : nullptr;
}
// 工作线程循环：两次采样间隔 100ms，用一致性判定证明快照稳定。
void YdSnapshotWorker::run() {

    while (!stopping_) {
        auto request = requests_.pop();
        if (!request) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        // first 用于比对，second 作为最终回复；二者携带同一请求标识。
        auto first = std::make_unique<RawYdSnapshot>();
        auto second = std::make_shared<RawYdSnapshot>();
        first->request = *request;
        second->request = *request;
        try {
            // SDK资金为柜台初始资金加独立回报重算结果，不声称是交易所原子快照。
            // RecalcMode=off 时主动触发一次保证金与持仓盈亏重算。
            api_.recalcMarginAndPositionProfit();
            capture(*first);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            capture(*second);
            // stable 需两次快照代际、持仓、订单、成交与活动订单数完全一致。
            second->account.stable = first->account.stable && second->account.stable &&
                                     first->account.generation == second->account.generation &&
                                     first->account.positions == second->account.positions &&
                                     first->orders_count == second->orders_count &&
                                     first->trades_count == second->trades_count &&
                                     first->account.active_orders == second->account.active_orders;
        // 查询异常一律记为不稳定并带错误信息，不返回部分快照。
        } catch (const std::exception &error) {
            second->account.stable = false;
            second->error = error.what();
        } catch (...) {
            second->account.stable = false;
            second->error = "未知SDK查询异常";
        }
        // 回复入有界队列，由主线程的 publish_snapshot 消费。
        responses_.push(second);
    }
}
// 单次采样：装配账户身份、交易日、代际，再逐腿读持仓、订单与成交。
void YdSnapshotWorker::capture(RawYdSnapshot &result) {
    auto &account = result.account;
    account.request = result.request.id;
    account.cycle = result.request.cycle;
    account.ledger_revision = result.request.revision;
    account.account = logical_account_;
    account.connection_epoch = 1;
    // 交易日取自柜台，不用本地日期。
    account.trading_day = api_.getTradingDay();
    // 代际来自扩展回调；采样前后变化都会使 stable 失效。
    account.generation = generation_.load();
    result.account_ref = account_.AccountRef;
    account.position_count = instruments_.size();
    for (std::size_t i = 0; i < instruments_.size(); ++i)
        read_instrument(result, i);
    // getExtendedAccount 返回地址固定的扩展账户结构，不能缓存指针跨查询使用。
    const auto *funds = api_.getExtendedAccount(&account_);
    if (!funds || funds->m_pAccount != &account_)
        throw std::runtime_error("资金快照缺失");
    // 用 usable() 而非 Available：已按持仓亏损口径扣减，与柜台验资一致。
    account.available = funds->usable();
    account.balance = funds->Balance;
    account.margin = funds->Margin;
    // marketValue() 即 cashBalance 加 PositionMarketValue。
    account.equity = funds->marketValue();
    account.commission = funds->Commission;
    // 五个资金字段都必须有限，否则 funds_complete 置假。
    account.funds_complete =
        std::isfinite(account.available) && std::isfinite(account.balance) && std::isfinite(account.margin) && std::isfinite(account.equity) && std::isfinite(account.commission);
    account.orders_complete = account.trades_complete = account.positions_complete = true;
    // 采样时刻用本地单调时钟，与交易所行情时间戳分开。
    account.captured_ns = now_ns();
    // 采样期间代际变化即判不稳定。
    account.stable = account.generation == generation_.load();
}
// 逐腿完成开仓预算、持仓、订单与成交四类读取。
void YdSnapshotWorker::read_instrument(RawYdSnapshot &result, std::size_t index) {
    const auto *instrument = instruments_[index].second;
    estimate_open_funds(result, instrument);
    read_positions(result, index);
    read_orders(result, instrument);
    read_trades(result, instrument);
}
// 开仓预算按最保守方向估算；不把余额当成可用资金，也不在交易热路径查询保证金。
// 开仓预算按买卖两方向中较大的每手保证金估算，不把余额当可用资金。
void YdSnapshotWorker::estimate_open_funds(RawYdSnapshot &result, const YDInstrument *instrument) {
    if (instrument->m_pMarketData) {
        const auto &quote = *instrument->m_pMarketData;
        const double price = std::max(quote.AskPrice, quote.BidPrice);
        const double margin =
            std::max(api_.getMarginPerLot(instrument, YD_HF_Speculation, YD_D_Buy, price, &account_),
                     api_.getMarginPerLot(instrument, YD_HF_Speculation, YD_D_Sell, price, &account_));
        // 期权权利金按价格乘合约乘数计入，期权腿按 3 份权重计入总预算。
        const double premium = instrument->ProductClass == YD_PC_Options ? price * instrument->Multiple : 0;
        if (!std::isfinite(price) || price <= 0 || !std::isfinite(margin) || margin < 0 || !std::isfinite(premium))
            // 无效价格或保证金置 -1，使资金门禁拒绝开仓而非用零值放行。
            result.account.required_open_funds = -1;
        else if (result.account.required_open_funds >= 0)
            result.account.required_open_funds +=
                (margin + premium) * (instrument->ProductClass == YD_PC_Options ? 3 : 1);
    } else
        result.account.required_open_funds = -1;
}
// 分开核对今昨及多空，防止净零掩盖双向旧仓；零行必须来自完整查询。
// 分开核对今昨与多空四格，防止净零掩盖双向旧仓。
void YdSnapshotWorker::read_positions(RawYdSnapshot &result, std::size_t index) {
    const auto [id, instrument] = instruments_[index];
    auto &position = result.account.positions[index];
    position.instrument = id;
    YDExtendedPositionFilter positions{-1, -1, -1, instrument, nullptr, nullptr, &account_};
    // YDExtendedPositionFilter 过滤账户、合约与投机标志，结果由 managed 释放。
    auto rows = managed(api_.findExtendedPositions(&positions));
    if (rows->getCount() < 0 || rows->getCount() > 12)
        throw std::runtime_error("持仓查询容量异常");
    std::array<bool, 4> seen{};
    for (int i = 0; i < rows->getCount(); ++i) {
        const auto *row = rows->get(i);
        if (!row || row->getAccount() != &account_ || row->getInstrument() != instrument ||
            row->HedgeFlag != YD_HF_Speculation ||
            (row->PositionDate != YD_PSD_Today && row->PositionDate != YD_PSD_History) ||
            (row->PositionDirection != YD_PD_Long && row->PositionDirection != YD_PD_Short) || row->Position < 0)
            throw std::runtime_error("持仓作用域无效");
        // 四格槽位由方向（多/空）与持仓日期（今/昨）唯一确定。
        const auto slot =
            (row->PositionDirection == YD_PD_Long ? 0U : 2U) + (row->PositionDate == YD_PSD_Today ? 0U : 1U);
        if (seen[slot])
            throw std::runtime_error("重复持仓行");
        seen[slot] = true;
        // 冻结量含开仓、平仓、执行与放弃执行四类，全部累加。
        std::array<Quantity *, 4> quantities{&position.long_today, &position.long_history, &position.short_today,
                                             &position.short_history};
        *quantities[slot] = row->Position;
        if (row->OpenFrozen < 0 || row->CloseFrozen < 0 || row->ExecFrozen < 0 || row->AbandonExecFrozen < 0)
            throw std::runtime_error("冻结数量无效");
        position.frozen +=
            static_cast<Quantity>(row->OpenFrozen) + row->CloseFrozen + row->ExecFrozen + row->AbandonExecFrozen;
    }
}
// 同时查在途与全量订单；零行必须来自完整枚举。
void YdSnapshotWorker::read_orders(RawYdSnapshot &result, const YDInstrument *instrument) {
    // 零行来自完整枚举，不能调用create=true制造一条空持仓来证明平仓。
    // 过滤器用 1<<YD_YOF_Normal 只看普通报单，排除组合、行权等特殊业务。
    YDOrderFilter filter{-1, -1, 1 << YD_YOF_Normal, nullptr, instrument, nullptr, nullptr, &account_};
    auto pending = managed(api_.findPendingOrders(&filter));
    if (pending->getCount() < 0)
        throw std::runtime_error("在途查询无效");
    // 活动订单数用于与两次采样的稳定性比对。
    result.account.active_orders += static_cast<std::size_t>(pending->getCount());
    auto orders = managed(api_.findOrders(&filter));
    if (orders->getCount() < 0 || static_cast<std::size_t>(orders->getCount()) > order_capacity - result.orders_count)
        throw std::runtime_error("订单查询容量耗尽");
    for (int i = 0; i < orders->getCount(); ++i) {
        const auto *row = orders->get(i);
        if (!row || row->m_pAccount != &account_ || row->m_pInstrument != instrument)
            throw std::runtime_error("订单作用域无效");
        result.instruments[result.orders_count] = instrument->InstrumentRef;
        result.orders[result.orders_count++] = *row;
    }
}
// 成交查询按合约过滤，容量不得超过账本 fill_capacity。
void YdSnapshotWorker::read_trades(RawYdSnapshot &result, const YDInstrument *instrument) {
    YDTradeFilter trade_filter{-1, -1, instrument, nullptr, nullptr, &account_};
    // YDTradeFilter 结果同样由 managed 释放。
    auto trades = managed(api_.findTrades(&trade_filter));
    if (trades->getCount() < 0 || static_cast<std::size_t>(trades->getCount()) > fill_capacity - result.trades_count)
        throw std::runtime_error("成交查询容量耗尽");
    for (int i = 0; i < trades->getCount(); ++i) {
        const auto *row = trades->get(i);
        if (!row || row->m_pAccount != &account_ || row->m_pInstrument != instrument)
            throw std::runtime_error("成交作用域无效");
        result.trades[result.trades_count++] = *row;
    }
}
} // namespace option_arb::runtime
