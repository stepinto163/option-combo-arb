#pragma once
#include "option_arb/application/channels.hpp"
#include "option_arb/backtest/capital.hpp"
#include "option_arb/backtest/probability_matcher.hpp"
#include <functional>
#include "option_arb/backtest/strategy.hpp"
#include <set>
namespace option_arb::historical {
class Market;
// 文件及未来盘口只属于市场端；策略只能拿到已经推进到虚拟时刻的批次。
class Feed final : public MarketDataChannel {
  public:
    Feed(const std::filesystem::path &folder, const BacktestUniverse &universe, std::uint32_t day,
         std::size_t day_index, unsigned retained_percent);
    ChannelId id() const noexcept override {
        return 901;
    }
    bool subscribe(InstrumentId instrument) override;
    MonoNs next_time() const;
    std::vector<Book> publish(MonoNs now);
    CsvTick first_future() const;
    std::size_t rows(std::size_t index) const;

  private:
    friend class Market;
    std::map<InstrumentId, Book> future_quotes() const;
    std::vector<std::unique_ptr<CsvTickReader>> readers_;
    std::vector<InstrumentId> ids_;
    std::vector<bool> available_;
    std::set<InstrumentId> subscribed_;
};
struct PositionCost {
    Quantity quantity{};
    std::int64_t cost_cents{};
};
struct AccountedFill {
    TradeFill fill;
    std::int64_t fee_cents{};
    std::int64_t realized_cents{};
};
using ProbabilityObserver =
    std::function<void(const OutboundOrder &, const Book &, const Book *, const ProbabilityEvidence &)>;
// 同一执行接口可被易达、CTP或此离线市场实现；不向策略暴露撮合器和下一张盘口。
class Market final : public ExecutionChannel {
  public:
    Market(MonoNs latency, bool probabilistic, ProbabilityPolicy probability, CapitalPolicy capital,
           const std::filesystem::path &output, int first_strike, std::int64_t future_fee, std::int64_t option_fee);
    ChannelId id() const noexcept override {
        return 901;
    }
    std::uint32_t account() const noexcept override {
        return 1;
    }
    bool ready() const noexcept override {
        return true;
    }
    SubmitResult submit(const OutboundOrder &order) override;
    SubmitResult cancel(OrderKey key) override;
    void set_time(SessionTime time);
    void reset_session();
    MonoNs next_cancel() const;
    MonoNs next_arrival() const;
    void acknowledge_cancels();
    void match(const std::vector<Book> &batch, const std::map<InstrumentId, Book> &known, const Feed &feed);
    std::vector<ExecutionEvent> take_events();
    void audit(const OrderLedger &ledger) const;
    Quantities positions(std::size_t owner, const ComboSpec &spec) const;
    const AccountedFill &accounting(TradeKey key) const;
    const std::vector<RestingReplayOrder> &orders() const {
        return orders_;
    }
    const std::map<InstrumentId, PositionCost> &costs() const {
        return costs_;
    }
    const std::uint64_t &trade_sequence() const {
        return trade_sequence_;
    }
    const std::int64_t &gross() const {
        return gross_;
    }
    const std::int64_t &fees() const {
        return fees_;
    }
    BacktestCapital capital;
    ProbabilityObserver observe_probability;

  private:
    void emit_order(const RestingReplayOrder &order, OrderState state);
    void apply_fill(const TradeFill &fill);
    void collect_probability(const std::map<InstrumentId, Book> &known, const std::map<InstrumentId, Book> &future);
    SessionTime time_;
    MonoNs latency_;
    bool probabilistic_;
    ProbabilityMatcher matcher_;
    std::int64_t future_fee_;
    std::int64_t option_fee_;
    std::vector<RestingReplayOrder> orders_;
    std::vector<bool> acknowledged_;
    std::vector<AccountedFill> fills_;
    std::vector<ExecutionEvent> events_;
    std::map<InstrumentId, PositionCost> costs_;
    std::map<std::pair<std::size_t, InstrumentId>, Quantity> positions_;
    std::uint64_t trade_sequence_{};
    std::int64_t gross_{};
    std::int64_t fees_{};
};
} // namespace option_arb::historical
