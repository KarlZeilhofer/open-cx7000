#include "cx7000/web.hpp"
#include "cx7000/bootstrap_ads.hpp"
#include "cx7000/bootstrap_config.hpp"
#include "cx7000/bootstrap_sd.hpp"
#include "cx7000/boot_map.hpp"
#include "cx7000/boot_deploy.hpp"
#include "cx7000/boot_seed_config.hpp"
#include "cx7000/io_compiler.hpp"
#include "cx7000/io_program.hpp"
#include "cx7000/native_profile.hpp"
#include "cx7000/project.hpp"
#include "cx7000/sketch_module.hpp"
#include "deployment_lock.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <sys/file.h>
#include <thread>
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
        << "open-cx7000 bootstrap-plan --esi DIR VENDOR:PRODUCT:REVISION [...]\n"
        << "open-cx7000 bootstrap-master TARGET_IPV4 NEW_BACKUP_DIR [--replace-project] [--local-ams NETID]\n"
        << "open-cx7000 bootstrap-scan TARGET_IPV4 --esi DIR [--local-ams NETID]\n"
        << "open-cx7000 bootstrap-generated TARGET_IPV4 SCAN.json PROJECTS_DIR NEW_BACKUP_DIR --esi DIR [--sketch SOURCE.cpp] [--local-ams NETID]\n"
        << "open-cx7000 bootstrap-restore TARGET_IPV4 BACKUP_DIR [local AMS Net ID]\n"
        << "open-cx7000 bootstrap-master-sd SD_ROOT TARGET_AMS NEW_BACKUP_DIR [--replace-project]\n"
        << "open-cx7000 bootstrap-generated-sd SD_ROOT CONFIG.json PROJECTS_DIR NEW_BACKUP_DIR --esi DIR [--sketch SOURCE.cpp]\n"
        << "open-cx7000 bootstrap-sd SD_ROOT REFERENCE_DIR CONFIG.json TARGET_IPV4 TARGET_AMS PROJECTS_DIR NEW_BACKUP_DIR --esi DIR\n"
        << "open-cx7000 bootstrap-check TARGET_IPV4 PACKAGE_DIR [local AMS Net ID]\n"
        << "open-cx7000 bootstrap-restore-sd SD_ROOT BACKUP_DIR\n"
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

std::string_view boot_text(const cx7000::BootBytes& bytes)
{
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

cx7000::BootSnapshot read_reference(const std::filesystem::path& directory)
{
    return {cx7000::read_local_boot_pair(directory), cx7000::read_local_boot_file(directory / "CurrentConfig.xml"),
            cx7000::read_local_boot_file(directory / "Port_851.autostart")};
}

cx7000::Identity planned_identity(std::string_view spec)
{
    std::array<std::uint32_t, 3> fields{};
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto separator = spec.find(':');
        auto number = spec.substr(0, separator);
        const bool hexadecimal = number.starts_with("0x") || number.starts_with("#x");
        if (hexadecimal) number.remove_prefix(2);
        if (number.empty() || (separator == std::string_view::npos) != (i + 1 == fields.size())) {
            throw std::invalid_argument("Expected a terminal identity as VENDOR:PRODUCT:REVISION");
        }
        const auto end = number.data() + number.size();
        const auto parsed = std::from_chars(number.data(), end, fields[i], hexadecimal ? 16 : 10);
        if (parsed.ec != std::errc{} || parsed.ptr != end) throw std::invalid_argument("Invalid terminal identity: " + std::string(number));
        if (separator != std::string_view::npos) spec.remove_prefix(separator + 1);
    }
    return {fields[0], fields[1], fields[2]};
}

void bootstrap_plan(const std::filesystem::path& catalog, std::span<char* const> specifications)
{
    cx7000::Bus bus;
    bus.local_net_id = "127.0.0.1.1.1";
    bus.physical_count = specifications.size();
    std::vector<cx7000::Identity> identities;
    for (const auto* specification : specifications) identities.push_back(planned_identity(specification));
    const auto profiles = cx7000::load_native_profiles(catalog, identities);
    for (std::size_t i = 0; i < profiles.size(); ++i) {
        cx7000::Terminal terminal;
        terminal.position = i + 1;
        terminal.station = 1000 + terminal.position;
        terminal.identity = identities[i];
        terminal.model = profiles[i].model;
        bus.configured.push_back(std::move(terminal));
    }
    cx7000::Gateway gateway(false);
    gateway.preview(std::move(bus), cx7000::native_profile_channels(profiles));
    std::cout << cx7000::export_json(gateway.view(), "127.0.0.1", 1502) << '\n';
}

