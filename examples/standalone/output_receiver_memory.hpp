#pragma once

#include <cx7000/output_frame.hpp>
#include <cx7000/watchdog.hpp>

#include <cstddef>

namespace cx7000 {
// Offsets relative to the relocated application data pointer in the
// supported Port_851 reference. Its main initializer clears this storage.
struct OutputReceiverMemory {
    std::uint32_t legacy_command;
    volatile std::uint32_t acknowledged;
    std::uint32_t physical_inputs;
    volatile std::uint32_t physical_outputs;
    std::uint8_t timers[0x1ec - 16];
    volatile OutputFrame mailbox;
    OutputWatchdog watchdog;
    volatile std::uint32_t boot_tag;
    volatile std::uint32_t signature;
    std::uint8_t runtime_data[0x938 - 0x210];
    volatile std::uint32_t clock_import;
};

static_assert(offsetof(OutputReceiverMemory, acknowledged) == 0x4);
static_assert(offsetof(OutputReceiverMemory, physical_outputs) == 0xc);
static_assert(offsetof(OutputReceiverMemory, mailbox) == 0x1ec);
static_assert(offsetof(OutputReceiverMemory, watchdog) == 0x1fc);
static_assert(offsetof(OutputReceiverMemory, boot_tag) == 0x208);
static_assert(offsetof(OutputReceiverMemory, signature) == 0x20c);
static_assert(offsetof(OutputReceiverMemory, clock_import) == 0x938);
}
