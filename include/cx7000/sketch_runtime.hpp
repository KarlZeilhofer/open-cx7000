#pragma once

#include <cstddef>
#include <cstdint>
#include "cx7000/process_wire.hpp"

namespace cx7000 {
// Native expiry currently aborts execution but recovery of the PLC callback
// has not been proven. Keep it unavailable in normal builds.
#ifdef CX7000_EXPERIMENTAL_NATIVE_WATCHDOG
inline constexpr bool sketch_native_watchdog_available = true;
#else
inline constexpr bool sketch_native_watchdog_available = false;
#endif
inline constexpr std::uint32_t custom_program_signature = 0x43585301U;
inline constexpr std::uint32_t custom_program_initialized = 0x43584931U;
inline constexpr std::uint32_t custom_program_stop = 0x53544f50U;
inline constexpr std::uint32_t custom_program_restart = 0x52535452U;
inline constexpr std::uint32_t sketch_module_max_bytes = 0xf0000U;

// All values are module-relative offsets, never native process addresses.
// The Linux ELF packer appends an immutable .data template and relocations.
struct SketchModuleHeader {
    char magic[8]; // CX7MOD01
    std::uint32_t header_bytes;
    std::uint32_t image_bytes;
    std::uint32_t entry_offset;
    std::uint32_t data_offset;
    std::uint32_t data_bytes;
    std::uint32_t data_template_offset;
    std::uint32_t bss_offset;
    std::uint32_t bss_bytes;
    std::uint32_t relocations_offset;
    std::uint32_t relocation_count;
    std::uint32_t constructors_offset;
    std::uint32_t constructor_count;
    std::uint32_t boot_tag;
    std::uint32_t input_count;
    std::uint32_t output_count;
    std::uint32_t reserved[3];
};
static_assert(sizeof(SketchModuleHeader) == 80);

inline constexpr std::uint32_t sketch_extension_magic = 0x43584532U;
struct SketchModuleExtension {
    std::uint32_t magic, version, header_bytes;
    ProcessProgramMode mode;
    std::uint32_t input_address, input_bytes, output_address, output_bytes;
    std::uint32_t status_address, mailbox_address, output_shadow_offset;
    std::uint32_t exports_offset, export_count, features, budget_ms, reserved;
    std::uint32_t hard_watchdog_ms, native_tick_100ns, retain_bytes, reserved2;
    std::uint32_t retain_object_id, retain_offset, retain_reservation_bytes, retain_owner_id, retain_snapshot_crc;
    std::uint32_t retain_snapshot_address, retain_metadata_address, retain_flags, retain_request_offset;
    std::uint32_t reserved3[3];
};
static_assert(sizeof(SketchModuleExtension) == 128);

struct SketchExportDescriptor {
    const char* name;
    const volatile void* address;
    std::uint32_t scalar, flags;
};
#if UINTPTR_MAX == UINT32_MAX
static_assert(sizeof(SketchExportDescriptor) == 16);
#endif

struct SketchModuleRelocation {
    std::uint32_t site;
    std::uint32_t original;
};
static_assert(sizeof(SketchModuleRelocation) == 8);

struct SketchResidentMemory {
    std::uint32_t legacy_command;
    volatile std::uint32_t cycles;
    volatile std::uint32_t physical_inputs;
    volatile std::uint32_t physical_outputs;
    std::uint8_t reserved[0x1ec - 16];
    volatile std::uint32_t initialized;
    std::uint8_t reserved_state[0x200 - 0x1f0];
    volatile std::uint32_t control_word;
    volatile std::uint32_t run_state;
    volatile std::uint32_t boot_tag;
    volatile std::uint32_t signature;
    std::uint8_t runtime_data[0x938 - 0x210];
    volatile std::uint32_t clock_import;
};
static_assert(offsetof(SketchResidentMemory, initialized) == 0x1ec);
static_assert(offsetof(SketchResidentMemory, control_word) == 0x200);
static_assert(offsetof(SketchResidentMemory, run_state) == 0x204);
static_assert(offsetof(SketchResidentMemory, boot_tag) == 0x208);
static_assert(offsetof(SketchResidentMemory, signature) == 0x20c);
static_assert(offsetof(SketchResidentMemory, clock_import) == 0x938);
}