void bootstrap_scan(const cx7000::Device& device, const std::string& local, const std::filesystem::path& catalog)
{
    auto bus = cx7000::inspect_bus(device, local);
    if (bus.master_net_id.empty()) {
        throw std::runtime_error("ADS port 300 reports no configured EtherCAT master");
    }
    if (!bus.physical_count || *bus.physical_count != bus.configured.size()) {
        throw std::runtime_error("ADS EtherCAT master " + bus.master_net_id
                                 + " (port 65535) did not provide a complete physical E-bus scan");
    }
    auto channels = cx7000::catalog_channels(bus, catalog);
    cx7000::Gateway gateway(false);
    gateway.preview(std::move(bus), std::move(channels));
    std::cout << cx7000::export_json(gateway.view(), "127.0.0.1", 1502) << '\n';
}

void bootstrap_master(int argc, char* const argv[])
{
    if (argc < 4) throw std::invalid_argument("Invalid bootstrap-master arguments. Run with --help");
    bool replace = false;
    std::string local;
    for (int i = 4; i < argc; ++i) {
        const std::string_view option(argv[i]);
        if (option == "--replace-project" && !replace) replace = true;
        else if (option == "--local-ams" && local.empty() && i + 1 < argc && argv[i + 1][0]
            && !std::string_view(argv[i + 1]).starts_with("--")) local = argv[++i];
        else throw std::invalid_argument("Invalid bootstrap-master option. Run with --help");
    }
    const auto device = discover_selected(argv[2]);
    if (local.empty()) local = cx7000::local_ipv4(device.address) + ".1.1";
    const BootSignals signals;
    const cx7000::detail::DeploymentLock lock(device.net_id);
    const auto transport = cx7000::connect_boot_transport(device, local);
    cx7000::install_master_seed_ads(*transport, device.net_id, argv[3], replace, boot_checkpoint);
    std::cout << "Experimental EtherCAT master configuration installed via ADS. Backup: " << argv[3] << '\n';
}

std::filesystem::path project_workspace(const std::filesystem::path& sd, const std::filesystem::path& path)
{
    namespace fs = std::filesystem;
    const auto target_directory = fs::canonical(sd);
    const auto workspace = fs::weakly_canonical(fs::absolute(path));
    if (std::mismatch(target_directory.begin(), target_directory.end(), workspace.begin(), workspace.end()).first
        == target_directory.end()) {
        throw std::invalid_argument("Select a project directory outside the CX7000 SD card");
    }
    return workspace;
}

void bootstrap_sd(char* const argv[])
{
    namespace fs = std::filesystem;
    const fs::path sd = argv[2];
    const auto workspace = project_workspace(sd, argv[7]);
    in_addr address{};
    if (inet_pton(AF_INET, argv[5], &address) != 1) throw std::invalid_argument("Expected the new CX7000 IPv4 address");
    const auto previous = cx7000::bootstrap_sd_configuration(sd);
    auto reference = read_reference(argv[3]);
    const auto rebound = cx7000::rebind_boot_configuration(boot_text(reference.config), argv[6]);
    auto plan = cx7000::import_configuration(boot_text(cx7000::read_local_boot_file(argv[4])));
    plan.bus.controller.address = argv[5];
    plan.bus.controller.net_id = argv[6];
    plan.bus.controller.name = "CX7000";
    plan.bus.local_net_id = "127.0.0.1.1.1";
    // Both the new PLC runtime and the planned E-bus master belong to this target.
    plan.bus.master_net_id = plan.bus.controller.net_id.substr(0, plan.bus.controller.net_id.size() - 4) + ".2.1";
    reference.config.assign(rebound.begin(), rebound.end());
    if (previous && !cx7000::is_factory_boot_configuration(boot_text(*previous))) {
        try {
            cx7000::verify_io_configuration_replacement(rebound, boot_text(*previous));
        } catch (const std::exception& error) {
            throw std::runtime_error(std::string("The SD card has a different TwinCAT project: ") + error.what());
        }
        reference.config = *previous;
    }
    cx7000::IoProgram compiler(workspace, argv[10]);
    compiler.compile_from_reference(plan, reference, std::nullopt);
    const auto package = fs::absolute(workspace) / compiler.status(plan).build_id;
    const cx7000::BootSnapshot candidate{cx7000::read_local_boot_pair(package),
        cx7000::read_local_boot_file(package / "CurrentConfig.xml"), {}};
    const BootSignals signals;
    cx7000::install_bootstrap_sd(sd, candidate, argv[8], &previous, boot_checkpoint);
    std::cout << "First boot project installed on SD. Package: " << package.string() << '\n'
              << "Backup: " << argv[8] << '\n';
}

