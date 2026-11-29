#pragma once

#include <cstdint>

namespace cx7000 {
inline constexpr std::uint32_t min_watchdog_ms = 100;
inline constexpr std::uint32_t max_watchdog_ms = 86'400'000;

// The receiver advances this from its own millisecond clock, including when
// the sender has stopped. Call accept only for a complete output image.
class OutputWatchdog {
public:
    bool accept(std::uint32_t sequence, std::uint32_t timeout_ms, std::uint32_t now_ms)
    {
        if (!sequence || timeout_ms < min_watchdog_ms || timeout_ms > max_watchdog_ms) return false;
        const auto advance = sequence - sequence_;
        if (sequence_ && (!advance || advance >= 0x80000000U)) return false;
        sequence_ = sequence;
        received_ms_ = now_ms;
        timeout_ms_ = timeout_ms;
        return true;
    }

    bool live(std::uint32_t now_ms)
    {
        if (now_ms - received_ms_ >= timeout_ms_) timeout_ms_ = 0;
        return timeout_ms_ != 0;
    }

    std::uint32_t sequence() const { return sequence_; }
    void disarm() { timeout_ms_ = 0; }

private:
    std::uint32_t sequence_{};
    std::uint32_t received_ms_{};
    std::uint32_t timeout_ms_{};
};
}
