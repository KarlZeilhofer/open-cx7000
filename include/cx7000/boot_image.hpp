#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace cx7000 {
using BootBytes = std::vector<std::uint8_t>;
inline constexpr std::uint32_t sketch_module_address = 0x10000;
inline constexpr std::uint32_t sketch_module_capacity = 0xf0000;

struct BootPair {
    BootBytes app, crc;
    bool operator==(const BootPair&) const = default;
};

BootBytes read_local_boot_file(const std::filesystem::path& path);
BootPair read_local_boot_pair(const std::filesystem::path& directory);
void write_local_boot_file(const std::filesystem::path& path, std::span<const std::uint8_t> bytes);
BootPair pack_boot_code(BootPair reference, std::span<const std::uint8_t> code);
BootPair pack_boot_module(BootPair reference, std::span<const std::uint8_t> trampoline,
                          std::span<const std::uint8_t> module);
void verify_boot_replacement(const BootPair& current, const BootPair& candidate);
// Validates the native reference before reporting its optional own-code module.
bool boot_has_sketch_module(const BootPair& reference);
// Validates the full boot pair and optional module before reporting retain use.
bool boot_requires_native_retain(const BootPair& reference);
}