void bootstrap_generated_sd(char* const argv[], bool custom)
{
    namespace fs = std::filesystem;
    const fs::path sd = argv[2];
    const auto workspace = project_workspace(sd, argv[4]);
    const auto previous = cx7000::bootstrap_sd_configuration(sd);
    auto plan = cx7000::import_configuration(boot_text(cx7000::read_local_boot_file(argv[3])));
    const auto seed = cx7000::build_master_seed_config(plan.bus.controller.net_id);
    if (!previous || boot_text(*previous) != seed) {
        throw std::runtime_error("The SD configuration does not match the scan-only project for this target AMS Net ID");
    }
    if (plan.bus.configured.empty()) {
        throw std::runtime_error("The experimental gateway build requires at least one E-bus terminal in the scan");
    }
    const auto master = plan.bus.controller.net_id.substr(0, plan.bus.controller.net_id.size() - 4) + ".2.1";
    if (plan.bus.master_net_id != master) {
        throw std::runtime_error("The plan must be exported by bootstrap-scan from the target EtherCAT master");
    }
    const auto source = custom ? cx7000::read_local_boot_file(argv[9]) : cx7000::BootBytes{};
    cx7000::IoProgram compiler(workspace, argv[7]);
    compiler.compile_from_seed(plan, custom ? std::optional(boot_text(source)) : std::nullopt);
    const auto package = workspace / compiler.status(plan).build_id;
    const cx7000::BootSnapshot candidate{cx7000::read_local_boot_pair(package),
        cx7000::read_local_boot_file(package / "CurrentConfig.xml"), {}};
    const BootSignals signals;
    cx7000::install_bootstrap_sd(sd, candidate, argv[5], &previous, boot_checkpoint);
    std::cout << "Experimental generated PLC project installed on SD. Package: " << package.string() << '\n'
              << "Backup: " << argv[5] << '\n';
}

void bootstrap_check(const cx7000::Device& device, const std::string& local,
                     const std::filesystem::path& package)
{
    const auto plan = cx7000::import_configuration(boot_text(cx7000::read_local_boot_file(package / "config.json")));
    if (plan.bus.controller.net_id != device.net_id) throw std::invalid_argument("First boot package belongs to a different CX7000");
    const auto config = cx7000::read_local_boot_file(package / "CurrentConfig.xml");
    if (cx7000::read_boot_configuration(device, local) != boot_text(config)) {
        throw std::runtime_error("The controller boot configuration differs from the first boot package");
    }
    const auto bus = cx7000::inspect_bus(device, local);
    if (bus.master_net_id != plan.bus.master_net_id || bus.physical_count != plan.bus.physical_count
        || bus.configured.size() != plan.bus.configured.size()) {
        throw std::runtime_error("The running E-bus master or physical terminal count differs from the planned configuration");
    }
    for (std::size_t i = 0; i < bus.configured.size(); ++i) {
        const auto& actual = bus.configured[i];
        const auto& expected = plan.bus.configured[i];
        const auto position = "E-bus position " + std::to_string(i + 1) + " (" + expected.model + ")";
        if (actual.identity != expected.identity || actual.position != expected.position || actual.station != expected.station) {
            throw std::runtime_error(position + " differs from the planned identity or station address");
        }
        if ((actual.state & 0x1f) != 8) {
            throw std::runtime_error(position + " has not reached OP (AL status " + std::to_string(actual.state) + ")");
        }
    }
    const auto info = cx7000::inspect_sketch_module(cx7000::read_local_boot_file(package / "module.bin"));
    const bool custom = info.mode == cx7000::ProcessProgramMode::sketch;
    const cx7000::OutputReceiver receiver(device, local, cx7000::boot_configuration_tag(boot_text(config)), custom);
    const auto status = receiver.status();
    const auto layout = cx7000::process_image_layout(plan.channels);
    const auto kind = custom ? cx7000::ProgramKind::sketch : cx7000::ProgramKind::io;
    if (!status.extended || status.kind != kind || status.fault
        || status.input_image.size() != layout.input_bytes || status.output_image.size() != layout.output_bytes
        || (!custom && std::any_of(status.output_image.begin(), status.output_image.end(), [](auto byte) { return byte != 0; }))) {
        throw std::runtime_error("The PLC program or process image differs from the generated package (fault "
                                 + std::to_string(status.fault) + ")");
    }
    if (custom) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const auto next = receiver.status();
        if (!status.running || !next.running || next.fault || next.acknowledged == status.acknowledged) {
            throw std::runtime_error("The standalone program did not confirm new PLC cycles");
        }
    }
    std::cout << "PLC RUN, " << bus.configured.size() << " E-bus terminals in OP, boot configuration and "
              << (custom ? "standalone program cycles" : "zero output image") << " verified.\n";
}

