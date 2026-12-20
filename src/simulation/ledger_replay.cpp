#include "option_arb/simulation/ledger_replay.hpp"
#include "option_arb/domain/order_ledger.hpp"
#include "option_arb/infrastructure/virtual_clock.hpp"
#include <charconv>
#include <istream>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace option_arb {
namespace {

class Fields {
public:
    explicit Fields(const std::string& line) : stream_(line) {}
    std::string word() {
        std::string result;
        if (!(stream_ >> result)) {
            throw std::invalid_argument("事件字段不足");
        }
        return result;
    }
    template<class T> T number() {
        const auto text = word();
        T result{};
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
            throw std::invalid_argument("事件数值格式或范围错误");
        }
        return result;
    }
    OrderKey order_key() {
        OrderKey key;
        key.account = number<std::uint32_t>();
        key.session = number<std::uint64_t>();
        key.reference = number<std::uint64_t>();
        return key;
    }
    Side side() {
        const auto value = word();
        if (value == "buy") { return Side::Buy; }
        if (value == "sell") { return Side::Sell; }
        throw std::invalid_argument("未知买卖方向");
    }
    OpenClose open_close() {
        const auto value = word();
        if (value == "open") { return OpenClose::Open; }
        if (value == "close_today") { return OpenClose::CloseToday; }
        if (value == "close_yesterday") { return OpenClose::CloseYesterday; }
        throw std::invalid_argument("未知开平标志");
    }
    OrderState state() {
        const auto value = word();
        for (const auto state : {OrderState::PendingSubmit, OrderState::Working, OrderState::PartFilled,
                                OrderState::Filled, OrderState::Canceled, OrderState::Rejected, OrderState::Unknown}) {
            if (value == name(state)) { return state; }
        }
        throw std::invalid_argument("未知订单状态");
    }
    void end() {
        std::string extra;
        if (stream_ >> extra) {
            throw std::invalid_argument("事件存在多余字段");
        }
    }
private:
    std::istringstream stream_;
};

void snapshot(const OrderLedger& ledger, std::ostream& output) {
    output << " gate=" << name(ledger.gate()) << " trades=" << ledger.fill_count()
           << " orphans=" << ledger.orphan_count() << " overflows=" << ledger.overflow_count() << '\n';
    for (std::size_t index = 0; index < ledger.order_count(); ++index) {
        const auto& order = ledger.order_at(index);
        const auto totals = ledger.exposure(order.request.intent);
        output << "  order=" << order.request.key.account << ':' << order.request.key.session << ':'
               << order.request.key.reference << " intent=" << order.request.intent << " state=" << name(order.state)
               << " filled=" << order.filled << " reported=" << order.reported_fill
               << " reserved=" << ledger.reserved(order) << " value=" << order.fill_value
               << " cancel=" << order.cancel_pending << " uncertain=" << order.uncertain << " conflict=" << order.conflict
               << " intent_totals=" << totals.filled << ',' << totals.reserved << ',' << totals.remaining << '\n';
    }
}

}

