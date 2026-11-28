#include "cx7000/web.hpp"

#include <charconv>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {
unsigned port(std::string_view text)
{
    unsigned result{};
    auto end = text.data() + text.size();
    auto parsed = std::from_chars(text.data(), end, result);
    if (parsed.ptr != end || parsed.ec != std::errc{} || !result || result > 65535) {
        throw std::invalid_argument("Invalid TCP port");
    }
    return result;
}

void help()
{
    std::cout
        << "open-cx7000 discover [IPv4]\n"
        << "open-cx7000 route IPv4 [Administrator]\n"
        << "open-cx7000 serve [--simulate] [--esi DIR] [--local-ams NETID]\n"
        << "                  [--web-address IPV4] [--http-port PORT]\n"
        << "                  [--modbus-address IPV4] [--modbus-port PORT]\n";
}
}

int main(int argc, char** argv)
{
    try {
        if (argc == 1 || std::string_view(argv[1]) == "--help") {
            help();
            return 0;
        }
        const std::string_view command = argv[1];
        if (command == "discover" && argc <= 3) {
            auto devices = cx7000::discover(argc == 3 ? argv[2] : "");
            for (const auto& device : devices) {
                std::cout << device.address << '\t' << device.net_id << '\t' << device.name << '\n';
            }
            if (devices.empty()) std::cerr << "No responding ADS controller found.\n";
            return devices.empty() ? 1 : 0;
        }
        if (command == "route" && (argc == 3 || argc == 4)) {
            auto devices = cx7000::discover(argv[2]);
            if (devices.size() != 1) throw std::runtime_error("The selected IPv4 address did not identify exactly one controller");
            const auto& device = devices.front();
            const auto host = cx7000::local_ipv4(device.address);
            std::cerr << "Add the ADS route " << host << ".1.1 on " << device.address << " (" << device.net_id << ")\n";
            const char* password = getpass("Controller password: ");
            if (!password || !*password) throw std::runtime_error("A controller password is required");
            cx7000::install_route(device, host, host + ".1.1", argc == 4 ? argv[3] : "Administrator", password);
            std::cout << "ADS route configured.\n";
            return 0;
        }
        if (command != "serve") throw std::invalid_argument("Unknown command. Run with --help");
        bool simulated = false;
        cx7000::ServerSettings settings;
        for (int i = 2; i < argc; ++i) {
            const std::string_view option = argv[i];
            if (option == "--simulate") {
                simulated = true;
                continue;
            }
            if (i + 1 >= argc) throw std::invalid_argument("Missing value for " + std::string(option));
            const std::string_view value = argv[++i];
            if (option == "--web-address") settings.web_address = value;
            else if (option == "--modbus-address") settings.modbus_address = value;
            else if (option == "--http-port") settings.http_port = port(value);
            else if (option == "--modbus-port") settings.modbus_port = port(value);
            else if (option == "--esi") settings.esi = value;
            else if (option == "--local-ams") settings.local_net_id = value;
            else throw std::invalid_argument("Unknown option: " + std::string(option));
        }
        cx7000::Gateway gateway(simulated);
        cx7000::serve(gateway, settings);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
