#pragma once

#include "option_arb/application/portfolio.hpp"
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace option_arb {

struct CsvTick {
    Book book;
    PriceUnits last{};
};

// 离线容量压力：逐档向下取整，移除零数量档；不修改成交概率参数。
void scale_replay_depth(Book& book, unsigned retained_percent);

// 原始CSV直接转换为离线Book；接收时钟/序号仅为回放身份，不认证上游服务。
class CsvTickReader final {
public:
    CsvTickReader(const std::filesystem::path& path, InstrumentId instrument,
                  std::uint32_t day, std::size_t day_index, unsigned retained_percent = 100, bool allow_empty = false);
    bool next();
    const CsvTick& tick() const { return tick_; }
    std::size_t rows() const { return rows_; }
private:
    std::ifstream input_;
    std::string symbol_;
    std::uint32_t day_;
    MonoNs base_;
    CsvTick tick_;
    std::size_t rows_{};
    MonoNs previous_{};
    std::int64_t volume_{};
    unsigned retained_percent_{100};
    bool allow_empty_{};
};

// 保留同一盘口的可消耗数量，多个模拟订单不得重复使用同一档数量。
struct RestingReplayOrder {
    OutboundOrder order;
    MonoNs eligible_at{};
    MonoNs cancel_at{};
    Quantity filled{};
    bool active{true};
    bool arrival_processed{};
    MonoNs last_attempt_book_ns{};
};

struct ReplayMatch {
    std::size_t order_index{};
    Quantity quantity{};
    PriceUnits price{};
};

std::vector<ReplayMatch> match_next_quote(const Book& book, MonoNs now,
                                         std::vector<RestingReplayOrder>& orders, std::size_t depth_limit = 1);

}
