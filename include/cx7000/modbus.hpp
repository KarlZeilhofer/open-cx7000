#pragma once

#include "cx7000/gateway.hpp"

namespace cx7000 {
std::vector<std::uint8_t> modbus_response(Gateway& gateway, unsigned unit, std::span<const std::uint8_t> request);
}
