#include "option_arb/simulation/portfolio_simulation.hpp"
#include "option_arb/domain/product_family.hpp"

namespace option_arb {

PortfolioSimulationProfile synthetic_portfolio_v1() {
    PortfolioSimulationProfile result;
    auto& policy = result.policy;
    policy.acknowledgement = SimulationChoice::ExplicitSimulationOnly;
    policy.trading_days[0] = 20261120;
    policy.trading_days[1] = 20261123;
    policy.trading_days[2] = 20261124;
    policy.day_count = 3;
    policy.account = 1;
    policy.session = 10;
    policy.clock_epoch = 1;
    policy.max_active_combos = 2;
    policy.utilization_limit_bps = 8000;
    policy.funds_freshness_ns = 10'000'000'000;
    policy.submit_budget_per_day = 60;
    policy.cancel_budget_per_day = 60;
    policy.morning_open = 34200;
    policy.morning_close = 41400;
    policy.afternoon_open = 46800;
    policy.close = 54000;
    policy.last_open = 53400;
    policy.strike_step_points = 100;
    policy.relaxation_seconds = {37800, 48600, 52200};
    policy.exit_threshold_tenths = {-5, -10, -15, -20};
    policy.force_exit_second = 53400;
    policy.final_exit_second = 53700;
    for (std::size_t index = 0; index < result.candidates.size(); ++index) {
        auto& config = result.candidates[index];
        const auto underlying = static_cast<std::uint32_t>(index / 5 + 1);
        const auto strike = static_cast<PriceUnits>(38000 + index % 5 * 1000);
        config.spec.target = {1, 3, 3};
        config.spec.trading_day = 20261120;
        config.spec.clock_epoch = 1;
        config.spec.contracts[0] = {{underlying * 100 + 1, 10, 1, 300, 1}, ContractKind::Future, underlying, 20261218, 0, 1, 100000};
        config.spec.contracts[1] = {{static_cast<InstrumentId>(1000 + index * 2), 10, 1, 100, 1}, ContractKind::Call, underlying, 20261218, strike, 1, 100000};
        config.spec.contracts[2] = {{static_cast<InstrumentId>(1001 + index * 2), 10, 1, 100, 1}, ContractKind::Put, underlying, 20261218, strike, 1, 100000};
        const auto family_id = underlying == 1 ? ProductFamilyId::IF_IO : ProductFamilyId::IH_HO;
        const auto& family = product_family(family_id);
        const std::array<ListedContract, 3> listed{{
            {config.spec.contracts[0], family.future_product, family.exchange},
            {config.spec.contracts[1], family.option_product, family.exchange},
            {config.spec.contracts[2], family.option_product, family.exchange}}};
        config.spec = make_combo(family_id, listed, config.spec.trading_day, config.spec.clock_epoch);
        config.quotes = {10'000'000'000, 100'000'000, 1'000'000, 1000};
        config.quotes.market_data_mode = MarketDataMode::OfflineSimulation;
        auto& execution = config.execution;
        execution.acknowledgement = SimulationChoice::ExplicitSimulationOnly;
        execution.limit_policy = LimitPolicy::TopOfBookOnly;
        execution.version = 1;
        execution.open_threshold = 50;
        execution.repair_threshold = 30;
        execution.exit_threshold = -5;
        execution.opening_timeout = 1'000'000'000;
        execution.observation_timeout = 500'000'000;
        execution.cancel_timeout = 200'000'000;
        execution.exit_timeout = 2'000'000'000;
        execution.verification_timeout = 300'000'000;
        execution.max_repairs = 2;
        execution.max_close_rounds = 3;
        execution.submit_budget = 30;
        execution.cancel_budget = 30;
        execution.reprice_zero_fill = true;
        execution.open_fee_per_lot = {1, 2, 3};
        execution.close_fee_per_lot = {4, 5, 6};
        config.close_yesterday_fees = {1, 2, 3};
        config.margin_reservation = 3000;
    }
    return result;
}

}
