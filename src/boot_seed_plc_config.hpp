#pragma once

#include <string>
#include <string_view>

namespace cx7000 {
// Attach the Port_851 PLC, its cycle and the CX7028 links to the generated
// E-bus scaffold. The result is a starting point for the typed I/O compiler.
std::string add_seed_plc_configuration(std::string_view master_xml, std::string_view target_ams);
}
