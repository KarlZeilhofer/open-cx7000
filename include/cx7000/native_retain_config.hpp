#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace cx7000 {
struct NativeRetainConfigResult {
    std::string xml;
    std::uint32_t object_id{};
};

// Adds a dedicated native NOV-DP-RAM/SPI pair. Existing canonical pairs are
// reused. Foreign NOVRAM/retain owners are never adopted automatically.
NativeRetainConfigResult compile_native_retain_config(std::string_view xml);

// Removes only a complete, byte-validated owned pair and its exact activation
// entries. Every unrelated node and payload remains available to later guards.
std::string normalize_native_retain_config(std::string_view xml);
void verify_native_retain_config_replacement(std::string_view current_xml, std::string_view candidate_xml);
}
