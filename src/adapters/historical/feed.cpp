#include "option_arb/adapters/historical/market.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
namespace option_arb::historical {
Feed::Feed(const std::filesystem::path &folder, const BacktestUniverse &universe, std::uint32_t day,
           std::size_t day_index, unsigned retained_percent) {
    const auto symbols = universe.symbols();
    for (std::size_t index = 0; index < symbols.size(); ++index) {
        ids_.push_back(universe.instrument_id(index));
        readers_.push_back(std::make_unique<CsvTickReader>(folder / (symbols[index] + ".csv"), ids_.back(), day,
                                                           day_index, retained_percent,
                                                           universe.allow_empty_options && index != 0));
        available_.push_back(readers_.back()->next());
    }
    if (!available_[0])
        throw std::runtime_error("历史市场缺少首笔期货行情");
}
bool Feed::subscribe(InstrumentId instrument) {
    if (std::find(ids_.begin(), ids_.end(), instrument) == ids_.end())
        return false;
    subscribed_.insert(instrument);
    return true;
}
MonoNs Feed::next_time() const {
    MonoNs result = std::numeric_limits<MonoNs>::max();
    for (std::size_t i = 0; i < readers_.size(); ++i)
        if (available_[i])
            result = std::min(result, readers_[i]->tick().book.received_ns);
    return result;
}
std::vector<Book> Feed::publish(MonoNs now) {
    if (now != next_time())
        throw std::logic_error("历史市场只能发布当前到时批次");
    std::vector<Book> batch;
    for (std::size_t i = 0; i < readers_.size(); ++i) {
        if (available_[i] && readers_[i]->tick().book.received_ns == now) {
            if (subscribed_.contains(ids_[i]))
                batch.push_back(readers_[i]->tick().book);
            available_[i] = readers_[i]->next();
        }
    }
    return batch;
}
std::map<InstrumentId, Book> Feed::future_quotes() const {
    std::map<InstrumentId, Book> result;
    for (std::size_t i = 0; i < readers_.size(); ++i)
        if (available_[i])
            result.emplace(ids_[i], readers_[i]->tick().book);
    return result;
}
CsvTick Feed::first_future() const {
    return readers_[0]->tick();
}
std::size_t Feed::rows(std::size_t index) const {
    return readers_.at(index)->rows();
}
} // namespace option_arb::historical
