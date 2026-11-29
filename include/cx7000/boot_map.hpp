#pragma once

#include "cx7000/ads.hpp"

#include <string_view>

namespace cx7000 {
enum class IoImageMode { legacy, extended };

struct ReceiverBinding {
    unsigned station; // Zero identifies the local CX7028 interface.
    Identity identity;
    unsigned index;
    unsigned subindex;
    unsigned bit_count;
    unsigned image_bit;
    bool output;
    bool extended = false;
};

std::string read_boot_configuration(const Device& controller, const std::string& local_net_id);
std::vector<ReceiverBinding> receiver_bindings(std::string_view boot_xml);
std::uint32_t boot_configuration_tag(std::string_view boot_xml);
}
