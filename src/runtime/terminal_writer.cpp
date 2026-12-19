#include "option_arb/runtime/management.hpp"
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <stdexcept>
namespace option_arb::runtime {
namespace {
std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}
void identifier(const std::string &value) {
    if (value.empty() || value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") !=
                             std::string::npos)
        throw std::runtime_error("终端合约标识无效");
}
} // namespace
// 本文件只在管理线程使用流和磁盘；业务线程只投递定长值。
void ManagementBridge::emit(const char *type, const std::string &fields) {
    if (terminal_directory_.empty())
        return;
    terminal_stream_ << "{\"seq\":" << ++sequence_ << ",\"type\":\"" << type << "\"," << fields << "}\n";
    terminal_stream_.flush();
    if (!terminal_stream_)
        throw std::runtime_error("易达终端事件写入失败");
}
void ManagementBridge::open_terminal() {
    if (terminal_directory_.empty())
        return;
    std::filesystem::create_directories(terminal_directory_);
    terminal_stream_.open(terminal_directory_ / "events.jsonl", std::ios::binary);
    if (!terminal_stream_)
        throw std::runtime_error("无法创建易达终端事件文件");
    emit("hello", "\"schema\":1,\"environment\":\"yd_test_execution\",\"epoch\":\"" + std::to_string(epoch_) + "\"");
    for (const auto &item : instruments_) {
        identifier(item.symbol);
        identifier(item.exchange);
        std::ostringstream out;
        out << "\"instrument\":" << item.spec.instrument << ",\"symbol\":\"" << item.symbol << "\",\"exchange\":\""
            << item.exchange << "\",\"product\":\"futures\",\"multiplier\":" << item.spec.multiplier
            << ",\"tick_size\":" << static_cast<double>(item.spec.tick_size) / item.spec.price_scale;
        emit("contract", out.str());
    }
}
void ManagementBridge::write_event(const ManagementEvent &event) {
    if (terminal_directory_.empty())
        return;
    const auto instrument = event.trade ? event.fill.instrument : event.intent.instrument;
    const auto spec = std::find_if(instruments_.begin(), instruments_.end(),
                                   [instrument](const auto &item) { return item.spec.instrument == instrument; });
    if (spec == instruments_.end())
        throw std::runtime_error("终端事件合约未注册");
    const auto key = event.trade ? event.fill.order : event.order.request.key;
    const auto side = event.trade ? event.fill.side : event.intent.side;
    const auto offset = event.trade ? event.fill.open_close : event.intent.open_close;
    std::ostringstream out;
    out << std::setprecision(17) << "\"wall_ms\":" << event.wall_ms
        << ",\"time_source\":\"core_observed\",\"session\":\"" << key.session << "\",\"reference\":\"" << key.reference
        << "\",\"instrument\":" << instrument << ",\"side\":" << static_cast<unsigned>(side)
        << ",\"offset\":" << static_cast<unsigned>(offset)
        << ",\"quantity\":" << (event.trade ? event.fill.quantity : event.order.request.quantity) << ",\"price\":"
        << static_cast<double>(event.trade ? event.fill.price : event.order.request.limit_price) /
               spec->spec.price_scale;
    if (event.trade) {
        out << ",\"trade_id\":\"" << event.fill.key.exchange << '.' << event.fill.key.trading_day << '.'
            << event.fill.key.scope << '.' << event.fill.key.reference << "\"";
    } else {
        out << ",\"filled\":" << event.order.filled << ",\"state\":" << static_cast<unsigned>(event.order.state)
            << ",\"cancel_pending\":" << std::boolalpha << event.order.cancel_pending;
    }
    emit(event.trade ? "trade" : "order", out.str());
}
// 资金是最近一次稳定独立查询；其新鲜度与核心运行心跳分开，缺失字段写null。
void ManagementBridge::write_terminal_snapshot(const ManagementSnapshot &value) {
    if (terminal_directory_.empty())
        return;
    std::ostringstream out;
    out << std::setprecision(17) << std::boolalpha << "\"epoch\":\"" << epoch_ << "\",\"session\":\"" << value.cycle
        << "\",\"wall_ms\":" << wall_ms() << ",\"trading_day\":" << value.trading_day << ",\"paused\":" << value.paused
        << ",\"ready\":" << value.ready << ",\"alive\":" << value.alive << ",\"finished\":" << value.finished
        << ",\"clock_paused\":false,\"orders\":" << value.orders << ",\"fills\":" << value.fills
        << ",\"active_orders\":" << value.active_orders
        << ",\"active_combos\":" << (value.positions != Quantities{} ? 1 : 0)
        << ",\"reconciliations\":" << value.verifications << ",\"gate\":\""
        << (value.ready || value.finished ? "trading" : "not_ready") << "\",\"positions\":[";
    for (std::size_t i = 0; i < instruments_.size(); ++i) {
        if (i)
            out << ',';
        out << "{\"instrument\":" << instruments_[i].spec.instrument << ",\"quantity\":" << value.positions[i]
            << ",\"price\":" << (value.positions[i] ? value.average_prices[i] : 0) << '}';
    }
    out << "],\"funds_valid\":" << value.funds_valid << ",\"funds_current\":" << value.funds_current
        << ",\"funds_generation\":\"" << value.funds_generation << "\",\"funds_captured_ns\":\""
        << value.funds_captured_ns << "\",\"broker_positions\":[";
    for (std::size_t i = 0; i < value.broker_position_count; ++i) {
        if (i)
            out << ',';
        const auto &position = value.broker_positions[i];
        out << "{\"instrument\":" << position.instrument << ",\"long_today\":" << position.long_today
            << ",\"long_history\":" << position.long_history << ",\"short_today\":" << position.short_today
            << ",\"short_history\":" << position.short_history << ",\"frozen\":" << position.frozen << '}';
    }
    out << "],\"funds_source\":\"YD SDK independent account "
           "view\",\"frozen\":null,\"interest\":null,\"stress_available\":null"
        << ",\"valuation_stale\":" << !value.funds_current;
    if (value.funds_valid) {
        out << ",\"equity\":" << value.equity << ",\"broker_balance\":" << value.balance
            << ",\"margin\":" << value.margin << ",\"available\":" << value.available
            << ",\"fees\":" << value.commission;
    } else {
        out << ",\"equity\":null,\"broker_balance\":null,\"margin\":null,"
               "\"available\":null,\"fees\":null";
    }
    emit("snapshot", out.str());
}
} // namespace option_arb::runtime
