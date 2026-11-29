#pragma once

#include "cx7000/gateway.hpp"
#include "cx7000/boot_map.hpp"
#include "cx7000/process_image.hpp"

namespace cx7000 {
// Compile scanned channels into the legacy digital or extended typed image.
// Native EtherCAT startup profiles must already match the confirmed lineup.
std::string compile_io_configuration(std::string_view reference_xml, const Bus& bus,
                                     const std::vector<Channel>& channels,
                                     IoImageMode mode = IoImageMode::legacy);

// The I/O compiler may change PLC copy bindings only. Tasks, native I/O startup,
// controller identity and all remaining boot commands must stay unchanged.
void verify_io_configuration_replacement(std::string_view current_xml, std::string_view candidate_xml);
}
