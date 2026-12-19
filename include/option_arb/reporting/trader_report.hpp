#pragma once

#include "option_arb/application/portfolio.hpp"
#include <iosfwd>
#include <map>
#include <string>
#include <vector>

namespace option_arb {

enum class ReportMode { Trace, Trader };

// 仅供离线控制台使用；从结构化事件和账本读取，不参与交易决策。
class TraderReport {
public:
    explicit TraderReport(std::ostream& output);
    void configure(std::uint32_t id, const ComboSpec& spec, const ExecutionPolicy& policy);
    void clock(MonoNs now, std::uint32_t day = 0, unsigned second = 0);
    void book(const Book& book, Result result);
    void submit(const OutboundOrder& order, const ActionContext& context, SubmitResult result);
    void cancel(OrderKey key, const ActionContext& context, SubmitResult result);
    void alert(const char* reason, const ActionContext& context);
    void decision(const Decision& decision, const ActionContext& context);
    void fill(std::uint32_t id, const TradeFill& fill, Result result);
    void update(std::uint32_t id, const OrderUpdate& update, Result result);
    void event(const std::string& operation, Result result);
    void snapshot(std::uint32_t id, const ComboEngine& engine);
    void account(const PortfolioEngine& portfolio);
    void funds(const AccountFunds& funds, Result result);
    void finish(std::uint32_t id, const ComboEngine& engine);
    void finish_run(std::size_t submits, std::size_t cancels, bool complete);

private:
    struct Candidate {
        ComboSpec spec;
        ExecutionPolicy policy;
        std::string last_snapshot;
        std::uint64_t last_cycle{};
        std::uint64_t announced_cycle{};
        ComboState last_state{ComboState::Idle};
    };
    const Contract& contract(std::uint32_t id, InstrumentId instrument) const;
    void prefix(std::uint32_t id);
    std::ostream& output_;
    std::map<std::uint32_t, Candidate> candidates_;
    std::string timestamp_;
    std::string last_account_;
    std::vector<std::string> actions_;
    std::map<std::uint32_t, std::string> last_alerts_;
    MonoNs now_{};
    std::size_t fill_reports_{};
};

}
