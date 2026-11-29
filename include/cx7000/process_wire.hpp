#pragma once

#include "cx7000/process_image.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace cx7000 {
inline constexpr std::uint32_t process_wire_magic = 0x43584932U;
inline constexpr std::uint32_t process_wire_version = 2;
inline constexpr std::uint32_t process_receiver_signature = 0x43583702U;
inline constexpr std::uint32_t process_sketch_signature = 0x43585302U;
inline constexpr std::uint32_t process_mailbox_address = 0xa1000;
inline constexpr std::uint32_t process_command_address = 0xa0080;
inline constexpr std::uint32_t process_variables_address = 0xb2000;
inline constexpr std::uint32_t process_log_address = 0xb4000;
// Published inside the runtime seqlock; native I/O copy uses 0x80000/0x90000.
inline constexpr std::uint32_t process_input_snapshot_address = 0xc0000;
inline constexpr std::uint32_t process_output_snapshot_address = 0xd0000;
inline constexpr std::uint32_t process_retain_magic = 0x43585232U;
inline constexpr std::uint32_t process_retain_version = 1;
inline constexpr std::uint32_t process_retain_snapshot_address = 0xe0000;
inline constexpr std::uint32_t process_retain_metadata_address = 0xe2000;
inline constexpr std::uint32_t process_retain_physical_bytes = 8192;
inline constexpr std::uint32_t process_variable_capacity = 128;
inline constexpr std::uint32_t process_log_capacity = 64;
inline constexpr std::uint32_t process_variable_readonly = 1;
inline constexpr std::uint32_t process_feature_exports = 1;
inline constexpr std::uint32_t process_feature_log = 2;
inline constexpr std::uint32_t process_feature_commands = 4;
inline constexpr std::uint32_t process_feature_native_watchdog = 8;
inline constexpr std::uint32_t process_feature_native_retain = 16;

enum class ProcessProgramMode : std::uint32_t { receiver = 0, sketch = 1 };
enum class ProcessFault : std::uint32_t {
    none, clock, module, layout, pin, direction, cycle_budget, command, exported_variable, native_service, cpu_watchdog
};
enum class ProcessCommandKind : std::uint32_t { write_variable = 1, cycle_budget = 2, clear_log = 3, hard_watchdog = 4, authorize_retain = 5 };
enum class ProcessCommandResult : std::uint32_t { ok, checksum, stale, index, readonly, scalar, value, unsupported, native_service };

// Writer increments snapshot_sequence before and after publishing. Readers
// accept an even sequence only if it is unchanged after their image reads.
struct ProcessRuntimeStatus {
    std::uint32_t magic, version, header_bytes, boot_tag;
    ProcessProgramMode mode;
    std::uint32_t input_bytes, output_bytes, input_count, output_count;
    std::uint32_t snapshot_sequence, cycles, run_state;
    ProcessFault fault;
    std::uint32_t control, clock_ms, last_duration_ms, max_duration_ms, budget_ms, overruns;
    std::uint32_t command_ack;
    ProcessCommandResult command_result;
    std::uint32_t variable_count, log_sequence, log_overwrites, setup_count, features, program_bytes;
    std::uint32_t frame_ack, reset_reason, hard_watchdog_ms, native_service_error, native_watchdog_active;
};
static_assert(sizeof(ProcessRuntimeStatus) == 128);
static_assert(offsetof(ProcessRuntimeStatus, snapshot_sequence) == 36);
static_assert(offsetof(ProcessRuntimeStatus, frame_ack) == 108);

enum class ProcessRetainState : std::uint32_t { unavailable, awaiting_authorization, ready, fault };
struct ProcessRetainMetadata {
    std::uint32_t magic, version, header_bytes, sequence;
    std::uint32_t physical_bytes, snapshot_crc, object_id, reservation_offset;
    std::uint32_t reservation_bytes, payload_bytes, owner_id, native_error;
    ProcessRetainState state;
    std::uint32_t flags, snapshot_address, reserved;
    char identity[64];
};
static_assert(sizeof(ProcessRetainMetadata) == 128);
static_assert(offsetof(ProcessRetainMetadata, identity) == 64);

struct ProcessImageFrame {
    std::uint32_t sequence, timeout_ms, bytes, checksum;
};
static_assert(sizeof(ProcessImageFrame) == 16);

struct ProcessRuntimeCommand {
    std::uint32_t sequence;
    ProcessCommandKind operation;
    std::uint32_t index, scalar, value_low, value_high, boot_tag, checksum;
};
static_assert(sizeof(ProcessRuntimeCommand) == 32);

struct ProcessVariableValue {
    std::uint32_t sequence, scalar, flags, reserved;
    std::uint64_t value;
    char name[40];
};
static_assert(sizeof(ProcessVariableValue) == 64);
struct ProcessLogEntry {
    std::uint32_t sequence, clock_ms, scalar, flags;
    std::uint64_t value;
    char message[56];
};
static_assert(sizeof(ProcessLogEntry) == 80);
static_assert(process_variables_address + process_variable_capacity * sizeof(ProcessVariableValue) == process_log_address);
static_assert(process_log_address + process_log_capacity * sizeof(ProcessLogEntry) <= 0xb6000);

constexpr std::uint32_t process_crc_byte(std::uint32_t value, std::uint8_t byte)
{
    value ^= byte;
    for (unsigned bit = 0; bit < 8; ++bit) value = (value >> 1) ^ (0xedb88320U & (0U - (value & 1U)));
    return value;
}
inline std::uint32_t process_frame_checksum(std::uint32_t sequence, std::uint32_t timeout_ms,
                                           std::span<const std::uint8_t> payload)
{
    std::uint32_t crc = 0xffffffffU;
    for (const auto word : {sequence, timeout_ms, static_cast<std::uint32_t>(payload.size())}) {
        for (unsigned byte = 0; byte < 4; ++byte) crc = process_crc_byte(crc, static_cast<std::uint8_t>(word >> (byte * 8)));
    }
    for (const auto byte : payload) crc = process_crc_byte(crc, byte);
    return crc ^ 0xffffffffU;
}
inline std::uint32_t process_command_checksum(const ProcessRuntimeCommand& command)
{
    std::uint32_t crc = 0xffffffffU;
    for (const auto word : {command.sequence, static_cast<std::uint32_t>(command.operation), command.index, command.scalar,
                           command.value_low, command.value_high, command.boot_tag}) {
        for (unsigned byte = 0; byte < 4; ++byte) crc = process_crc_byte(crc, static_cast<std::uint8_t>(word >> (byte * 8)));
    }
    return crc ^ 0xffffffffU;
}
}
