#include <cx7000/native_services.hpp>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/mman.h>

namespace {
void check(bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

constexpr std::uintptr_t base = 0x70400000, kernel = base + 0x3c4040;
constexpr std::uintptr_t task = 0x71000000, sentinel = task + 0x1000, other = task + 0x2000;

std::uint32_t& word(std::uintptr_t address)
{
    return *reinterpret_cast<std::uint32_t*>(address);
}

void tasks()
{
    word(kernel + 4) = task;
    word(kernel + 0x14) = task;
    word(kernel + 0x20) = 100;
    word(task + 4) = word(task + 0x10) = word(task + 0x4d4) = 0;
    word(task + 8) = 20;
    word(task + 0x4e8) = sentinel;
    word(sentinel + 8) = 63;
    word(other + 0x4d4) = 987;
}

// The optional private PE fixture is loaded into a synthetic Linux address
// space. These tests never execute vendor code, access controller memory, or
// claim to test actual interrupt preemption/output shutdown.
void fixture(const char* filename)
{
    std::ifstream file(filename, std::ios::binary);
    const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file), {}};
    const auto u16 = [&](std::size_t at) {
        check(at + 2 <= bytes.size(), "Truncated fixture");
        return unsigned(bytes[at]) | unsigned(bytes[at + 1]) << 8;
    };
    const auto u32 = [&](std::size_t at) {
        check(at + 4 <= bytes.size(), "Truncated fixture");
        return std::uint32_t(bytes[at]) | std::uint32_t(bytes[at + 1]) << 8
            | std::uint32_t(bytes[at + 2]) << 16 | std::uint32_t(bytes[at + 3]) << 24;
    };
    const auto pe = u32(0x3c);
    check(u32(pe) == 0x4550, "Not a PE fixture");
    const auto section_table = pe + 24 + u16(pe + 20);
    for (unsigned i = 0; i < u16(pe + 6); ++i) {
        const auto section = section_table + i * 40;
        const auto rva = u32(section + 12), size = std::min(u32(section + 8), u32(section + 16));
        const auto offset = u32(section + 20);
        if (rva >= 0x449004) continue;
        check(offset <= bytes.size() && size <= bytes.size() - offset && size <= 0x449004 - rva,
              "Invalid PE fixture section");
        std::copy_n(bytes.data() + offset, size, reinterpret_cast<unsigned char*>(base + rva));
    }
}

void mapped_deadlines()
{
    constexpr auto clock = std::uint32_t(base + 0x280efd);
    cx7000::NativeCpuWatchdog guard;
    tasks();
    check(guard.probe(clock) && guard.info().task == task, "Native profile/task probe failed");
    check(guard.enter(clock, 500, 10'000) && word(task + 0x4d4) == 500, "Deadline not armed");
    check(!guard.enter(clock, 500, 10'000) && guard.error() == cx7000::NativeServiceError::already_armed,
          "Nested arm overwrote its token");
    word(task + 0x4d4) = 490;
    word(kernel + 0x20) = 110;
    check(guard.leave() && !word(task + 0x4d4), "Owned deadline not disarmed");
    check(word(other + 0x4d4) == 987, "Another task deadline was changed");

    tasks();
    word(task + 0x4d4) = 100;
    check(guard.enter(clock, 500, 10'000) && word(task + 0x4d4) == 100, "Stricter native deadline extended");
    word(task + 0x4d4) = 90;
    check(guard.leave() && word(task + 0x4d4) == 90, "Borrowed deadline changed on leave");

    tasks();
    word(task + 0x4d4) = 1000;
    check(guard.enter(clock, 500, 10'000) && word(task + 0x4d4) == 500, "Longer deadline not tightened");
    word(kernel + 0x20) = 130;
    word(task + 0x4d4) = 470;
    check(guard.leave() && word(task + 0x4d4) == 970, "Original deadline restored without elapsed time");

    tasks();
    check(guard.enter(clock, 500, 10'000), "Task-change case not armed");
    word(kernel + 4) = other;
    check(!guard.leave() && guard.error() == cx7000::NativeServiceError::task_changed
          && word(task + 0x4d4) == 500 && word(other + 0x4d4) == 987, "Wrong task was modified");
    word(kernel + 4) = task;
    check(guard.leave(), "Original task guard could not be released");

    tasks();
    word(kernel + 0x14) = sentinel;
    check(!guard.probe(clock) && guard.error() == cx7000::NativeServiceError::invalid_task,
          "A task outside the kernel list was accepted");
    tasks();
    word(task + 0x10) = 1;
    check(!guard.enter(clock, 500, 10'000) && !word(task + 0x4d4), "A waiting task was armed");
    tasks();
    auto* profile = reinterpret_cast<unsigned char*>(base + 0x9e5ae);
    *profile ^= 1;
    check(!guard.probe(clock) && guard.error() == cx7000::NativeServiceError::unsupported_firmware,
          "Modified firmware fingerprint was accepted");
    *profile ^= 1;
}
}

int main(int argc, char** argv)
{
    try {
        using cx7000::native_watchdog_ticks;
        check(native_watchdog_ticks(500, 10'000) == 500, "1 ms tick conversion failed");
        check(native_watchdog_ticks(1, 3333) == 4, "Deadline rounded down");
        check(native_watchdog_ticks(60'000, 1) == 600'000'000, "Large tick conversion overflowed");
        check(!native_watchdog_ticks(0, 1) && !native_watchdog_ticks(60'001, 1)
              && !native_watchdog_ticks(1, 0) && !native_watchdog_ticks(1, 10'000'001), "Invalid timing accepted");
        cx7000::NativeCpuWatchdog guard;
        check(!guard.probe(0) && !guard.probe(0x10000001) && !guard.probe(0xffffffff), "Invalid firmware base accepted");
        check(!guard.leave() && guard.error() == cx7000::NativeServiceError::not_armed, "Unarmed leave accepted");
        if (argc > 1) {
            auto* memory = mmap(reinterpret_cast<void*>(0x70000000), 0x02000000, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            check(memory != MAP_FAILED, "Could not reserve synthetic runtime address space");
            fixture(argv[1]);
            mapped_deadlines();
            munmap(memory, 0x02000000);
            std::cout << "Native watchdog profile and synthetic scheduler guards passed\n";
        } else std::cout << "Native watchdog timing and invalid-address guards passed (no private fixture supplied)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
