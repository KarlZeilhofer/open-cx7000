#pragma once

#include "cx7000/discovery.hpp"

#include <compare>
#include <cstdint>
#include <optional>
#include <vector>

namespace cx7000 {
struct Identity {
    std::uint32_t vendor{}, product{}, revision{};
    auto operator<=>(const Identity&) const = default;
};

struct Terminal {
    unsigned position{};
    unsigned station{};
    Identity identity;
    std::uint32_t serial{};
    std::uint8_t state{};
    std::string model;
};

struct Bus {
    Device controller;
    std::string master_net_id;
    std::optional<unsigned> physical_count;
    std::vector<Terminal> configured;
};

Bus inspect_bus(const Device& controller, const std::string& local_net_id);
bool install_route(const Device& controller, const std::string& host,
                   const std::string& local_net_id, const std::string& username,
                   const std::string& password);
}
