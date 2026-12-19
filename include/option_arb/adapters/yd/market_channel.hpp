#pragma once
#include "option_arb/adapters/yd/execution_channel.hpp"
namespace option_arb::yd {
class MarketTransport {
  public:
    virtual ~MarketTransport() = default;
    virtual bool subscribe(const YDInstrument &instrument) = 0;
};
class ApiMarketTransport final : public MarketTransport {
  public:
    explicit ApiMarketTransport(YDApi &api) : api_(api) {}
    bool subscribe(const YDInstrument &instrument) override {
        return api_.subscribe(&instrument);
    }

  private:
    YDApi &api_;
};
class MarketAdapter final : public MarketDataChannel {
  public:
    MarketAdapter(FeedIdentity feed, std::uint64_t clock_epoch, MarketTransport &transport);
    ChannelId id() const noexcept override {
        return static_cast<ChannelId>(feed_.source_id);
    }
    void add_instrument(InstrumentSpec spec, const YDInstrument &instrument);
    bool subscribe(InstrumentId instrument) override;
    std::optional<Book> on_quote(const YDMarketData &quote, MonoNs received);

  private:
    struct Binding {
        InstrumentSpec spec{};
        const YDInstrument *native{};
        std::uint64_t sequence{};
    };
    FeedIdentity feed_;
    std::uint64_t epoch_;
    MarketTransport &transport_;
    std::thread::id owner_;
    std::array<Binding, 64> bindings_{};
    std::size_t count_{};
};
} // namespace option_arb::yd
