#pragma once
#include "option_arb/application/channels.hpp"
#include "option_arb/adapters/ctp/ctp_gateway.hpp"
namespace option_arb::ctp {
class MarketTransport {
  public:
    virtual ~MarketTransport() = default;
    virtual int subscribe(std::string_view symbol) = 0;
};
class ApiMarketTransport final : public MarketTransport {
  public:
    explicit ApiMarketTransport(CThostFtdcMdApi &api) : api_(api) {}
    int subscribe(std::string_view symbol) override {
        char storage[81]{};
        assign(storage, symbol);
        char *symbols[]{storage};
        return api_.SubscribeMarketData(symbols, 1);
    }

  private:
    CThostFtdcMdApi &api_;
};
class MarketAdapter final : public MarketDataChannel {
  public:
    MarketAdapter(FeedIdentity feed, std::uint64_t clock_epoch, std::uint32_t day, MarketTransport &transport);
    ChannelId id() const noexcept override {
        return static_cast<ChannelId>(feed_.source_id);
    }
    void add_instrument(Instrument instrument);
    bool subscribe(InstrumentId instrument) override;
    std::optional<Book> on_quote(const CThostFtdcDepthMarketDataField &row, MonoNs received);

  private:
    struct Binding {
        Instrument instrument{};
        std::uint64_t sequence{};
        std::int64_t exchange_ns{};
    };
    FeedIdentity feed_;
    std::uint64_t epoch_;
    std::uint32_t day_;
    MarketTransport &transport_;
    std::thread::id owner_;
    std::array<Binding, 64> bindings_{};
    std::size_t count_{};
};
} // namespace option_arb::ctp
