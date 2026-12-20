#include "option_arb/backtest/csv_replay.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>
#include <string_view>

namespace option_arb {
namespace {
constexpr MonoNs second = 1'000'000'000;
constexpr const char* header = "trade_date,symbol,exch_time,price,volume,turnover,position,bid_price_1,bid_price_2,bid_price_3,bid_price_4,bid_price_5,ask_price_1,ask_price_2,ask_price_3,ask_price_4,ask_price_5,bid_volume_1,bid_volume_2,bid_volume_3,bid_volume_4,bid_volume_5,ask_volume_1,ask_volume_2,ask_volume_3,ask_volume_4,ask_volume_5";

std::int64_t integer(std::string_view value) {
    std::int64_t result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || result < 0) {
        throw std::runtime_error("CSV数值无效");
    }
    return result;
}

PriceUnits price(std::string_view text) {
    if (text.empty()) { return 0; }
    const auto point = text.find('.');
    const auto whole = integer(text.substr(0, point));
    if (whole > max_price / 10) { throw std::runtime_error("CSV价格越界"); }
    PriceUnits fraction = 0;
    if (point != std::string_view::npos) {
        const auto tail = text.substr(point + 1);
        if (tail.empty() || tail.front() < '0' || tail.front() > '9' ||
            tail.find_first_not_of('0', 1) != std::string_view::npos) {
            throw std::runtime_error("CSV价格不能精确转换为0.1点");
        }
        fraction = tail.front() - '0';
    }
    return whole * 10 + fraction;
}
}

void scale_replay_depth(Book& book, unsigned retained_percent) {
    if (retained_percent == 0 || retained_percent > 100) {
        throw std::invalid_argument("深度保留比例必须为1到100的整数百分比");
    }
    if (retained_percent == 100) {
        return;
    }
    for (const bool bid : {true, false}) {
        auto& levels = bid ? book.bids : book.asks;
        auto& count = bid ? book.bid_count : book.ask_count;
        const auto original = levels;
        const auto original_count = count;
        levels = {};
        count = 0;
        for (std::size_t index = 0; index < original_count; ++index) {
            const auto quantity = original[index].quantity * retained_percent / 100;
            if (quantity > 0) {
                levels[count++] = {original[index].price, quantity};
            }
        }
        // 无可执行档时仅留下原始价格作为指示估值；count=0禁止策略/撮合使用。
        // 资金模型同时标记估值不可执行，不能把空盘口当成零价格资产。
        if (count == 0) {
            levels[0].price = original[0].price;
        }
    }
}

CsvTickReader::CsvTickReader(const std::filesystem::path& path, InstrumentId instrument,
                           std::uint32_t day, std::size_t day_index, unsigned retained_percent, bool allow_empty)
    : input_(path), symbol_(path.stem().string()), day_(day), base_((day_index + 1) * 86400ULL * second),
      retained_percent_(retained_percent), allow_empty_(allow_empty) {
    if (retained_percent == 0 || retained_percent > 100) {
        throw std::invalid_argument("深度保留比例必须为1到100的整数百分比");
    }
    std::string first;
    if (!std::getline(input_, first)) { throw std::runtime_error("无法读取CSV: " + path.string()); }
    if (!first.empty() && first.back() == '\r') { first.pop_back(); }
    if (first.starts_with("\xef\xbb\xbf")) { first.erase(0, 3); }
    if (first != header) { throw std::runtime_error("CSV列头不匹配: " + path.string()); }
    tick_.book.instrument = instrument;
}

