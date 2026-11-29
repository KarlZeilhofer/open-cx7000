#include <cx7000/native_exception.hpp>

namespace cx7000
{
namespace
{
constexpr std::uint32_t ram_begin = 0x70000000U, ram_end = 0x72000000U;
bool ram(std::uint32_t address, std::uint32_t bytes)
{
    return address >= ram_begin && address <= ram_end && bytes <= ram_end - address;
}
volatile std::uint32_t &word(std::uint32_t address)
{
    return *reinterpret_cast<volatile std::uint32_t *>(std::uintptr_t(address));
}
[[maybe_unused]] std::uint32_t fingerprint(std::uint32_t address, unsigned bytes)
{
    std::uint32_t hash = 2166136261U;
    auto *p = reinterpret_cast<const volatile std::uint8_t *>(std::uintptr_t(address));
    for (unsigned i = 0; i < bytes; ++i)
        hash = (hash ^ p[i]) * 16777619U;
    return hash;
}
[[maybe_unused]] bool supported(std::uint32_t base)
{
#ifdef CX7000_NATIVE_EXCEPTION_TEST
    (void)base;
    return true; // The isolated scheduler model supplies no vendor executable.
#else
    // All five instruction windows are independently checked against the PE
    // relocation directory: none contains a rebased operand or vendor bytes.
    return fingerprint(base + 0x7460a, 164) == 0x00d13112U && fingerprint(base + 0x746b0, 20) == 0xfe4d1507U &&
           fingerprint(base + 0x747ae, 54) == 0x666eca25U && fingerprint(base + 0x241680, 306) == 0xec5b379eU
        && fingerprint(base + 0x9c784, 40) == 0x367a0cc6U;
#endif
}
std::uint32_t lock()
{
    std::uint32_t prior = 0;
#if defined(__arm__) && !defined(CX7000_NATIVE_EXCEPTION_TEST)
    asm volatile("mrs %0, primask\n\tcpsid i" : "=r"(prior)::"memory");
#endif
    return prior;
}
void unlock(std::uint32_t prior)
{
#if defined(__arm__) && !defined(CX7000_NATIVE_EXCEPTION_TEST)
    asm volatile("msr primask, %0" ::"r"(prior) : "memory");
#else
    (void)prior;
#endif
}
bool thread_psp()
{
#if defined(__arm__) && !defined(CX7000_NATIVE_EXCEPTION_TEST)
    std::uint32_t control, ipsr;
    asm volatile("mrs %0, control\n\tmrs %1, ipsr" : "=r"(control), "=r"(ipsr));
    return !ipsr && (control & 3) == 2;
#elif defined(CX7000_NATIVE_EXCEPTION_TEST)
    return true; // Mode and interrupt registers are modeled by the test.
#else
    return false;
#endif
}
} // namespace

NativeExceptionResult NativeExceptionScope::run(std::uint32_t clock, std::uint32_t timeout, std::uint32_t tick,
                                                Function function, void *argument)
{
#ifndef CX7000_EXPERIMENTAL_NATIVE_WATCHDOG
    (void)clock;
    (void)timeout;
    (void)tick;
    (void)function;
    (void)argument;
    return NativeExceptionResult::unavailable;
#else
    info_ = {};
    info_.validation_stage = 1;
#if defined(__arm__) && !defined(CX7000_NATIVE_EXCEPTION_TEST)
    asm volatile("mrs %0, control\n\tmrs %1, ipsr" : "=r"(info_.cpu_control), "=r"(info_.cpu_ipsr));
#else
    info_.cpu_control = 2;
#endif
    if (installed_ || armed_ || !function || !thread_psp())
        return NativeExceptionResult::invalid_context;
    info_.validation_stage = 2;
    result_ = NativeExceptionResult::service_error;
    ticks_ = native_watchdog_ticks(timeout, tick);
    if (!ticks_)
    {
        info_.service_error = NativeServiceError::invalid_timeout;
        return result_;
    }
    if (!watchdog_.probe(clock))
    {
        info_.service_error = watchdog_.error();
        return result_;
    }
    info_.task = watchdog_.info().task;
    info_.firmware_base = watchdog_.info().firmware_base;
    info_.validation_stage = 3;
    if (!supported(info_.firmware_base))
        return NativeExceptionResult::unavailable;
    info_.validation_stage = 4;
    const auto object = word(info_.firmware_base + 0x3bca40);
    if (!ram(object, 0xd7c) || word(info_.firmware_base + 0x3bca24) != 0)
        return NativeExceptionResult::invalid_context;
    context_object_ = object;
    previous_context_ = word(object + 0xd78);
    clock_ = clock;
    timeout_ = timeout;
    tick_ = tick;
    function_ = function;
    argument_ = argument;
    info_.validation_stage = 5;
    const auto result = cx7000_native_protected_call(&saved_, invoke, this);
    if (result == static_cast<unsigned>(NativeExceptionResult::watchdog))
        result_ = NativeExceptionResult::watchdog;
    if (installed_ && !restore())
        result_ = NativeExceptionResult::invalid_context;
    // A recovered expiry has consumed the owned native deadline. The callback
    // restored the pre-existing deadline; no stale active object is reused.
    watchdog_ = NativeCpuWatchdog{};
    armed_ = false;
    return result_;
#endif
}

bool NativeExceptionScope::restore()
{
    const auto prior = lock();
    const auto task = info_.task;
    const bool owns = word(task + 0x450) == reinterpret_cast<std::uintptr_t>(exception) &&
                      word(task + 0x44c) == reinterpret_cast<std::uintptr_t>(this);
    if (owns)
    {
        word(task + 0x450) = previous_handler_;
        word(task + 0x44c) = previous_userdata_;
        installed_ = false;
    }
    unlock(prior);
    return owns;
}

void NativeExceptionScope::invoke(void *argument)
{
    auto &self = *static_cast<NativeExceptionScope *>(argument);
    const auto task = self.info_.task, base = self.info_.firmware_base;
    auto prior = lock();
    self.previous_deadline_ = word(task + 0x4d4);
    if (self.previous_deadline_ && self.previous_deadline_ <= self.ticks_)
    {
        self.result_ = NativeExceptionResult::existing_deadline;
        unlock(prior);
        return;
    }
    self.previous_handler_ = word(task + 0x450);
    self.previous_userdata_ = word(task + 0x44c);
    if (!(self.previous_handler_ & 1) || !ram(self.previous_handler_ & ~1U, 2))
    {
        self.result_ = NativeExceptionResult::invalid_context;
        unlock(prior);
        return;
    }
    word(task + 0x44c) = reinterpret_cast<std::uintptr_t>(&self);
    word(task + 0x450) = reinterpret_cast<std::uintptr_t>(exception);
    self.installed_ = true;
    self.info_.validation_stage = 6;
    self.start_tick_ = word(base + 0x3c4060);
    self.armed_ = true;
    unlock(prior);
    if (!self.watchdog_.enter(self.clock_, self.timeout_, self.tick_))
    {
        self.armed_ = false;
        self.info_.service_error = self.watchdog_.error();
        self.restore();
        return;
    }
    if (!self.watchdog_.owns_deadline())
    {
        self.watchdog_.leave();
        self.armed_ = false;
        self.result_ = NativeExceptionResult::existing_deadline;
        self.restore();
        return;
    }
    self.info_.validation_stage = 7;
    self.function_(self.argument_);
    const bool left = self.watchdog_.leave();
    self.armed_ = false;
    self.info_.service_error = self.watchdog_.error();
    self.result_ = left ? NativeExceptionResult::completed : NativeExceptionResult::service_error;
    if (!self.restore())
        self.result_ = NativeExceptionResult::invalid_context;
}

void NativeExceptionScope::exception(void *userdata, const std::uint32_t *pointers)
{
    auto &self = *static_cast<NativeExceptionScope *>(userdata);
    bool recover = self.installed_ && self.armed_ && self.watchdog_.owns_deadline() && thread_psp() &&
                   ram(reinterpret_cast<std::uintptr_t>(pointers), 8) && ram(pointers[0], 80) && ram(pointers[1], 72);
    std::uint32_t frame = 0, code = 0;
    if (recover)
    {
        code = word(pointers[0]);
        frame = word(self.context_object_ + 0xd78);
        recover = code == 0xe0010001U && word(self.info_.firmware_base + 0x3c4044) == self.info_.task &&
                  ram(frame, 0xd8) && word(frame + 4) == 0xffffffedU &&
                  (word(frame + 0x90) & 0x010001ffU) == 0x01000000U && frame < self.saved_.sp &&
                  self.saved_.sp - frame <= 0x100000 && word(pointers[1]) == 0x200007 &&
                  word(pointers[1] + 64) == word(frame + 0x8c) && word(self.info_.task + 0x4d4) == 0 &&
                  word(self.info_.firmware_base + 0x3bca24) == 0;
    }
    if (!recover)
    {
        using Handler = void (*)(void *, const std::uint32_t *);
        reinterpret_cast<Handler>(std::uintptr_t(self.previous_handler_))(
            reinterpret_cast<void *>(std::uintptr_t(self.previous_userdata_)), pointers);
        return;
    }
    lock();
    self.info_.validation_stage = 8;
    self.info_.exception_code = code;
    self.info_.interrupted_pc = word(frame + 0x8c);
    self.info_.interrupted_sp = word(pointers[1] + 56);
    self.info_.native_frame = frame;
    // Expiry bypassed the IRQ epilogue. Restore the exact timer IRQ enable bit
    // captured there, plus the exception-context link overwritten by the shim.
    const auto irq_enable = word(frame) & 0x20000U;
    word(0xe000e288U) = 0x20000U; // normal OSTick epilogue clears pending IRQ81
    word(irq_enable ? 0xe000e108U : 0xe000e188U) = 0x20000U;
    word(self.context_object_ + 0xd78) = self.previous_context_;
    const auto elapsed = word(self.info_.firmware_base + 0x3c4060) - self.watchdog_.start_tick();
    self.previous_deadline_ = self.watchdog_.prior_ticks();
    word(self.info_.task + 0x4d4) =
        self.previous_deadline_ ? (elapsed < self.previous_deadline_ ? self.previous_deadline_ - elapsed : 1) : 0;
    word(self.info_.task + 0x450) = self.previous_handler_;
    word(self.info_.task + 0x44c) = self.previous_userdata_;
    self.installed_ = false;
    self.armed_ = false;
    cx7000_native_protected_abort(&self.saved_, static_cast<unsigned>(NativeExceptionResult::watchdog));
}
} // namespace cx7000
