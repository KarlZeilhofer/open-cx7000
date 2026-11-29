#include <cx7000/native_services.hpp>

#include <cstddef>

namespace cx7000 {
namespace {
constexpr std::uint32_t ram_begin = 0x70000000U, ram_end = 0x72000000U;
constexpr std::uint32_t clock_rva = 0x280efdU;
constexpr std::uint32_t kernel_rva = 0x3c4040U;
constexpr std::uint32_t watchdog_offset = 0x4d4U, next_task_offset = 0x4e8U;
constexpr std::uint32_t task_bytes = next_task_offset + 4;

bool ram(std::uint32_t address, std::uint32_t bytes)
{
    return address >= ram_begin && address <= ram_end && bytes <= ram_end - address;
}

volatile std::uint32_t& word(std::uint32_t address)
{
    return *reinterpret_cast<volatile std::uint32_t*>(std::uintptr_t(address));
}

std::uint32_t fingerprint(std::uint32_t address, unsigned bytes)
{
    const auto* data = reinterpret_cast<const volatile unsigned char*>(std::uintptr_t(address));
    std::uint32_t hash = 2166136261U;
    for (unsigned i = 0; i < bytes; ++i) hash = (hash ^ data[i]) * 16777619U;
    return hash;
}

// These hashes cover instruction sequences with no PE relocation sites.
// They identify the GET__TIME implementation, native deadline setter, IRQ
// deadline decrement/expiry logic and the tick handler's watchdog dispatch.
// No vendor executable bytes are included in the toolchain.
bool supported(std::uint32_t base)
{
    return fingerprint(base + 0x280f1c, 24) == 0x6c3a9449U
        && fingerprint(base + 0x9e5ae, 14) == 0x2f23ed15U
        && fingerprint(base + 0x9eb5e, 58) == 0x7fb33c45U
        && fingerprint(base + 0x2416dc, 10) == 0x53ea989cU;
}

bool privileged()
{
#if defined(__arm__) || defined(__thumb__)
    unsigned control;
    asm volatile("mrs %0, control" : "=r"(control));
    return !(control & 1U);
#else
    return true;
#endif
}

// Keep the read/modify/write of this task's deadline atomic with the native
// tick interrupt. No firmware calls or iteration happen inside this scope.
class InterruptLock {
public:
    InterruptLock()
    {
#if defined(__arm__) || defined(__thumb__)
        asm volatile("mrs %0, primask\n\tcpsid i" : "=r"(mask_) :: "memory");
#endif
    }
    ~InterruptLock()
    {
#if defined(__arm__) || defined(__thumb__)
        asm volatile("msr primask, %0" :: "r"(mask_) : "memory");
#endif
    }
private:
    unsigned mask_{};
};
}

bool NativeCpuWatchdog::probe(std::uint32_t clock_import)
{
    if (active_) return fail(NativeServiceError::already_armed);
    info_ = {};
    if (!(clock_import & 1U) || clock_import < clock_rva) return fail(NativeServiceError::invalid_clock);
    const auto base = clock_import - clock_rva;
    if (base % 0x10000 || !ram(base, 0x449004U)) return fail(NativeServiceError::invalid_clock);
    info_.firmware_base = base;
    if (!supported(base)) return fail(NativeServiceError::unsupported_firmware);
    if (!privileged()) return fail(NativeServiceError::unprivileged);
    const auto kernel = base + kernel_rva;
    const auto current = word(kernel + 4);
    info_.task = current;
    if (current % 4 || !ram(current, task_bytes)) return fail(NativeServiceError::invalid_task);
    bool found = false;
    auto task = word(kernel + 0x14);
    for (unsigned count = 0; count < 128; ++count) {
        if (task % 4 || !ram(task, task_bytes)) return fail(NativeServiceError::invalid_task);
        const auto priority = word(task + 8);
        if (priority >= 63) break;
        if (task == current) { found = true; break; }
        task = word(task + next_task_offset);
    }
    if (!found) return fail(NativeServiceError::invalid_task);
    info_.tick_count = word(kernel + 0x20);
    info_.remaining_ticks = word(current + watchdog_offset);
    info_.task_state = word(current + 4);
    info_.wait_ticks = word(current + 0x10);
    if (info_.task_state || info_.wait_ticks) return fail(NativeServiceError::task_not_running);
    error_ = NativeServiceError::none;
    return true;
}

bool NativeCpuWatchdog::enter(std::uint32_t clock_import, std::uint32_t timeout_ms, std::uint32_t tick_100ns)
{
    if (active_) return fail(NativeServiceError::already_armed);
    const auto ticks = native_watchdog_ticks(timeout_ms, tick_100ns);
    if (!ticks) return fail(NativeServiceError::invalid_timeout);
    if (!probe(clock_import)) return false;
    const auto kernel = info_.firmware_base + kernel_rva;
    const InterruptLock lock;
    if (word(kernel + 4) != info_.task) return fail(NativeServiceError::task_changed);
    if (word(info_.task + 4) || word(info_.task + 0x10)) return fail(NativeServiceError::task_not_running);
    prior_ticks_ = word(info_.task + watchdog_offset);
    start_tick_ = word(kernel + 0x20);
    armed_ticks_ = ticks;
    owned_ = !prior_ticks_ || prior_ticks_ > ticks;
    if (owned_) word(info_.task + watchdog_offset) = ticks;
    info_.remaining_ticks = owned_ ? ticks : prior_ticks_;
    active_ = true;
    error_ = NativeServiceError::none;
    return true;
}

bool NativeCpuWatchdog::leave()
{
    if (!active_) return fail(NativeServiceError::not_armed);
    const auto kernel = info_.firmware_base + kernel_rva;
    const InterruptLock lock;
    if (word(kernel + 4) != info_.task) return fail(NativeServiceError::task_changed);
    const auto remaining = word(info_.task + watchdog_offset);
    if (!remaining || (owned_ && remaining > armed_ticks_)) return fail(NativeServiceError::deadline_changed);
    if (owned_) {
        const auto elapsed = word(kernel + 0x20) - start_tick_;
        // Never extend a deadline established before this scope.
        word(info_.task + watchdog_offset) = prior_ticks_
            ? (elapsed < prior_ticks_ ? prior_ticks_ - elapsed : 1U) : 0U;
    }
    info_.remaining_ticks = word(info_.task + watchdog_offset);
    active_ = false;
    owned_ = false;
    error_ = NativeServiceError::none;
    return true;
}

}
