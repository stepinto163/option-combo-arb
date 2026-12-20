#pragma once
#include "option_arb/application/reconciliation.hpp"
#include "option_arb/infrastructure/gateway.hpp"
#include <ydApi.h>
#include <atomic>
#include <vector>
#include <memory>
namespace option_arb::runtime {
struct SnapshotRequest {
    std::uint64_t id{}, cycle{}, revision{};
};
struct RawYdSnapshot {
    SnapshotRequest request;
    std::string error;
    BrokerSnapshot account;
    std::array<YDOrder, order_capacity> orders{};
    std::array<int, order_capacity> instruments{};
    std::array<YDTrade, fill_capacity> trades{};
    std::size_t orders_count{}, trades_count{};
    int account_ref{};
};
// SDK文档将find*标为慢接口；独立控制线程查询，交易线程只收复制后的有界快照。
class YdSnapshotWorker final {
  public:
    YdSnapshotWorker(YDExtendedApi &api, const YDAccount &account,
                     std::vector<std::pair<InstrumentId, const YDInstrument *>> instruments,
                     std::uint32_t logical_account, std::atomic<std::uint64_t> &generation);
    ~YdSnapshotWorker();
    bool request(SnapshotRequest request);
    std::shared_ptr<RawYdSnapshot> pop();
    void stop();

  private:
    void run();
    void capture(RawYdSnapshot &result);
    void read_instrument(RawYdSnapshot &result, std::size_t index);
    void estimate_open_funds(RawYdSnapshot &result, const YDInstrument *instrument);
    void read_positions(RawYdSnapshot &result, std::size_t index);
    void read_orders(RawYdSnapshot &result, const YDInstrument *instrument);
    void read_trades(RawYdSnapshot &result, const YDInstrument *instrument);
    YDExtendedApi &api_;
    const YDAccount &account_;
    std::vector<std::pair<InstrumentId, const YDInstrument *>> instruments_;
    std::uint32_t logical_account_;
    std::atomic<std::uint64_t> &generation_;
    CallbackQueue<SnapshotRequest, 2> requests_;
    CallbackQueue<std::shared_ptr<RawYdSnapshot>, 2> responses_;
    std::atomic<bool> stopping_{}, pending_{};
    std::thread worker_;
};
} // namespace option_arb::runtime
