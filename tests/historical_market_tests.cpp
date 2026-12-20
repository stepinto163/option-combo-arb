#include "option_arb/adapters/historical/market.hpp"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
using namespace option_arb;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x))                                                                                                      \
            throw std::runtime_error(#x);                                                                              \
    } while (false)
int main() {
    auto directory =
        std::filesystem::temp_directory_path() /
        ("historical-contract-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        std::filesystem::create_directory(directory);
        historical::Market market(500000, true, {}, {}, directory, 7600, 0, 0);
        auto ledger = std::make_unique<OrderLedger>();
        const auto reference = (1ULL << 32) + 1;
        OutboundOrder order{{{1, 1, reference}, 1, 86000, 1}, 1, Side::Buy, OpenClose::Open};
        CHECK(ledger->add_intent({1, 1, 1, 1, Side::Buy, OpenClose::Open, 1}) == Result::Applied);
        CHECK(ledger->reserve(order.request) == Result::Applied);
        market.set_time({20260511, 34200, 1000000});
        CHECK(market.submit(order) == SubmitResult::AcceptedLocally);
        CHECK(ledger->submit_result(order.request.key, SubmitResult::AcceptedLocally) == Result::Applied);
        CHECK(market.take_events().empty());
        CHECK(market.submit(order) == SubmitResult::NotSent);
        market.set_time({20260511, 34200, 1499999});
        market.acknowledge_cancels();
        CHECK(market.take_events().empty());
        market.set_time({20260511, 34200, 1500000});
        market.acknowledge_cancels();
        auto events = market.take_events();
        CHECK(events.size() == 1);
        CHECK(events[0].update.state == OrderState::Working);
        CHECK(ledger->update(events[0].update) == Result::Applied);
        market.audit(*ledger);
        CHECK(ledger->request_cancel(order.request.key) == Result::Applied);
        CHECK(market.cancel(order.request.key) == SubmitResult::AcceptedLocally);
        market.set_time({20260511, 34200, 1999999});
        market.acknowledge_cancels();
        CHECK(market.take_events().empty());
        market.set_time({20260511, 34200, 2000000});
        market.acknowledge_cancels();
        events = market.take_events();
        CHECK(events.size() == 1);
        CHECK(events[0].update.state == OrderState::Canceled);
        CHECK(ledger->update(events[0].update) == Result::Applied);
        market.audit(*ledger);
        auto empty = std::make_unique<OrderLedger>();
        bool mismatch = false;
        try {
            market.audit(*empty);
        } catch (const std::runtime_error &) {
            mismatch = true;
        }
        CHECK(mismatch);
        bool backwards = false;
        try {
            market.set_time({20260511, 34200, 1000000});
        } catch (const std::logic_error &) {
            backwards = true;
        }
        CHECK(backwards);
        market.reset_session();
        market.audit(*empty);
        std::filesystem::remove_all(directory);
        std::cout << "PASS delayed acknowledgement/cancel, identity, independent audit, virtual clock\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
