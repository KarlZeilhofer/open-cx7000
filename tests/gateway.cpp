#include "cx7000/modbus.hpp"
#include <array>
#include <chrono>
#include <stdexcept>
#include <thread>

int main()
{
    using namespace cx7000;
    using namespace std::chrono_literals;
    Gateway gateway(true);
    gateway.activate();
    gateway.timeout(100ms);
    const auto read = std::array<std::uint8_t, 5>{2, 0, 0, 0, 1};
    const auto set = std::array<std::uint8_t, 5>{5, 0, 0, 255, 0};
    auto require = [](bool ok) {if (!ok) throw std::runtime_error("Gateway test failed");};
    require(modbus_response(gateway, 1, set).size() == 5);
    require(modbus_response(gateway, 1, read).at(2) == 1);
    std::this_thread::sleep_for(115ms);
    require(modbus_response(gateway, 1, read).at(2) == 0);
    gateway.override_value("onboard.do.1", std::string("ON"));
    std::this_thread::sleep_for(115ms);
    require(modbus_response(gateway, 1, read).at(2) == 1);
    gateway.override_value("onboard.do.1", std::nullopt);
    require(modbus_response(gateway, 1, read).at(2) == 0);
    require(modbus_response(gateway, 2, read).at(1) == 11);
    gateway.rename("onboard.di.1", "I1 Rückführung");
    require(export_json(gateway.view(), "127.0.0.1", 1502).find("I1 Rückführung") != std::string::npos);
    require(format_value(Type::u64, parse_value(Type::u64, "18446744073709551615")) == "18446744073709551615");
}