void require_bootstrap_inventory(const cx7000::Bus& expected, const cx7000::Bus& actual)
{
    if (actual.controller.address != expected.controller.address || actual.controller.net_id != expected.controller.net_id
        || actual.master_net_id != expected.master_net_id || !actual.physical_count
        || actual.physical_count != expected.physical_count || actual.configured.size() != expected.configured.size()) {
        throw std::runtime_error("The controller, E-bus master or physical terminal count changed. Run bootstrap-scan again");
    }
    for (std::size_t i = 0; i < actual.configured.size(); ++i) {
        const auto& terminal = actual.configured[i];
        const auto& from_scan = expected.configured[i];
        if (terminal.position != from_scan.position || terminal.station != from_scan.station
            || terminal.identity != from_scan.identity || terminal.serial != from_scan.serial) {
            throw std::runtime_error("E-bus position " + std::to_string(i + 1) + " ("
                + from_scan.model + ") differs from the saved scan. Run bootstrap-scan again");
        }
    }
}

void bootstrap_generated(int argc, char* const argv[])
{
    if (argc < 8) throw std::invalid_argument("Invalid bootstrap-generated arguments. Run with --help");
    std::filesystem::path catalog, sketch;
    std::string local;
    for (int i = 6; i < argc; i += 2) {
        if (i + 1 == argc || !argv[i + 1][0] || std::string_view(argv[i + 1]).starts_with("--")) {
            throw std::invalid_argument("Missing bootstrap-generated option value");
        }
        const std::string_view option(argv[i]);
        if (option == "--esi" && catalog.empty()) catalog = argv[i + 1];
        else if (option == "--sketch" && sketch.empty()) sketch = argv[i + 1];
        else if (option == "--local-ams" && local.empty()) local = argv[i + 1];
        else throw std::invalid_argument("Invalid bootstrap-generated option. Run with --help");
    }
    if (catalog.empty()) throw std::invalid_argument("Supply an ESI catalog with --esi DIR");

    const auto device = discover_selected(argv[2]);
    auto plan = cx7000::import_configuration(boot_text(cx7000::read_local_boot_file(argv[3])));
    if (plan.bus.controller.address != device.address || plan.bus.controller.net_id != device.net_id) {
        throw std::invalid_argument("The bootstrap-scan file belongs to a different target controller");
    }
    const auto master = device.net_id.substr(0, device.net_id.size() - 4) + ".2.1";
    if (plan.bus.master_net_id != master || plan.bus.configured.empty()) {
        throw std::invalid_argument("Use bootstrap-scan on the target with at least one E-bus terminal connected");
    }
    if (local.empty()) local = cx7000::local_ipv4(device.address) + ".1.1";
    plan.bus.local_net_id = local;

    const auto workspace = std::filesystem::absolute(argv[4]);
    const auto source = sketch.empty() ? cx7000::BootBytes{} : cx7000::read_local_boot_file(sketch);
    cx7000::IoProgram compiler(workspace, catalog);
    compiler.compile_from_seed(plan, sketch.empty() ? std::nullopt : std::optional(boot_text(source)));
    const auto package = workspace / compiler.status(plan).build_id;
    const cx7000::BootSnapshot candidate{cx7000::read_local_boot_pair(package),
        cx7000::read_local_boot_file(package / "CurrentConfig.xml"), {}};
    const BootSignals signals;
    const cx7000::detail::DeploymentLock lock(device.net_id);
    require_bootstrap_inventory(plan.bus, cx7000::inspect_bus(device, local));
    {
        const auto transport = cx7000::connect_boot_transport(device, local);
        cx7000::install_generated_boot_ads(*transport, device.net_id, candidate, argv[5], boot_checkpoint);
    }
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;) {
            boot_checkpoint();
            try {
                bootstrap_check(device, local, package);
                break;
            } catch (const std::exception&) {
                if (std::chrono::steady_clock::now() >= deadline) throw;
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
        }
    } catch (const std::exception& failure) {
        const std::string reason = failure.what();
        try {
            const auto transport = cx7000::connect_boot_transport(device, local);
            cx7000::restore_bootstrap_ads(*transport, device.net_id, argv[5]);
        } catch (const std::exception& rollback) {
            throw std::runtime_error(reason + ". Automatic boot recovery failed: " + rollback.what()
                                     + ". Backup: " + argv[5]);
        }
        throw std::runtime_error(reason + ". Previous boot files restored. Backup: " + argv[5]);
    }
    std::cout << "Experimental generated PLC project installed via ADS. Package: " << package.string() << '\n'
              << "Backup: " << argv[5] << '\n';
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
        if (command == "bootstrap-plan") {
            if (argc < 5 || argc > 4100 || std::string_view(argv[2]) != "--esi") {
                throw std::invalid_argument("Invalid bootstrap-plan arguments. Run with --help");
            }
            bootstrap_plan(argv[3], {argv + 4, static_cast<std::size_t>(argc - 4)});
            return 0;
        }
        if (command == "bootstrap-master") {
            bootstrap_master(argc, argv);
            return 0;
        }
        if (command == "bootstrap-generated") {
            bootstrap_generated(argc, argv);
            return 0;
        }
        if (command == "bootstrap-restore") {
            if (argc != 4 && argc != 5) throw std::invalid_argument("Invalid bootstrap-restore arguments. Run with --help");
            const auto device = discover_selected(argv[2]);
            const auto local = argc == 5 ? argv[4] : cx7000::local_ipv4(device.address) + ".1.1";
            const BootSignals signals;
            const cx7000::detail::DeploymentLock lock(device.net_id);
            const auto transport = cx7000::connect_boot_transport(device, local);
            cx7000::restore_bootstrap_ads(*transport, device.net_id, argv[3], boot_checkpoint);
            std::cout << "Previous controller boot files restored via ADS.\n";
            return 0;
        }
        if (command == "bootstrap-master-sd") {
            if (argc != 5 && (argc != 6 || std::string_view(argv[5]) != "--replace-project")) {
                throw std::invalid_argument("Invalid bootstrap-master-sd arguments. Run with --help");
            }
            const auto configuration = cx7000::build_master_seed_config(argv[3]);
            const BootSignals signals;
            cx7000::install_master_seed_sd(argv[2], configuration, argv[4], argc == 6, boot_checkpoint);
            std::cout << "Experimental EtherCAT master configuration installed on SD. Backup: " << argv[4] << '\n';
            return 0;
        }
        if (command == "bootstrap-scan") {
            if ((argc != 5 && argc != 7) || std::string_view(argv[3]) != "--esi"
                || (argc == 7 && std::string_view(argv[5]) != "--local-ams")) {
                throw std::invalid_argument("Invalid bootstrap-scan arguments. Run with --help");
            }
            const auto device = discover_selected(argv[2]);
            const auto local = argc == 7 ? std::string(argv[6]) : cx7000::local_ipv4(device.address) + ".1.1";
            bootstrap_scan(device, local, argv[4]);
            return 0;
        }
        if (command == "bootstrap-generated-sd") {
            if ((argc != 8 && argc != 10) || std::string_view(argv[6]) != "--esi"
                || (argc == 10 && std::string_view(argv[8]) != "--sketch")) {
                throw std::invalid_argument("Invalid bootstrap-generated-sd arguments. Run with --help");
            }
            bootstrap_generated_sd(argv, argc == 10);
            return 0;
        }
        if (command == "bootstrap-sd") {
            if (argc != 11 || std::string_view(argv[9]) != "--esi") {
                throw std::invalid_argument("Invalid bootstrap-sd arguments. Run with --help");
            }
            bootstrap_sd(argv);
            return 0;
        }
        if (command == "bootstrap-check") {
            if (argc != 4 && argc != 5) throw std::invalid_argument("Invalid bootstrap-check arguments. Run with --help");
            const auto device = discover_selected(argv[2]);
            const auto local = argc == 5 ? argv[4] : cx7000::local_ipv4(device.address) + ".1.1";
            const cx7000::detail::DeploymentLock lock(device.net_id);
            bootstrap_check(device, local, argv[3]);
            return 0;
        }
        if (command == "bootstrap-restore-sd") {
            if (argc != 4) throw std::invalid_argument("Invalid bootstrap-restore-sd arguments. Run with --help");
            const BootSignals signals;
            cx7000::restore_bootstrap_sd(argv[2], argv[3], boot_checkpoint);
            std::cout << "SD boot project restored.\n";
            return 0;
        }
        if (command == "sketch-build" && argc >= 6) {
            std::filesystem::path catalog;
            for (int i = 6; i < argc; i += 2) {
                if (i + 1 >= argc || std::string_view(argv[i]) != "--esi") throw std::invalid_argument("Expected --esi DIR");
                catalog = argv[i + 1];
            }
            const auto config = cx7000::read_local_boot_file(argv[3]);
            const auto plan = cx7000::import_configuration({reinterpret_cast<const char*>(config.data()), config.size()});
            const auto saved = read_reference(argv[2]);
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
