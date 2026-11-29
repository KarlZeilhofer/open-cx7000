// ARM/Linux model of the callback and task bookkeeping. It exercises no real
// IRQ, firmware service, CPU mode or hardware watchdog. Those require HIL.
#include <cstring>
#include <cx7000/native_exception.hpp>
#include <iostream>
#include <stdexcept>
#include <sys/mman.h>
namespace
{
constexpr unsigned base = 0x70400000, task = 0x70e00000, object = 0x70f00000, handler = 0x70001001;
volatile unsigned &word(unsigned at) { return *reinterpret_cast<volatile unsigned *>(at); }
bool entered_user;
void check(bool ok, const char *why)
{
    if (!ok)
        throw std::runtime_error(why);
}
void fake_user(void *)
{
    entered_user = true;
    alignas(8) unsigned frame[0xd8 / 4]{};
    unsigned context[106]{}, record[20]{}, pointers[2]{};
    frame[0] = 0x20000;
    frame[1] = 0xffffffed;
    frame[0x8c / 4] = 0x70012345;
    frame[0x90 / 4] = 0x01000000;
    context[0] = 0x200007;
    context[64 / 4] = frame[0x8c / 4];
    context[56 / 4] = reinterpret_cast<unsigned>(frame) + 0x68;
    record[0] = 0xe0010001;
    pointers[0] = reinterpret_cast<unsigned>(record);
    pointers[1] = reinterpret_cast<unsigned>(context);
    word(object + 0xd78) = reinterpret_cast<unsigned>(frame);
    word(task + 0x4d4) = 0;
    word(base + 0x3c4060) = word(base + 0x3c4060) + 5;
    auto callback = reinterpret_cast<void (*)(void *, const unsigned *)>(word(task + 0x450));
    callback(reinterpret_cast<void *>(word(task + 0x44c)), pointers);
    throw std::runtime_error("watchdog callback returned to the synthetic WFI path");
}
void fake_normal(void *) { entered_user = true; }
void fake_other(void *)
{
    unsigned record[20]{}, context[106]{},
        pointers[2]{reinterpret_cast<unsigned>(record), reinterpret_cast<unsigned>(context)};
    record[0] = 0xc0000005;
    auto callback = reinterpret_cast<void (*)(void *, const unsigned *)>(word(task + 0x450));
    callback(reinterpret_cast<void *>(word(task + 0x44c)), pointers);
}
void model_tests(void *)
{
    // This function runs on a modeled native RAM stack, just like the RT task.
    cx7000::NativeExceptionScope scope;
    word(base + 0x3bca40) = object;
    word(base + 0x3c4044) = task;
    word(object + 0xd78) = 0x70123450;
    word(task + 0x450) = handler;
    word(task + 0x44c) = 0x70077778;
    for (unsigned attempt = 0; attempt < 100; ++attempt)
    {
        entered_user = false;
        word(task + 0x4d4) = 0;
        const auto result = scope.run(base + 0x280efd, 5, 10000, fake_user, nullptr);
        check(result == cx7000::NativeExceptionResult::watchdog && entered_user,
              "scoped callback did not recover expiry");
        check(word(task + 0x450) == handler && word(task + 0x44c) == 0x70077778, "callback/userdata not restored");
        check(word(object + 0xd78) == 0x70123450 && word(task + 0x4d4) == 0, "native context/deadline not restored");
        check(word(0xe000e108) == 0x20000 && word(0xe000e288) == 0x20000 && scope.info().exception_code == 0xe0010001 &&
                  scope.info().interrupted_pc == 0x70012345,
              "IRQ enable or diagnostic missing");
    }
    entered_user = false;
    word(task + 0x4d4) = 0;
    check(scope.run(base + 0x280efd, 5, 10000, fake_normal, nullptr) == cx7000::NativeExceptionResult::completed &&
              entered_user,
          "normal user callback did not complete");
    word(task + 0x4d4) = 0;
    word(0x70077778) = 0;
    check(scope.run(base + 0x280efd, 5, 10000, fake_other, nullptr) == cx7000::NativeExceptionResult::completed &&
              word(0x70077778) == 1,
          "unrelated exception not delegated to prior handler/userdata");
    entered_user = false;
    word(task + 0x4d4) = 3;
    check(scope.run(base + 0x280efd, 5, 10000, fake_user, nullptr) ==
                  cx7000::NativeExceptionResult::existing_deadline &&
              !entered_user,
          "earlier native deadline intercepted");
    word(task + 0x4d4) = 20;
    check(scope.run(base + 0x280efd, 5, 10000, fake_user, nullptr) == cx7000::NativeExceptionResult::watchdog &&
              word(task + 0x4d4) == 15,
          "prior native deadline not reduced by elapsed ticks");
}
} // namespace
// Isolated NativeCpuWatchdog model; production native_services.cpp is not linked.
namespace cx7000
{
bool NativeCpuWatchdog::probe(std::uint32_t)
{
    info_.task = task;
    info_.firmware_base = base;
    error_ = NativeServiceError::none;
    return true;
}
bool NativeCpuWatchdog::enter(std::uint32_t, std::uint32_t timeout, std::uint32_t tick)
{
    prior_ticks_ = word(task + 0x4d4);
    start_tick_ = word(base + 0x3c4060);
    armed_ticks_ = native_watchdog_ticks(timeout, tick);
    owned_ = !prior_ticks_ || prior_ticks_ > armed_ticks_;
    if (owned_)
        word(task + 0x4d4) = armed_ticks_;
    active_ = true;
    return true;
}
bool NativeCpuWatchdog::leave()
{
    if (owned_)
        word(task + 0x4d4) = prior_ticks_;
    active_ = false;
    return true;
}
} // namespace cx7000
extern "C" void model_stack(void *stack, void (*fn)(void *), void *argument);
asm(".text\n.thumb\n.thumb_func\n.global model_stack\nmodel_stack:\n"
    "push {r4,r5,r6,lr}\nmov r4,sp\nmov sp,r0\nmov r0,r2\nblx r1\nmov sp,r4\npop {r4,r5,r6,pc}\n");
int main()
{
    try
    {
        auto *ram = mmap(reinterpret_cast<void *>(0x70000000), 0x2000000, PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        auto *nvic = mmap(reinterpret_cast<void *>(0xe000e000), 4096, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        check(ram != MAP_FAILED && nvic != MAP_FAILED, "model memory mapping failed");
        const unsigned short handler_instructions[]{0x6802, 0x3201, 0x6002, 0x4770};
        std::memcpy(reinterpret_cast<void *>(handler & ~1U), handler_instructions, sizeof(handler_instructions));
        __builtin___clear_cache(reinterpret_cast<char *>(handler & ~1U), reinterpret_cast<char *>((handler & ~1U) + 8));
        model_stack(reinterpret_cast<void *>(0x71f00000), model_tests, nullptr);
        std::cout << "Scoped watchdog callback model preserves task handler, native context/deadline and IRQ enable "
                     "across100 recoveries.\n";
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
