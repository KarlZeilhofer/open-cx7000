#include "output_receiver_memory.hpp"

#ifndef CX7000_RECEIVER_BOOT_TAG
#define CX7000_RECEIVER_BOOT_TAG 0U
#endif

extern "C" void cx7000_sketch_cycle(cx7000::OutputReceiverMemory* memory)
{
    using ReadClock = void (*)(std::uint32_t*);
    const auto address = memory->clock_import;
    alignas(8) std::uint32_t timestamp[2]{};
    if (address) {
        reinterpret_cast<ReadClock>(std::uintptr_t(address | 1U))(timestamp);
    }
    const auto now = timestamp[0];
    auto bits = memory->physical_outputs;
    const auto sequence = memory->mailbox.sequence;
    if (sequence != memory->watchdog.sequence()) {
        const cx7000::OutputFrame frame{
            sequence, memory->mailbox.timeout_ms, memory->mailbox.bits, memory->mailbox.checksum
        };
        if (memory->mailbox.sequence == sequence && cx7000::output_frame_checksum(frame) == frame.checksum
            && memory->watchdog.accept(sequence, frame.timeout_ms, now)) {
            bits = frame.bits;
        }
    }
    if (!address) {
        memory->watchdog.disarm();
    }
    memory->physical_outputs = memory->watchdog.live(now) ? bits : 0;
    memory->acknowledged = memory->watchdog.sequence();
    memory->boot_tag = CX7000_RECEIVER_BOOT_TAG;
    memory->signature = address ? cx7000::output_receiver_signature : 0;
}
