#include "option_arb/adapters/ctp/execution_channel.hpp"
#include "option_arb/adapters/ctp/ctp_gateway.hpp"

namespace option_arb::ctp {
std::optional<ExecutionEvent> ExecutionAdapter::consume(const Event &event) {
    check_owner();
    if (event.channel != Channel::Trader || event.epoch != connection_epoch_)
        return std::nullopt;
    if (event.kind == EventKind::Disconnected || event.kind == EventKind::Error) {
        return fault({}, event.error);
    }
    if (event.kind == EventKind::LiveOrder) {
        if (const auto *row = std::get_if<CThostFtdcOrderField>(&event.payload))
            return on_order(*row);
    } else if (event.kind == EventKind::LiveTrade) {
        if (const auto *row = std::get_if<CThostFtdcTradeField>(&event.payload))
            return on_trade(*row);
    } else if (event.kind == EventKind::InsertResponse && event.error) {
        if (const auto *row = std::get_if<CThostFtdcInputOrderField>(&event.payload))
            return on_insert_error(*row, event.error);
        return fault({}, event.error);
    } else if (event.kind == EventKind::CancelResponse && event.error) {
        if (const auto *row = std::get_if<CThostFtdcInputOrderActionField>(&event.payload)) {
            return on_cancel_error(text(row->OrderRef), row->FrontID, row->SessionID, event.error);
        }
        if (const auto *row = std::get_if<CThostFtdcOrderActionField>(&event.payload)) {
            return on_cancel_error(text(row->OrderRef), row->FrontID, row->SessionID, event.error);
        }
        return fault({}, event.error);
    }
    return std::nullopt;
}
} // namespace option_arb::ctp
