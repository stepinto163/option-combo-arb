#include "option_arb/infrastructure/virtual_clock.hpp"
#include <algorithm>
#include <stdexcept>
#include <tuple>

namespace option_arb {

VirtualClock::VirtualClock(std::uint64_t epoch) : epoch_(epoch) {
    if (epoch == 0) {
        throw std::invalid_argument("时钟世代不可为零");
    }
}

Result VirtualClock::arm(TimerToken token, MonoNs deadline) {
    if (token.id == 0 || token.generation == 0 || token.epoch != epoch_ || deadline <= now_) {
        return Result::Invalid;
    }
    for (std::size_t index = 0; index < count_; ++index) {
        auto& timer = timers_[index];
        if (timer.expiry.token.id == token.id) {
            if (token.generation <= timer.expiry.token.generation) {
                return Result::Stale;
            }
            timer = {{token, deadline}, true};
            return Result::Applied;
        }
    }
    if (count_ == timer_capacity) {
        return Result::Capacity;
    }
    timers_[count_++] = {{token, deadline}, true};
    return Result::Applied;
}

Result VirtualClock::disarm(TimerToken token) {
    for (std::size_t index = 0; index < count_; ++index) {
        auto& timer = timers_[index];
        if (timer.expiry.token == token && timer.active) {
            timer.active = false;
            return Result::Applied;
        }
    }
    return Result::Stale;
}

std::span<const TimerExpiry> VirtualClock::advance(std::uint64_t epoch, MonoNs time) {
    if (epoch != epoch_ || time < now_) {
        throw std::invalid_argument("单调时间倒退或时钟世代不一致");
    }
    now_ = time;
    std::size_t expired_count = 0;
    for (std::size_t index = 0; index < count_; ++index) {
        auto& timer = timers_[index];
        if (timer.active && timer.expiry.deadline <= now_) {
            expired_[expired_count++] = timer.expiry;
            timer.active = false;
        }
    }
    std::sort(expired_.begin(), expired_.begin() + expired_count, [](const auto& left, const auto& right) {
        return std::tie(left.deadline, left.token.id) < std::tie(right.deadline, right.token.id);
    });
    return {expired_.data(), expired_count};
}

}
