#pragma once

#include <cstdint>

namespace cx7000 {

enum class NativeServiceError : std::uint32_t {
    none, invalid_clock, unsupported_firmware, invalid_task, task_not_running,
    invalid_timeout, already_armed, not_armed, task_changed, deadline_changed,
    unprivileged
};

struct NativeWatchdogInfo {
    std::uint32_t firmware_base{}, task{}, tick_count{}, remaining_ticks{};
    std::uint32_t task_state{}, wait_ticks{};
};
static_assert(sizeof(NativeWatchdogInfo) == 24);

// The native scheduler's interrupt watchdog counts configured RTOS ticks.
// tick_100ns must come from the verified Start Interrupt boot command.
constexpr std::uint32_t native_watchdog_ticks(std::uint32_t timeout_ms, std::uint32_t tick_100ns)
{
    if (!timeout_ms || timeout_ms > 60'000 || !tick_100ns || tick_100ns > 10'000'000) return 0;
    const auto ticks = (std::uint64_t(timeout_ms) * 10'000 + tick_100ns - 1) / tick_100ns;
    return ticks && ticks <= 0xffffffffU ? static_cast<std::uint32_t>(ticks) : 0;
}

// EXPERIMENTAL: direct expiry has wedged the PLC service task in hardware
// testing. A separately verified exception-recovery scope is required before
// production use; this low-level class must not be enabled by default.
// This binds only the independently checked CX7000 runtime ABI. It does not
// replace the kernel interrupt, install an interrupt handler, or modify another
// task. Enter before constructors/setup/loop, and leave after they return.
// A hung task is interrupted by the firmware, without a Linux connection.
// Hardware validation of the resulting exception/output behavior is required.
class NativeCpuWatchdog {
public:
    bool probe(std::uint32_t clock_import);
    bool enter(std::uint32_t clock_import, std::uint32_t timeout_ms, std::uint32_t tick_100ns);
    bool leave();
    bool active() const { return active_; }
    bool owns_deadline() const { return owned_; }
    std::uint32_t prior_ticks() const { return prior_ticks_; }
    std::uint32_t start_tick() const { return start_tick_; }
    NativeServiceError error() const { return error_; }
    const NativeWatchdogInfo& info() const { return info_; }

private:
    bool fail(NativeServiceError error) { error_ = error; return false; }
    NativeWatchdogInfo info_{};
    NativeServiceError error_{};
    std::uint32_t prior_ticks_{}, start_tick_{}, armed_ticks_{};
    bool active_{}, owned_{};
};

}
