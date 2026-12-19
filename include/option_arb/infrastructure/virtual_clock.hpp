#pragma once

#include "option_arb/domain/types.hpp"
#include <array>
#include <span>

namespace option_arb {

struct TimerToken {
    std::uint64_t id{};
    std::uint64_t generation{};
    std::uint64_t epoch{};
    bool operator==(const TimerToken&) const = default;
};

struct TimerExpiry {
    TimerToken token;
    MonoNs deadline{};
};

class VirtualClock final {
public:
    explicit VirtualClock(std::uint64_t epoch);
    Result arm(TimerToken token, MonoNs deadline);
    Result disarm(TimerToken token);
    std::span<const TimerExpiry> advance(std::uint64_t epoch, MonoNs time);
    MonoNs now() const { return now_; }

private:
    struct Timer {
        TimerExpiry expiry;
        bool active{};
    };
    std::uint64_t epoch_;
    MonoNs now_{};
    std::array<Timer, timer_capacity> timers_{};
    std::size_t count_{};
    std::array<TimerExpiry, timer_capacity> expired_{};
};

}