void replay(std::istream& input, std::ostream& output) {
    OrderLedger ledger;
    VirtualClock clock(1);
    std::string line;
    std::size_t line_number = 0;
    std::uint64_t sequence = 0;
    bool header = false;
    output << "P0_TRACE 1 clock_epoch=1 mode=offline\n";
    while (std::getline(input, line)) {
        ++line_number;
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#') {
            continue;
        }
        try {
            Fields fields(line);
            if (!header) {
                if (fields.word() != "P0" || fields.number<unsigned>() != 1) {
                    throw std::invalid_argument("需要P0 1格式头");
                }
                fields.end();
                header = true;
                continue;
            }
            const auto time = fields.number<MonoNs>();
            const auto operation = fields.word();
            for (const auto& expired : clock.advance(1, time)) {
                ledger.require_recovery();
                output << "event=" << ++sequence << " time=" << expired.deadline << " timer=" << expired.token.id
                       << ':' << expired.token.generation << " result=expired";
                snapshot(ledger, output);
            }
            Result result = Result::Applied;
            if (operation == "INTENT") {
                LegIntent value;
                value.id = fields.number<IntentId>();
                value.combo_id = fields.number<std::uint64_t>();
                value.account = fields.number<std::uint32_t>();
                value.instrument = fields.number<InstrumentId>();
                value.side = fields.side();
                value.open_close = fields.open_close();
                value.target = fields.number<Quantity>();
                fields.end();
                result = ledger.add_intent(value);
            } else if (operation == "ORDER") {
                OrderRequest value;
                value.key = fields.order_key();
                value.intent = fields.number<IntentId>();
                value.limit_price = fields.number<PriceUnits>();
                value.quantity = fields.number<Quantity>();
                fields.end();
                result = ledger.reserve(value);
            } else if (operation == "SUBMIT") {
                const auto key = fields.order_key();
                const auto value = fields.word();
                fields.end();
                if (value == "local") { result = ledger.submit_result(key, SubmitResult::AcceptedLocally); }
                else if (value == "not_sent") { result = ledger.submit_result(key, SubmitResult::NotSent); }
                else if (value == "unknown") { result = ledger.submit_result(key, SubmitResult::OutcomeUnknown); }
                else { throw std::invalid_argument("未知提交结果"); }
            } else if (operation == "UPDATE") {
                OrderUpdate value;
                value.order = fields.order_key();
                value.state = fields.state();
                value.original_quantity = fields.number<Quantity>();
                value.cumulative_fill = fields.number<Quantity>();
                const auto unfilled = fields.number<Quantity>();
                if (unfilled >= 0) { value.terminal_unfilled = unfilled; }
                else if (unfilled != -1) { throw std::invalid_argument("未知撤销量必须写-1"); }
                fields.end();
                result = ledger.update(value);
            } else if (operation == "FILL") {
                TradeFill value;
                value.key.account = fields.number<std::uint32_t>();
                value.key.exchange = fields.number<std::uint32_t>();
                value.key.trading_day = fields.number<std::uint32_t>();
                value.key.scope = fields.number<std::uint64_t>();
                value.key.reference = fields.number<std::uint64_t>();
                value.order = fields.order_key();
                value.instrument = fields.number<InstrumentId>();
                value.side = fields.side();
                value.open_close = fields.open_close();
                value.quantity = fields.number<Quantity>();
                value.price = fields.number<PriceUnits>();
                fields.end();
                result = ledger.fill(value);
            } else if (operation == "CANCEL" || operation == "CANCEL_FAIL") {
                const auto key = fields.order_key();
                fields.end();
                result = operation == "CANCEL" ? ledger.request_cancel(key) : ledger.cancel_failed(key);
            } else if (operation == "TIMER" || operation == "DISARM") {
                TimerToken token;
                token.id = fields.number<std::uint64_t>();
                token.generation = fields.number<std::uint64_t>();
                token.epoch = fields.number<std::uint64_t>();
                if (operation == "TIMER") {
                    const auto deadline = fields.number<MonoNs>();
                    fields.end();
                    result = clock.arm(token, deadline);
                } else {
                    fields.end();
                    result = clock.disarm(token);
                }
                if (result == Result::Capacity || result == Result::Invalid) {
                    ledger.require_recovery();
                }
            } else if (operation == "RECOVER" || operation == "ADVANCE") {
                fields.end();
                if (operation == "RECOVER") { ledger.require_recovery(); }
            } else if (operation == "EXPECT") {
                const auto id = fields.number<IntentId>();
                const auto filled = fields.number<Quantity>();
                const auto reserved = fields.number<Quantity>();
                const auto remaining = fields.number<Quantity>();
                const auto gate = fields.word();
                fields.end();
                const auto actual = ledger.exposure(id);
                if (actual.filled != filled || actual.reserved != reserved || actual.remaining != remaining ||
                    gate != name(ledger.gate())) {
                    throw std::runtime_error("账本断言不满足");
                }
            } else {
                throw std::invalid_argument("未知回放操作");
            }
            output << "event=" << ++sequence << " time=" << time << " input=[" << line << "] result=" << name(result);
            snapshot(ledger, output);
        } catch (const std::exception& error) {
            throw std::runtime_error("回放第" + std::to_string(line_number) + "行: " + error.what());
        }
    }
    if (!header || input.bad()) {
        throw std::runtime_error("回放输入为空或读取失败");
    }
    output << "END events=" << sequence << '\n';
    output.flush();
    if (!output) {
        throw std::runtime_error("回放输出写入失败");
    }
}

}
