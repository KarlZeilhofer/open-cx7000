#pragma once

#include "cx7000/boot_image.hpp"

namespace cx7000 {
// The native PLC object in CurrentConfig.xml uses this same project identity.
inline constexpr std::uint32_t seed_application_id = 0x43583731;

// Experimental CX7000 native PLC container. Both payloads are produced by
// our source and the Linux toolchain. The ROM/runtime boot ABI needs a
// hardware acceptance test before this path can replace verified deployment.
BootPair build_seed_application(std::span<const std::uint8_t> glue,
                                std::span<const std::uint8_t> module);
bool boot_is_seed_application(const BootPair& pair);
}
