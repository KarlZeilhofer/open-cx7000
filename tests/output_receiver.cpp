#include "../examples/standalone/output_receiver_memory.hpp"

#include <sys/mman.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace cx7000;
using Cycle = void (*)();
static_assert(sizeof(void*) == sizeof(std::uint32_t));
static_assert(make_output_frame(1, 500, 0x80020001U).checksum == 0x5a141dc3U);

std::uint32_t millis;

void read_clock(std::uint32_t* time)
{
    time[0] = millis;
    time[1] = 0;
}

void require(bool ok, const char* failure)
{
    if (!ok) throw std::runtime_error(failure);
}

void write_image(OutputReceiverMemory& memory, const OutputFrame& frame)
{
    memory.mailbox.sequence = frame.sequence;
    memory.mailbox.timeout_ms = frame.timeout_ms;
    memory.mailbox.bits = frame.bits;
    memory.mailbox.checksum = frame.checksum;
}

void run_phases(Cycle cycle, OutputReceiverMemory& memory)
{
    constexpr auto image = 0x80020001U;
    constexpr auto next = 0x40200008U;
    millis = 0xffffffd0U;
    cycle();
    require(memory.signature == output_receiver_signature && memory.acknowledged == 0
            && memory.physical_outputs == 0, "initial state must be disarmed");
#ifdef CX7000_RECEIVER_BOOT_TAG
    require(memory.boot_tag == CX7000_RECEIVER_BOOT_TAG, "boot configuration tag was not published");
#endif
    write_image(memory, make_output_frame(0xfffffffeU, 100, image));
    cycle();
    require(memory.physical_outputs == image && memory.acknowledged == 0xfffffffeU, "complete image was not applied");
    write_image(memory, make_output_frame(0xfffffffeU, 100, next));
    millis += 50;
    cycle();
    require(memory.physical_outputs == image, "duplicate image replaced a live command");
    write_image(memory, make_output_frame(0xfffffffdU, 100, next));
    millis += 10;
    cycle();
    require(memory.physical_outputs == image, "out-of-order image replaced a live command");
    const auto candidate = make_output_frame(0xffffffffU, 100, next);
    write_image(memory, candidate);
    memory.mailbox.bits = image;
    millis += 39;
    cycle();
    require(memory.physical_outputs == image && memory.acknowledged == 0xfffffffeU, "mixed frame renewed the deadline");
    ++millis;
    cycle();
    require(memory.physical_outputs == 0, "receiver did not expire 100 ms after the valid image");

    write_image(memory, candidate);
    cycle();
    require(memory.physical_outputs == next && memory.acknowledged == 0xffffffffU, "new valid image did not rearm");
    write_image(memory, make_output_frame(1, max_watchdog_ms, image));
    cycle();
    require(memory.physical_outputs == image && memory.acknowledged == 1, "sequence wrap did not rearm");
    millis += max_watchdog_ms - 1;
    cycle();
    require(memory.physical_outputs == image, "24 hour deadline expired early");
    ++millis;
    cycle();
    require(memory.physical_outputs == 0, "24 hour deadline was not enforced");

    write_image(memory, make_output_frame(2, min_watchdog_ms - 1, next));
    cycle();
    require(memory.physical_outputs == 0 && memory.acknowledged == 1, "invalid timeout was acknowledged");
    write_image(memory, make_output_frame(2, min_watchdog_ms, next));
    memory.clock_import = 0;
    cycle();
    require(memory.physical_outputs == 0 && memory.signature == 0, "receiver with missing clock drove outputs");
    memory.clock_import = reinterpret_cast<std::uintptr_t>(read_clock);
    cycle();
    require(memory.physical_outputs == 0, "stale frame rearmed after clock recovery");
    write_image(memory, make_output_frame(3, min_watchdog_ms, next));
    cycle();
    require(memory.physical_outputs == next && memory.signature == output_receiver_signature, "fresh frame after clock loss was rejected");
}
}

int main(int argc, char** argv)
{
    try {
        require(argc == 2, "usage: output_receiver_test main.bin");
        constexpr std::size_t code_bytes = 424;
        constexpr std::size_t map_bytes = 4096;
        std::ifstream binary(argv[1], std::ios::binary);
        auto* code = static_cast<char*>(mmap(nullptr, map_bytes, PROT_READ | PROT_WRITE,
                                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        require(code != MAP_FAILED, "could not map the ARM code");
        require(bool(binary.read(code, code_bytes)) && binary.peek() == std::char_traits<char>::eof(),
                "expected a 424 byte PLC code block");
        OutputReceiverMemory memory{};
        memory.clock_import = reinterpret_cast<std::uintptr_t>(read_clock);
        const auto address = reinterpret_cast<std::uintptr_t>(&memory);
        // The runtime relocates this literal before calling the Thumb entry.
        std::memcpy(code + code_bytes - sizeof(address), &address, sizeof(address));
        __builtin___clear_cache(code, code + code_bytes);
        require(mprotect(code, map_bytes, PROT_READ | PROT_EXEC) == 0, "could not enable ARM code execution");
        const auto cycle = reinterpret_cast<Cycle>(reinterpret_cast<std::uintptr_t>(code) | 1U);
        run_phases(cycle, memory);
        munmap(code, map_bytes);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "ARM receiver accepted whole images and enforced deadlines through rollover, loss, and recovery.\n";
}
