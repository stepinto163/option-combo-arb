#include "option_arb/adapters/yd/market_channel.hpp"
#include "option_arb/adapters/numeric.hpp"
#include <limits>
#include <stdexcept>
namespace option_arb::yd {
MarketAdapter::MarketAdapter(FeedIdentity feed, std::uint64_t epoch, MarketTransport &transport)
    : feed_(feed), epoch_(epoch), transport_(transport), owner_(std::this_thread::get_id()) {
    if (!feed.source_id || feed.source_id > std::numeric_limits<ChannelId>::max() || !feed.session_id || !epoch) {
        throw std::invalid_argument("易达行情源身份不完整");
    }
}
void MarketAdapter::add_instrument(InstrumentSpec spec, const YDInstrument &instrument) {
    if (owner_ != std::this_thread::get_id() || count_ == bindings_.size() || !spec.instrument ||
        adapter::price_units(instrument.Tick, spec.price_scale) != spec.tick_size) {
        throw std::invalid_argument("易达行情合约映射无效");
    }
    for (std::size_t index = 0; index < count_; ++index) {
        if (bindings_[index].spec.instrument == spec.instrument ||
            bindings_[index].native->InstrumentRef == instrument.InstrumentRef) {
            throw std::invalid_argument("易达行情合约映射重复");
        }
    }
    bindings_[count_++] = {spec, &instrument, 0};
}
bool MarketAdapter::subscribe(InstrumentId instrument) {
    if (owner_ != std::this_thread::get_id())
        return false;
    for (std::size_t index = 0; index < count_; ++index) {
        if (bindings_[index].spec.instrument == instrument)
            return transport_.subscribe(*bindings_[index].native);
    }
    return false;
}
std::optional<Book> MarketAdapter::on_quote(const YDMarketData &quote, MonoNs received) {
    if (owner_ != std::this_thread::get_id())
        throw std::logic_error("行情转换必须由所属写者处理");
    for (std::size_t index = 0; index < count_; ++index) {
        auto &binding = bindings_[index];
        if (binding.native->InstrumentRef != quote.InstrumentRef)
            continue;
        if (binding.sequence == std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("行情序号耗尽");
        return market_book(quote, binding.spec, feed_, ++binding.sequence, epoch_, received);
    }
    return std::nullopt;
}
} // namespace option_arb::yd
