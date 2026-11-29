#pragma once
#include "cx7000/gateway.hpp"

namespace cx7000 {
struct ServerSettings {
    std::string web_address{"127.0.0.1"};
    std::string modbus_address{"127.0.0.1"};
    unsigned http_port{8080};
    unsigned modbus_port{1502};
    std::filesystem::path esi;
    std::filesystem::path projects;
    std::string local_net_id;
};

void serve(Gateway& gateway, const ServerSettings& settings);
unsigned parse_tcp_port(std::string_view text);
std::string local_ipv4(const std::string& target);
}
