#pragma once

#include "option_arb/domain/types.hpp"
#include <array>
#include <mutex>
#include <optional>
#include <thread>
#include <type_traits>

namespace option_arb {

// 当前只读接入使用互斥保护的有界MPSC队列；不假定SDK只有一个生产线程。
// 满队列永久置位，消费者必须终止本次观察。不得覆盖旧事件或静默合并行情。
template<class T, std::size_t Capacity>
class CallbackQueue final {
    static_assert(Capacity > 0);
    static_assert(std::is_nothrow_copy_assignable_v<T>);
public:
    bool push(const T& event) {
        std::lock_guard lock(mutex_);
        if (size_ == Capacity || overflowed_) {
            overflowed_ = true;
            ++dropped_;
            return false;
        }
        values_[(head_ + size_) % Capacity] = event;
        ++size_;
        return true;
    }

    std::optional<T> pop() {
        std::lock_guard lock(mutex_);
        if (size_ == 0) {
            return std::nullopt;
        }
        T event = values_[head_];
        head_ = (head_ + 1) % Capacity;
        --size_;
        return event;
    }

    std::size_t dropped() const {
        std::lock_guard lock(mutex_);
        return dropped_;
    }

    bool empty() const {
        std::lock_guard lock(mutex_);
        return size_ == 0;
    }

private:
    mutable std::mutex mutex_;
    std::array<T, Capacity> values_{};
    std::size_t head_{};
    std::size_t size_{};
    std::size_t dropped_{};
    bool overflowed_{};
};

enum class QueryKind { Instruments, Orders, Trades, Positions, Funds };
const char* name(QueryKind kind);

struct QueryReceipt {
    QueryKind kind{};
    int request_id{};
    std::uint64_t connection_epoch{};
    std::uint32_t trading_day{};
    bool has_row{};
    bool last{};
    int error{};
};

// 只证明响应完整性，不证明柜台与策略账本一致，更不是原子账户快照。
// begin与accept只能由创建线程调用；SDK回调先排队。
class QueryAudit final {
public:
    QueryAudit(std::uint64_t epoch, std::uint32_t trading_day);
    Result begin(QueryKind kind, int request_id, MonoNs now, MonoNs timeout);
    Result accept(const QueryReceipt& receipt, MonoNs now);
    void account_event();
    void fail();
    void advance(MonoNs now);
    bool complete() const;
    bool failed() const;
    bool dirty() const;
    bool pending() const;
    std::size_t rows(QueryKind kind) const;

private:
    void owner() const;
    void tick(MonoNs now);
    std::thread::id owner_{std::this_thread::get_id()};
    std::uint64_t epoch_{};
    std::uint32_t day_{};
    int last_request_{};
    std::optional<QueryKind> pending_;
    MonoNs now_{};
    MonoNs deadline_{};
    std::array<bool, 5> completed_{};
    std::array<std::size_t, 5> rows_{};
    bool failed_{};
    bool dirty_{};
};

}
