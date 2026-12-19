#include "option_arb/infrastructure/gateway.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace option_arb {
namespace {
std::size_t index(QueryKind kind) {
    const auto result = static_cast<std::size_t>(kind);
    if (result >= 5) {
        throw std::invalid_argument("未知查询类别");
    }
    return result;
}
}

const char* name(QueryKind kind) {
    constexpr std::array names{"instruments", "orders", "trades", "positions", "funds"};
    return names[index(kind)];
}

QueryAudit::QueryAudit(std::uint64_t epoch, std::uint32_t trading_day)
    : epoch_(epoch), day_(trading_day) {
    if (epoch == 0 || trading_day == 0) {
        throw std::invalid_argument("查询缺少连接世代或交易日");
    }
}

void QueryAudit::owner() const {
    if (std::this_thread::get_id() != owner_) {
        throw std::logic_error("查询状态只能由核心线程访问");
    }
}

void QueryAudit::tick(MonoNs now) {
    owner();
    if (now < now_) {
        failed_ = true;
    }
    now_ = now;
    if (pending_ && now >= deadline_) {
        failed_ = true;
    }
}

Result QueryAudit::begin(QueryKind kind, int request_id, MonoNs now, MonoNs timeout) {
    tick(now);
    const auto slot = index(kind);
    if (failed_ || pending_) {
        return Result::Blocked;
    }
    if (request_id <= last_request_ || timeout == 0 || timeout > std::numeric_limits<MonoNs>::max() - now) {
        return Result::Invalid;
    }
    pending_ = kind;
    last_request_ = request_id;
    deadline_ = now + timeout;
    completed_[slot] = false;
    // 同类合约可逐个查询；累计行数，任一失败均不能给出完整观察结果。
    return Result::Applied;
}

Result QueryAudit::accept(const QueryReceipt& receipt, MonoNs now) {
    tick(now);
    if (failed_) {
        return Result::Blocked;
    }
    if (receipt.connection_epoch != epoch_ || receipt.request_id != last_request_ || !pending_) {
        return Result::Stale;
    }
    if (receipt.kind != *pending_ || receipt.trading_day != day_ || receipt.error != 0) {
        failed_ = true;
        return Result::Conflict;
    }
    const auto slot = index(receipt.kind);
    if (receipt.has_row) {
        if (rows_[slot] == 100'000) {
            failed_ = true;
            return Result::Capacity;
        }
        ++rows_[slot];
    }
    if (receipt.last) {
        completed_[slot] = true;
        pending_.reset();
    }
    return Result::Applied;
}

void QueryAudit::account_event() {
    owner();
    dirty_ = true;
}

void QueryAudit::fail() {
    owner();
    failed_ = true;
}

void QueryAudit::advance(MonoNs now) { tick(now); }
bool QueryAudit::failed() const { owner(); return failed_; }
bool QueryAudit::dirty() const { owner(); return dirty_; }
bool QueryAudit::pending() const { owner(); return pending_.has_value(); }
std::size_t QueryAudit::rows(QueryKind kind) const { owner(); return rows_[index(kind)]; }
bool QueryAudit::complete() const {
    owner();
    return !failed_ && !dirty_ && !pending_ && std::all_of(completed_.begin(), completed_.end(), [](bool done) { return done; });
}

}
