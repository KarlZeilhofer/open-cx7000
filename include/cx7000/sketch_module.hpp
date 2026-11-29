#pragma once

#include "cx7000/boot_image.hpp"
#include "cx7000/process_wire.hpp"
#include "cx7000/native_retain.hpp"
#include <string>

namespace cx7000 {
inline constexpr std::uint32_t sketch_header_bytes = 80;
inline constexpr std::uint32_t sketch_max_module_bytes = 0xf0000;
inline constexpr std::uint32_t sketch_program_signature = 0x43585301;

struct SketchModuleInfo {
    std::uint32_t image_bytes, entry, data_offset, data_bytes, data_template;
    std::uint32_t bss_offset, bss_bytes, relocations_offset, relocations;
    std::uint32_t constructors_offset, constructors, boot_tag, inputs, outputs;
    bool extended{};
    ProcessProgramMode mode{ProcessProgramMode::sketch};
    std::uint32_t input_bytes{}, output_bytes{}, output_shadow{}, exports_offset{}, exports{}, extension_offset{};
    std::uint32_t retain_bytes{}, retain_request{};
    NativeRetainReservation retain{};
};

struct ProcessRuntimeOptions {
    std::uint32_t budget_ms{}, hard_watchdog_ms{}, native_tick_100ns{}, retain_bytes{};
    NativeRetainReservation retain{};
};

struct SketchRetainRequestInfo {
    std::uint32_t payload_bytes{}, owner_id{};
    std::string identity;
};
SketchRetainRequestInfo inspect_sketch_retain_request(std::span<const std::uint8_t> elf);

// Convert a fully linked, freestanding ARM ELF with retained relocations into
// a position-independent module. Every absolute pointer is rebased by the
// module bootstrap; Linux libraries and unresolved imports are rejected.
BootBytes build_sketch_module(std::span<const std::uint8_t> elf, std::uint32_t boot_tag,
                             unsigned inputs, unsigned outputs);
BootBytes build_sketch_module(std::span<const std::uint8_t> elf, std::uint32_t boot_tag,
                             const ProcessImageLayout& layout, ProcessProgramMode mode = ProcessProgramMode::sketch,
                             ProcessRuntimeOptions options = {});
SketchModuleInfo inspect_sketch_module(std::span<const std::uint8_t> module);
}
