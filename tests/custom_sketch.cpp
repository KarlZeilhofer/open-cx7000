#include "cx7000/sketch_runtime.hpp"

#include <sys/mman.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;
using Cycle = void (*)();
static_assert(sizeof(void*) == 4);
std::uint32_t clock_ms;

void read_clock(std::uint32_t* timestamp)
{
    timestamp[0] = clock_ms;
    timestamp[1] = 0;
}

void check(bool value, const char* reason)
{
    if (!value) throw std::runtime_error(reason);
}

Bytes load(const char* path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot open test image");
    return {std::istreambuf_iterator<char>(input), {}};
}

void* verify(const Bytes& trampoline, const Bytes& module, bool ring)
{
    constexpr std::size_t arena_bytes = 0x100000;
    auto* arena = static_cast<std::uint8_t*>(mmap(nullptr, arena_bytes, PROT_READ | PROT_WRITE | PROT_EXEC,
                                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    check(arena != MAP_FAILED, "Cannot map custom module arena");
    check(trampoline.size() == 424 && module.size() >= sizeof(cx7000::SketchModuleHeader)
          && module.size() <= arena_bytes - 0x10000, "Invalid custom module test image extent");
    std::memcpy(arena + 0x1588, trampoline.data(), trampoline.size());
    std::memcpy(arena + 0x10000, module.data(), module.size());
    auto* header = reinterpret_cast<cx7000::SketchModuleHeader*>(arena + 0x10000);
    cx7000::SketchResidentMemory memory{};
    memory.clock_import = reinterpret_cast<std::uintptr_t>(read_clock);
    const auto resident = reinterpret_cast<std::uintptr_t>(&memory);
    std::memcpy(arena + 0x172c, &resident, sizeof(resident));
    __builtin___clear_cache(reinterpret_cast<char*>(arena), reinterpret_cast<char*>(arena + arena_bytes));
    const auto cycle = reinterpret_cast<Cycle>(reinterpret_cast<std::uintptr_t>(arena + 0x1588) | 1U);
    const auto expected = ring ? 0x0a55a000U : 0x1000U;
    clock_ms = 0;
    cycle();
    check(memory.signature == cx7000::custom_program_signature && memory.physical_outputs == expected
          && memory.cycles == 1 && memory.boot_tag == header->boot_tag, "First cycle, constructors or initialized globals failed");
    clock_ms = 100;
    memory.physical_inputs = memory.physical_outputs;
    cycle();
    check(memory.cycles == 2 && memory.physical_outputs == expected, "Persistent state or second cycle failed");
    memory.control_word = cx7000::custom_program_stop;
    cycle();
    check(memory.physical_outputs == 0 && memory.run_state == 0 && memory.cycles == 3
          && memory.signature == cx7000::custom_program_signature, "Pause did not clear outputs and retain heartbeat");
    cycle();
    check(memory.cycles == 4 && memory.run_state == 0, "Paused program heartbeat stopped");
    memory.control_word = 0;
    cycle();
    check(memory.physical_outputs == expected && memory.run_state == 1 && memory.cycles == 5,
          "Resume did not preserve application state");
    if (ring) {
        for (unsigned i = 0; i < 16; ++i) {
            clock_ms = 400 + i * 100;
            memory.physical_inputs = memory.physical_outputs;
            cycle();
            check(memory.signature == cx7000::custom_program_signature && memory.physical_outputs == (1U << (12 + i)),
                  "Ring sequencer or 64-bit/float/helper state failed");
        }
    }
    // Model STOP/RUN without reloading the module. Its mutable data now contain
    // rebased pointers and changed globals; the pristine template must restore it.
    std::memset(reinterpret_cast<std::uint8_t*>(header) + header->data_offset, 0x7f, header->data_bytes);
    std::memset(reinterpret_cast<std::uint8_t*>(header) + header->bss_offset, 0x5a, header->bss_bytes);
    memory.initialized = 0;
    clock_ms = 0;
    cycle();
    check(memory.physical_outputs == expected && memory.cycles == 1
          && memory.signature == cx7000::custom_program_signature, "Repeated initialization corrupted relocation or global state");
    memory.clock_import = 0;
    cycle();
    check(!memory.physical_outputs && !memory.signature && !memory.initialized, "Clock loss did not fail closed");
    memory.clock_import = reinterpret_cast<std::uintptr_t>(read_clock);
    cycle();
    check(memory.physical_outputs == expected && memory.cycles == 1, "Clock recovery did not restart setup");
    header->magic[0] ^= 1;
    cycle();
    check(!memory.physical_outputs && !memory.signature && !memory.initialized, "Malformed module header executed");
    header->magic[0] ^= 1;
    cycle();
    check(memory.physical_outputs == expected && memory.cycles == 1, "Valid module did not recover after rejection");
    return arena;
}
}

int main(int argc, char** argv)
{
    try {
        check(argc == 4, "Usage: custom_sketch_test trampoline.bin module.bin probe|ring");
        const auto trampoline = load(argv[1]);
        const auto module = load(argv[2]);
        const bool ring = std::string_view(argv[3]) == "ring";
        check(ring || std::string_view(argv[3]) == "probe", "Unknown test payload");
        auto* first = verify(trampoline, module, ring);
        auto* second = verify(trampoline, module, ring);
        check(first != second, "Independent module test images were not relocated to distinct addresses");
        munmap(first, 0x100000);
        munmap(second, 0x100000);
        std::cout << "Custom ARM sketch globals, constructors, relocation, restart and clock-loss checks passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
