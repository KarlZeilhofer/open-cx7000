#pragma once

#include "cx7000/gateway.hpp"

namespace cx7000 {
extern const std::string_view panel_style;
std::string simulator_panel(const View& view);
}
