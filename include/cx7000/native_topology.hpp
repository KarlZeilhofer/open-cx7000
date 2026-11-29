#pragma once

#include "cx7000/native_profile.hpp"

namespace cx7000 {
struct NativeTopologyResult {
    std::string xml;
    Bus bus;
};
NativeTopologyResult compile_native_topology(std::string_view reference_xml,const Bus& bus,
                                             std::span<const NativeProfile> profiles);
void verify_native_topology_replacement(std::string_view current_xml,std::string_view candidate_xml);
}
