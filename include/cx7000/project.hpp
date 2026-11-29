#pragma once

#include "cx7000/gateway.hpp"

namespace cx7000 {
// Reconstruct a hardware plan from the JSON export. This does not confirm that
// the listed devices are physically connected; deployment requires a new scan.
View import_configuration(std::string_view json);
}
