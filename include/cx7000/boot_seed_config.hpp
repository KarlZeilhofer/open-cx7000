#pragma once

#include <string>
#include <string_view>

namespace cx7000 {

// Generate an I/O-only TwinCAT boot project for enumerating the internal E-bus.
std::string build_master_seed_config(std::string_view target_ams);

// Build the in-memory master scaffold for the topology compiler. The single
// placeholder terminal is replaced by the scanned inventory before installation.
std::string build_master_compile_seed(std::string_view target_ams);

}