bool CsvTickReader::next() {
    std::string line;
    if (!std::getline(input_, line)) {
        if (input_.bad() || (rows_ == 0 && !allow_empty_)) { throw std::runtime_error("CSV为空或读取失败: " + symbol_); }
        return false;
    }
    if (!line.empty() && line.back() == '\r') { line.pop_back(); }
    std::array<std::string_view, 27> fields;
    const std::string_view source(line);
    std::size_t start = 0;
    for (std::size_t index = 0; index < fields.size(); ++index) {
        const auto end = source.find(',', start);
        if ((index + 1 == fields.size()) != (end == std::string_view::npos)) {
            throw std::runtime_error("CSV列数错误: " + symbol_);
        }
        fields[index] = source.substr(start, end == std::string_view::npos ? end : end - start);
        start = end + 1;
    }
    if (integer(fields[0]) != day_ || fields[1] != symbol_) { throw std::runtime_error("CSV日期或合约身份不符"); }
    const auto stamp = fields[2];
    if (stamp.size() != 26 || stamp[4] != '-' || stamp[7] != '-' || stamp[10] != ' ' ||
        stamp[13] != ':' || stamp[16] != ':' || stamp[19] != '.' ||
        integer(stamp.substr(0, 4)) * 10000 + integer(stamp.substr(5, 2)) * 100 + integer(stamp.substr(8, 2)) != day_) {
        throw std::runtime_error("CSV时间格式或日期错误");
    }
    const auto hour = integer(stamp.substr(11, 2));
    const auto minute = integer(stamp.substr(14, 2));
    const auto seconds = integer(stamp.substr(17, 2));
    if (hour > 23 || minute > 59 || seconds > 59) { throw std::runtime_error("CSV时分秒越界"); }
    const auto tod = static_cast<MonoNs>(hour * 3600 + minute * 60 + seconds) * second + integer(stamp.substr(20, 6)) * 1000;
    if (!((tod >= 34200 * second && tod <= 41400 * second) || (tod >= 46800 * second && tod <= 54000 * second))) {
        throw std::runtime_error("CSV记录超出约定交易时段");
    }
    auto& book = tick_.book;
    const auto now = base_ + tod;
    if (now <= previous_) { throw std::runtime_error("CSV时间重复或倒序: " + symbol_); }
    previous_ = now;
    const auto volume = integer(fields[4]);
    if (volume < volume_) { throw std::runtime_error("CSV累计成交量倒退"); }
    volume_ = volume;
    tick_.last = price(fields[3]);
    book.sequence = ++rows_;
    book.clock_epoch = 1;
    book.received_ns = now;
    book.exchange_ns = static_cast<std::int64_t>(now);
    book.resolution_ns = 100'000'000;
    book.trading_day = day_;
    book.continuous = (tod >= 34200 * second && tod < 41400 * second) || (tod >= 46800 * second && tod < 53820 * second);
    book.bid_count = 0;
    book.ask_count = 0;
    for (const bool bid : {true, false}) {
        auto& levels = bid ? book.bids : book.asks;
        auto& count = bid ? book.bid_count : book.ask_count;
        bool empty = false;
        for (std::size_t index = 0; index < book_depth; ++index) {
            levels[index] = {price(fields[(bid ? 7 : 12) + index]), integer(fields[(bid ? 17 : 22) + index])};
            const auto& level = levels[index];
            if (level.quantity == 0) { empty = true; continue; }
            if (empty || level.quantity > max_quantity || level.price <= 0 || level.price > max_price || level.price % 2 != 0 ||
                (index > 0 && (bid ? level.price >= levels[index - 1].price : level.price <= levels[index - 1].price))) {
                throw std::runtime_error("CSV五档价量、空洞或排列错误: " + symbol_);
            }
            ++count;
        }
    }
    if (book.bid_count && book.ask_count && book.bids[0].price > book.asks[0].price) { throw std::runtime_error("CSV买卖盘口交叉"); }
    // 在reader边界转换，保证已知盘口与供模拟柜台使用的后盘口遵循相同规则。
    scale_replay_depth(book, retained_percent_);
    return true;
}

std::vector<ReplayMatch> match_next_quote(const Book& book, MonoNs now, std::vector<RestingReplayOrder>& orders,
                                         std::size_t depth_limit) {
    if (depth_limit == 0 || depth_limit > book_depth) {
        throw std::invalid_argument("撮合深度必须是1到5档");
    }
    std::vector<ReplayMatch> result;
    if (!book.continuous || book.received_ns != now || book.bid_count == 0 || book.ask_count == 0) { return result; }
    std::array<Quantity, book_depth> bid_available{};
    std::array<Quantity, book_depth> ask_available{};
    for (std::size_t level = 0; level < depth_limit; ++level) {
        bid_available[level] = book.bids[level].quantity;
        ask_available[level] = book.asks[level].quantity;
    }
    for (std::size_t index = 0; index < orders.size(); ++index) {
        auto& resting = orders[index];
        const auto& order = resting.order;
        if (!resting.active || order.instrument != book.instrument || now < resting.eligible_at ||
            (resting.cancel_at != 0 && resting.cancel_at <= now)) { continue; }
        const bool buy = order.side == Side::Buy;
        const auto count = std::min(depth_limit, buy ? book.ask_count : book.bid_count);
        // 每档独立扣量，后续订单不能重复消费前面订单吃过的数量。
        for (std::size_t level = 0; level < count && resting.active; ++level) {
            const auto executable = buy ? book.asks[level].price : book.bids[level].price;
            auto& available = buy ? ask_available[level] : bid_available[level];
            if (buy ? executable > order.request.limit_price : executable < order.request.limit_price) {
                break;
            }
            const auto quantity = std::min(available, order.request.quantity - resting.filled);
            if (quantity <= 0) {
                continue;
            }
            resting.filled += quantity;
            available -= quantity;
            resting.active = resting.filled != order.request.quantity;
            result.push_back({index, quantity, executable});
        }
    }
    return result;
}
}
