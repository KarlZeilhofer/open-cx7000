#pragma once

#include <string>
#include <string_view>

namespace cx7000 {
// Recognize the uncommissioned CX7000 boot configuration.
bool is_factory_boot_configuration(std::string_view xml);

// Rebind the supported CX7000 configuration to the target controller's AMS Net ID.
std::string rebind_boot_configuration(std::string_view reference_xml, std::string_view target_ams);
}
