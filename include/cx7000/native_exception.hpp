#pragma once

#include "cx7000/native_services.hpp"
#include <cstddef>
#include <cstdint>

namespace cx7000
{
// Experimental until repeated expiry, recovery and ADS/PLC health have passed
// on the physical controller. A watchdog abort skips user C++ destructors.
enum class NativeExceptionResult : std::uint32_t
{
    completed,
    watchdog,
    unavailable,
    service_error,
    invalid_context,
    existing_deadline
};
struct NativeExceptionInfo
{
    std::uint32_t exception_code{}, interrupted_pc{}, interrupted_sp{}, native_frame{};
    std::uint32_t task{}, firmware_base{};
    std::uint32_t validation_stage{}; // last successful boundary; research diagnostics
    std::uint32_t cpu_control{}, cpu_ipsr{};
    NativeServiceError service_error{};
};

namespace detail
{
struct alignas(8) NativeSavedContext
{
    std::uint32_t callee[8]; // r4-r11
    std::uint32_t sp, lr, control, primask, basepri, faultmask, fpscr, reserved;
    std::uint64_t fp_callee[8]; // d8-d15 (s16-s31)
};
static_assert(sizeof(NativeSavedContext) == 128);
static_assert(offsetof(NativeSavedContext, sp) == 32);
static_assert(offsetof(NativeSavedContext, fp_callee) == 64);
} // namespace detail

class NativeExceptionScope
{
  public:
    using Function = void (*)(void *);
    NativeExceptionResult run(std::uint32_t clock_import, std::uint32_t timeout_ms, std::uint32_t tick_100ns,
                              Function function, void *argument);
    const NativeExceptionInfo &info() const { return info_; }

  private:
    static void invoke(void *);
    static void exception(void *, const std::uint32_t *);
    bool restore();
    detail::NativeSavedContext saved_{};
    NativeCpuWatchdog watchdog_{};
    NativeExceptionInfo info_{};
    Function function_{};
    void *argument_{};
    std::uint32_t clock_{}, timeout_{}, tick_{}, ticks_{};
    std::uint32_t previous_handler_{}, previous_userdata_{}, previous_context_{}, context_object_{};
    std::uint32_t previous_deadline_{}, start_tick_{};
    NativeExceptionResult result_{NativeExceptionResult::unavailable};
    bool installed_{}, armed_{};
};
} // namespace cx7000

extern "C" std::uint32_t cx7000_native_protected_call(cx7000::detail::NativeSavedContext *,
                                                      cx7000::NativeExceptionScope::Function, void *);
extern "C" [[noreturn]] void cx7000_native_protected_abort(cx7000::detail::NativeSavedContext *, std::uint32_t);
