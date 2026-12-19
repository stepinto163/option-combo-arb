#include "option_arb/runtime/yd_snapshot.hpp"
#include "option_arb/runtime/session.hpp"
#include <chrono>
#include <cmath>
#include <algorithm>
#include <memory>
#include <stdexcept>
namespace option_arb::runtime {
namespace {
template <class T> struct QueryDeleter {
    void operator()(YDQueryResult<T> *result) const {
        if (result)
            result->destroy();
    }
};
template <class T> auto managed(YDQueryResult<T> *value) {
    if (!value)
        throw std::runtime_error("易达快照查询返回空结果对象");
    return std::unique_ptr<YDQueryResult<T>, QueryDeleter<T>>(value);
}
} // namespace
YdSnapshotWorker::YdSnapshotWorker(YDExtendedApi &api, const YDAccount &account,
                                   std::vector<std::pair<InstrumentId, const YDInstrument *>> instruments,
                                   std::uint32_t logical_account, std::atomic<std::uint64_t> &generation)
    : api_(api), account_(account), instruments_(std::move(instruments)), logical_account_(logical_account),
      generation_(generation) {
    if (instruments_.empty() || instruments_.size() > 3)
        throw std::invalid_argument("对账最多三腿");
    worker_ = std::thread([this] { run(); });
}
YdSnapshotWorker::~YdSnapshotWorker() {
    stop();
}
void YdSnapshotWorker::stop() {
    stopping_ = true;
    if (worker_.joinable())
        worker_.join();
}
bool YdSnapshotWorker::request(SnapshotRequest request) {
    if (stopping_ || pending_.exchange(true))
        return false;
    if (!requests_.push(request)) {
        pending_ = false;
        return false;
    }
    return true;
}
std::shared_ptr<RawYdSnapshot> YdSnapshotWorker::pop() {
    auto result = responses_.pop();
    if (result)
        pending_ = false;
    return result ? *result : nullptr;
}
void YdSnapshotWorker::run() {

    while (!stopping_) {
        auto request = requests_.pop();
        if (!request) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        auto first = std::make_unique<RawYdSnapshot>();
        auto second = std::make_shared<RawYdSnapshot>();
        first->request = *request;
        second->request = *request;
        try {
            // SDK资金为柜台初始资金加独立回报重算结果，不声称是交易所原子快照。
            api_.recalcMarginAndPositionProfit();
            capture(*first);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            capture(*second);
            second->account.stable = first->account.stable && second->account.stable &&
                                     first->account.generation == second->account.generation &&
                                     first->account.positions == second->account.positions &&
                                     first->orders_count == second->orders_count &&
                                     first->trades_count == second->trades_count &&
                                     first->account.active_orders == second->account.active_orders;
        } catch (const std::exception &error) {
            second->account.stable = false;
            second->error = error.what();
        } catch (...) {
            second->account.stable = false;
            second->error = "未知SDK查询异常";
        }
        responses_.push(second);
    }
}
void YdSnapshotWorker::capture(RawYdSnapshot &result) {
    auto &account = result.account;
    account.request = result.request.id;
    account.cycle = result.request.cycle;
    account.ledger_revision = result.request.revision;
    account.account = logical_account_;
    account.connection_epoch = 1;
    account.trading_day = api_.getTradingDay();
    account.generation = generation_.load();
    result.account_ref = account_.AccountRef;
    account.position_count = instruments_.size();
    for (std::size_t i = 0; i < instruments_.size(); ++i)
        read_instrument(result, i);
    const auto *funds = api_.getExtendedAccount(&account_);
    if (!funds || funds->m_pAccount != &account_)
        throw std::runtime_error("资金快照缺失");
    account.available = funds->usable();
    account.balance = funds->Balance;
    account.margin = funds->Margin;
    account.equity = funds->marketValue();
    account.commission = funds->Commission;
    account.funds_complete =
        std::isfinite(account.available) && std::isfinite(account.balance) && std::isfinite(account.margin) && std::isfinite(account.equity) && std::isfinite(account.commission);
    account.orders_complete = account.trades_complete = account.positions_complete = true;
    account.captured_ns = now_ns();
    account.stable = account.generation == generation_.load();
}
void YdSnapshotWorker::read_instrument(RawYdSnapshot &result, std::size_t index) {
    const auto *instrument = instruments_[index].second;
    estimate_open_funds(result, instrument);
    read_positions(result, index);
    read_orders(result, instrument);
    read_trades(result, instrument);
}
// 开仓预算按最保守方向估算；不把余额当成可用资金，也不在交易热路径查询保证金。
void YdSnapshotWorker::estimate_open_funds(RawYdSnapshot &result, const YDInstrument *instrument) {
    if (instrument->m_pMarketData) {
        const auto &quote = *instrument->m_pMarketData;
        const double price = std::max(quote.AskPrice, quote.BidPrice);
        const double margin =
            std::max(api_.getMarginPerLot(instrument, YD_HF_Speculation, YD_D_Buy, price, &account_),
                     api_.getMarginPerLot(instrument, YD_HF_Speculation, YD_D_Sell, price, &account_));
        const double premium = instrument->ProductClass == YD_PC_Options ? price * instrument->Multiple : 0;
        if (!std::isfinite(price) || price <= 0 || !std::isfinite(margin) || margin < 0 || !std::isfinite(premium))
            result.account.required_open_funds = -1;
        else if (result.account.required_open_funds >= 0)
            result.account.required_open_funds +=
                (margin + premium) * (instrument->ProductClass == YD_PC_Options ? 3 : 1);
    } else
        result.account.required_open_funds = -1;
}
// 分开核对今昨及多空，防止净零掩盖双向旧仓；零行必须来自完整查询。
void YdSnapshotWorker::read_positions(RawYdSnapshot &result, std::size_t index) {
    const auto [id, instrument] = instruments_[index];
    auto &position = result.account.positions[index];
    position.instrument = id;
    YDExtendedPositionFilter positions{-1, -1, -1, instrument, nullptr, nullptr, &account_};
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
        const auto slot =
            (row->PositionDirection == YD_PD_Long ? 0U : 2U) + (row->PositionDate == YD_PSD_Today ? 0U : 1U);
        if (seen[slot])
            throw std::runtime_error("重复持仓行");
        seen[slot] = true;
        std::array<Quantity *, 4> quantities{&position.long_today, &position.long_history, &position.short_today,
                                             &position.short_history};
        *quantities[slot] = row->Position;
        if (row->OpenFrozen < 0 || row->CloseFrozen < 0 || row->ExecFrozen < 0 || row->AbandonExecFrozen < 0)
            throw std::runtime_error("冻结数量无效");
        position.frozen +=
            static_cast<Quantity>(row->OpenFrozen) + row->CloseFrozen + row->ExecFrozen + row->AbandonExecFrozen;
    }
}
void YdSnapshotWorker::read_orders(RawYdSnapshot &result, const YDInstrument *instrument) {
    // 零行来自完整枚举，不能调用create=true制造一条空持仓来证明平仓。
    YDOrderFilter filter{-1, -1, 1 << YD_YOF_Normal, nullptr, instrument, nullptr, nullptr, &account_};
    auto pending = managed(api_.findPendingOrders(&filter));
    if (pending->getCount() < 0)
        throw std::runtime_error("在途查询无效");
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
void YdSnapshotWorker::read_trades(RawYdSnapshot &result, const YDInstrument *instrument) {
    YDTradeFilter trade_filter{-1, -1, instrument, nullptr, nullptr, &account_};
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
