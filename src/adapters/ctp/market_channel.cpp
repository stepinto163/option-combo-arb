#include "option_arb/adapters/ctp/market_channel.hpp"
#include <limits>
#include <stdexcept>
namespace option_arb::ctp {
MarketAdapter::MarketAdapter(FeedIdentity feed, std::uint64_t epoch, std::uint32_t day, MarketTransport &transport)
    : feed_(feed), epoch_(epoch), day_(day), transport_(transport), owner_(std::this_thread::get_id()) {
    if (!feed.source_id || feed.source_id > std::numeric_limits<ChannelId>::max() || !feed.session_id || !epoch ||
        !day) {
        throw std::invalid_argument("CTP行情源身份不完整");
    }
}
void MarketAdapter::add_instrument(Instrument value) {
    if (owner_ != std::this_thread::get_id() || count_ == bindings_.size() || !value.spec.instrument ||
        value.symbol.empty()) {
        throw std::invalid_argument("CTP行情合约映射无效");
    }
    for (std::size_t index = 0; index < count_; ++index) {
        if (bindings_[index].instrument.spec.instrument == value.spec.instrument ||
            bindings_[index].instrument.symbol == value.symbol) {
            throw std::invalid_argument("CTP行情合约映射重复");
        }
    }
    bindings_[count_++].instrument = std::move(value);
}
bool MarketAdapter::subscribe(InstrumentId instrument) {
    if (owner_ != std::this_thread::get_id())
        return false;
    for (std::size_t index = 0; index < count_; ++index) {
        if (bindings_[index].instrument.spec.instrument == instrument)
            return transport_.subscribe(bindings_[index].instrument.symbol) == 0;
    }
    return false;
}
std::optional<Book> MarketAdapter::on_quote(const CThostFtdcDepthMarketDataField &row, MonoNs received) {
    if (owner_ != std::this_thread::get_id())
        throw std::logic_error("行情转换必须由所属写者处理");
    for (std::size_t index = 0; index < count_; ++index) {
        auto &binding = bindings_[index];
        if (binding.instrument.symbol != text(row.InstrumentID))
            continue;
        if (binding.sequence == std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("行情序号耗尽");
        const auto sequence = ++binding.sequence;
        auto converted = book(row, binding.instrument, day_, epoch_, sequence, received);
        if (converted)
            binding.exchange_ns = converted->exchange_ns;
        Book result = converted.value_or(Book{});
        result.instrument = binding.instrument.spec.instrument;
        result.sequence = sequence;
        result.clock_epoch = epoch_;
        result.received_ns = received;
        result.trading_day = day_;
        result.exchange_ns = binding.exchange_ns;
        // 无效盘口也向下游发失效事件；字段有五档不代表服务能力已核实。
        result.feed = {FeedService::Unknown,  feed_.source_id,       feed_.session_id, false, 0,
                       converted.has_value(), !converted.has_value()};
        return result;
    }
    return std::nullopt;
}
} // namespace option_arb::ctp
