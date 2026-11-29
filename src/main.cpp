#include "cx7000/web.hpp"
#include "cx7000/boot_map.hpp"
#include "cx7000/boot_deploy.hpp"
#include "cx7000/io_program.hpp"
#include "cx7000/project.hpp"
#include "deployment_lock.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <sys/file.h>
#include <unistd.h>

namespace {
volatile std::sig_atomic_t boot_interrupted = 0;
void interrupt_boot(int) { boot_interrupted = 1; }
void boot_checkpoint()
{
    if (boot_interrupted) throw std::runtime_error("Boot deployment interrupted");
}

class BootSignals {
public:
    BootSignals()
    {
        boot_interrupted = 0;
        struct sigaction action{};
        action.sa_handler = interrupt_boot;
        sigemptyset(&action.sa_mask);
        for (unsigned i = 0; i < signals.size(); ++i) {
            if (sigaction(signals[i], &action, &previous[i])) {
                const int error = errno;
                for (unsigned j = 0; j < i; ++j) sigaction(signals[j], &previous[j], nullptr);
                throw std::system_error(error, std::generic_category(), "Cannot install boot interruption handler");
            }
        }
    }
    ~BootSignals()
    {
        for (unsigned i = 0; i < signals.size(); ++i) sigaction(signals[i], &previous[i], nullptr);
    }
private:
    static constexpr std::array<int, 3> signals{SIGINT, SIGTERM, SIGHUP};
    std::array<struct sigaction, 3> previous{};
};

void help()
{
    std::cout
        << "open-cx7000 discover [IPv4]\n"
        << "open-cx7000 route IPv4 [Administrator]\n"
        << "open-cx7000 receiver-status IPv4 [local AMS Net ID]\n"
        << "open-cx7000 receiver-map IPv4 [local AMS Net ID]\n"
        << "open-cx7000 sketch-start IPv4 [local AMS Net ID]\n"
        << "open-cx7000 sketch-stop IPv4 [local AMS Net ID]\n"
        << "open-cx7000 sketch-compile IPv4 SOURCE.cpp PROJECTS_DIR --esi DIR [--local-ams NETID]\n"
        << "open-cx7000 sketch-build REFERENCE_DIR CONFIG.json SOURCE.cpp|- PROJECTS_DIR --esi DIR\n"
        << "open-cx7000 receiver-tag CurrentConfig.xml\n"
        << "open-cx7000 boot-backup IPv4 NEW_BACKUP_DIR [local AMS Net ID]\n"
        << "open-cx7000 boot-install IPv4 PACKAGE_DIR NEW_BACKUP_DIR [local AMS Net ID]\n"
        << "open-cx7000 boot-restore IPv4 SAVED_BACKUP_DIR NEW_BACKUP_DIR [local AMS Net ID]\n"
        << "open-cx7000 boot-install-io IPv4 PACKAGE_DIR NEW_BACKUP_DIR [local AMS Net ID]\n"
        << "open-cx7000 boot-restore-io IPv4 SAVED_BACKUP_DIR NEW_BACKUP_DIR [local AMS Net ID]\n"
        << "open-cx7000 serve [--simulate] [--esi DIR] [--local-ams NETID]\n"
        << "                  [--web-address IPV4] [--http-port PORT]\n"
        << "                  [--modbus-address IPV4] [--modbus-port PORT] [--projects DIR]\n";
}

cx7000::Device discover_selected(const char* address)
{
    auto devices = cx7000::discover(address);
    if (devices.size() != 1) throw std::runtime_error("The selected IPv4 address did not identify exactly one controller");
    return std::move(devices.front());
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
        if (command == "sketch-build" && argc >= 6) {
            std::filesystem::path catalog;
            for (int i = 6; i < argc; i += 2) {
                if (i + 1 >= argc || std::string_view(argv[i]) != "--esi") throw std::invalid_argument("Expected --esi DIR");
                catalog = argv[i + 1];
            }
            const auto config = cx7000::read_local_boot_file(argv[3]);
            const auto plan = cx7000::import_configuration({reinterpret_cast<const char*>(config.data()), config.size()});
            const std::filesystem::path reference(argv[2]);
            const cx7000::BootSnapshot saved{cx7000::read_local_boot_pair(reference),
                cx7000::read_local_boot_file(reference / "CurrentConfig.xml"), cx7000::read_local_boot_file(reference / "Port_851.autostart")};
            const auto source = std::string_view(argv[4]) == "-" ? cx7000::BootBytes{} : cx7000::read_local_boot_file(argv[4]);
            const std::optional<std::string_view> sketch = std::string_view(argv[4]) == "-" ? std::nullopt
                : std::optional<std::string_view>{{reinterpret_cast<const char*>(source.data()), source.size()}};
            cx7000::IoProgram program(argv[5], catalog);
            program.compile_from_reference(plan, saved, sketch);
            const auto status = program.status(plan);
            std::cout << "Offline package: " << (std::filesystem::absolute(argv[5]) / status.build_id).string() << '\n'
                      << status.message << '\n';
            return 0;
        }
        if (command == "sketch-compile" && argc >= 5) {
            std::filesystem::path catalog;
            std::string local;
            for (int i = 5; i < argc; i += 2) {
                if (i + 1 >= argc) throw std::invalid_argument("Missing sketch-compile option value");
                const std::string_view option(argv[i]);
                if (option == "--esi") catalog = argv[i + 1];
                else if (option == "--local-ams") local = argv[i + 1];
                else throw std::invalid_argument("Unknown sketch-compile option");
            }
            const auto device = discover_selected(argv[2]);
            if (local.empty()) local = cx7000::local_ipv4(device.address) + ".1.1";
            auto bus = cx7000::inspect_bus(device, local);
            auto channels = cx7000::catalog_channels(bus, catalog);
            cx7000::Gateway gateway(false);
            gateway.preview(std::move(bus), std::move(channels));
            const auto bytes = cx7000::read_local_boot_file(argv[3]);
            cx7000::IoProgram program(argv[4], catalog);
            program.compile_sketch(gateway.view(), {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
            const auto status = program.status(gateway.view());
            std::cout << "Sketch package: " << (std::filesystem::absolute(argv[4]) / status.build_id).string() << '\n'
                      << status.message << '\n';
            return 0;
        }
        if ((command == "sketch-start" || command == "sketch-stop") && (argc == 3 || argc == 4)) {
            const auto device = discover_selected(argv[2]);
            const auto local = argc == 4 ? argv[3] : cx7000::local_ipv4(device.address) + ".1.1";
            const cx7000::detail::DeploymentLock lock(device.net_id);
            cx7000::OutputReceiver monitor(device, local, std::nullopt, true);
            const auto status = monitor.set_sketch_running(command == "sketch-start");
            std::cout << (status.running ? "Sketch running" : "Sketch paused; outputs cleared") << '\n';
            return 0;
        }
        if (command == "boot-backup" || command == "boot-install" || command == "boot-restore"
            || command == "boot-install-io" || command == "boot-restore-io") {
            const bool backup_only = command == "boot-backup";
            const int arguments = backup_only ? 4 : 5;
            if (argc != arguments && argc != arguments + 1) {
                throw std::invalid_argument("Invalid boot command arguments. Run with --help");
            }
            const BootSignals signals;
            const auto device = discover_selected(argv[2]);
            const auto local = argc == arguments + 1 ? argv[arguments] : cx7000::local_ipv4(device.address) + ".1.1";
            const cx7000::detail::DeploymentLock lock(device.net_id);
            const auto transport = cx7000::connect_boot_transport(device, local);
            boot_checkpoint();
            if (backup_only) {
                cx7000::backup_boot(*transport, argv[3], device.net_id);
                std::cout << "Controller boot files saved and verified: " << argv[3] << '\n';
            } else {
                std::cerr << "Local backup: " << argv[4] << '\n';
                if (command == "boot-install") cx7000::install_boot(*transport, argv[3], argv[4], device.net_id, boot_checkpoint);
                else if (command == "boot-install-io") cx7000::install_io_boot(*transport, argv[3], argv[4], device.net_id, boot_checkpoint);
                else if (command == "boot-restore-io") cx7000::restore_io_boot(*transport, argv[3], argv[4], device.net_id, boot_checkpoint);
                else cx7000::restore_boot(*transport, argv[3], argv[4], device.net_id, boot_checkpoint);
                std::cout << "Boot application and configuration verified; CRC checked; PLC is in RUN. Backup: " << argv[4] << '\n';
            }
            return 0;
        }
        if (command == "receiver-tag" && argc == 3) {
            std::ifstream file(argv[2], std::ios::binary);
            if (!file) throw std::runtime_error("Cannot open the boot configuration");
            const std::string xml(std::istreambuf_iterator<char>{file}, {});
            cx7000::receiver_bindings(xml);
            std::cout << "0x" << std::hex << cx7000::boot_configuration_tag(xml) << '\n';
            return 0;
        }
        if (command == "discover" && argc <= 3) {
            auto devices = cx7000::discover(argc == 3 ? argv[2] : "");
            for (const auto& device : devices) {
                std::cout << device.address << '\t' << device.net_id << '\t' << device.name << '\n';
            }
            if (devices.empty()) std::cerr << "No responding ADS controller found.\n";
            return devices.empty() ? 1 : 0;
        }
        if (command == "route" && (argc == 3 || argc == 4)) {
            const auto device = discover_selected(argv[2]);
            const auto host = cx7000::local_ipv4(device.address);
            std::cerr << "Add the ADS route " << host << ".1.1 on " << device.address << " (" << device.net_id << ")\n";
            const char* password = getpass("Controller password: ");
            if (!password || !*password) throw std::runtime_error("A controller password is required");
            cx7000::install_route(device, host, host + ".1.1", argc == 4 ? argv[3] : "Administrator", password);
            std::cout << "ADS route configured.\n";
            return 0;
        }
        if ((command == "receiver-status" || command == "receiver-map") && (argc == 3 || argc == 4)) {
            const auto device = discover_selected(argv[2]);
            const auto local = argc == 4 ? argv[3] : cx7000::local_ipv4(device.address) + ".1.1";
            if (command == "receiver-map") {
                const auto bindings = cx7000::receiver_bindings(cx7000::read_boot_configuration(device, local));
                std::cout << "Direction\tStation\tObject\tSubindex\tBits\tProcess image bit\n";
                for (const auto& binding : bindings) {
                    std::cout << (binding.output ? "Output" : "Input") << '\t'
                              << (binding.station ? std::to_string(binding.station) : "CX7028") << "\t0x"
                              << std::hex << binding.index << std::dec << '\t' << binding.subindex << '\t'
                              << binding.bit_count << '\t' << binding.image_bit << '\n';
                }
                return 0;
            }
            const cx7000::OutputReceiver receiver(device, local, std::nullopt, true);
            const auto state = receiver.status();
            std::cout << (state.kind == cx7000::ProgramKind::sketch ? "Sketch cycles " : "Acknowledged sequence ")
                      << state.acknowledged << '\n'
                      << "Input image 0x" << std::hex << state.inputs << '\n'
                      << "Output image 0x" << state.outputs << '\n'
                      << "Boot configuration tag 0x" << state.boot_tag << '\n';
            if (state.kind == cx7000::ProgramKind::sketch) std::cout << (state.running ? "Sketch running\n" : "Sketch paused\n");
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
            else if (option == "--http-port") settings.http_port = cx7000::parse_tcp_port(value);
            else if (option == "--modbus-port") settings.modbus_port = cx7000::parse_tcp_port(value);
            else if (option == "--esi") settings.esi = value;
            else if (option == "--local-ams") settings.local_net_id = value;
            else if (option == "--projects") settings.projects = value;
            else throw std::invalid_argument("Unknown option: " + std::string(option));
        }
        cx7000::Gateway gateway(simulated);
        cx7000::serve(gateway, settings);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
