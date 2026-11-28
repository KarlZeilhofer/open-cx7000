#pragma once

#include <string>
#include <vector>

namespace cx7000 {
struct Device {
    std::string address;
    std::string net_id;
    std::string name;
};

std::vector<Device> discover(const std::string& destination = {});
}
