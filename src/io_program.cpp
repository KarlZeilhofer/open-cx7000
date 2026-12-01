#include "cx7000/io_program.hpp"
#include "cx7000/boot_deploy.hpp"
#include "cx7000/boot_map.hpp"
#include "cx7000/boot_seed_app.hpp"
#include "cx7000/boot_seed_config.hpp"
#include "cx7000/io_compiler.hpp"
#include "cx7000/sketch_module.hpp"
#include "cx7000/native_topology.hpp"
#include "cx7000/native_retain_config.hpp"
#include "boot_seed_plc_config.hpp"
#include "deployment_lock.hpp"

#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <mutex>
#include <optional>
#include <spawn.h>
#include <sstream>
#include <iomanip>
#include <stdexcept>
#include <system_error>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace cx7000 {
namespace fs = std::filesystem;
namespace {
using namespace std::chrono_literals;

std::string digest(std::string_view bytes)
{
    std::array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
    SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), hash.data());
    std::string result;
    constexpr std::string_view digits = "0123456789abcdef";
    for (auto byte : hash) { result += digits[byte >> 4]; result += digits[byte & 15]; }
    return result;
}

std::string fingerprint(View view)
{
    view.active = false;
    view.standalone = false;
    view.program_running = false;
    for (auto& channel : view.channels) channel.receiver_bit.reset();
    std::string key = export_json(view, "", 0) + view.bus.local_net_id + '\n';
    for (const auto& terminal : view.bus.configured) key += std::to_string(terminal.station) + '\n';
    return digest(key);
}

std::optional<std::string> unavailable(const View& view)
{
    if (view.simulated || view.bus.controller.net_id.empty()) return "Zuerst einen CX7000 auswählen und den E-Bus scannen.";
    if (view.active) return "Vor dem Kompilieren oder Hochladen die aktive Konfiguration deaktivieren.";
    if (view.bus.master_net_id.empty() && !view.bus.physical_count) {
        return "Kein konfigurierter E-Bus-Master. Einen neuen CX7000 zuerst mit bootstrap-sd einrichten (siehe README).";
    }
    if (view.bus.local_net_id.empty() || !view.bus.physical_count || *view.bus.physical_count != view.bus.configured.size()) {
        return "Ein bestätigter physischer E-Bus-Scan ist erforderlich.";
    }
    if (view.channels.empty()) return "Der Scan enthält keine I/O-Kanäle.";
    try { (void)process_image_layout(view.channels); }
    catch (const std::exception& error) { return error.what(); }
    return {};
}

void require_view(const View& view)
{
    if (const auto reason = unavailable(view)) throw std::runtime_error(*reason);
}

void require_inventory(const Bus& before, const Bus& now)
{
    if (before.controller.address != now.controller.address || before.controller.net_id != now.controller.net_id
        || before.master_net_id != now.master_net_id || !now.physical_count
        || before.physical_count != now.physical_count || before.configured.size() != now.configured.size()) {
        throw std::runtime_error("Der E-Bus hat sich seit dem Scan geändert. Erneut scannen und kompilieren.");
    }
    for (std::size_t i = 0; i < before.configured.size(); ++i) {
        const auto& a = before.configured[i];
        const auto& b = now.configured[i];
        if (a.position != b.position || a.station != b.station || a.identity != b.identity || a.serial != b.serial) {
            throw std::runtime_error("Reihenfolge oder Identität der Klemmen hat sich geändert. Erneut scannen und kompilieren.");
        }
    }
}

fs::path default_workspace()
{
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data) return fs::path(data) / "open-cx7000";
    if (const char* home = std::getenv("HOME"); home && *home) return fs::path(home) / ".local/share/open-cx7000";
    throw std::runtime_error("Für die I/O-SPS einen Projektordner mit --projects angeben.");
}

fs::path build_directory(const fs::path& workspace)
{
    fs::create_directories(workspace);
    fs::permissions(workspace, fs::perms::owner_all);
    std::string pattern = (fs::absolute(workspace) / "io-XXXXXX").string();
    if (!::mkdtemp(pattern.data())) throw std::system_error(errno, std::generic_category(), "Cannot create I/O project directory");
    return pattern;
}

void save(const fs::path& path, std::string_view data)
{
    write_local_boot_file(path, {reinterpret_cast<const std::uint8_t*>(data.data()), data.size()});
    fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write);
}

void durable_backup(const fs::path& path, std::span<const std::uint8_t> bytes)
{
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "Cannot create retain backup");
    try {
        std::size_t done = 0;
        while (done < bytes.size()) {
            const auto written = ::write(fd, bytes.data() + done, bytes.size() - done);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) throw std::system_error(errno, std::generic_category(), "Cannot write retain backup");
            done += written;
        }
        if (::fsync(fd)) throw std::system_error(errno, std::generic_category(), "Cannot sync retain backup");
    } catch (...) { ::close(fd); throw; }
    if (::close(fd)) throw std::system_error(errno, std::generic_category(), "Cannot close retain backup");
    // Sync every ancestor too: mkdtemp/create_directories may have just
    // created the project's entry or its workspace, not only the file itself.
    for (auto directory = fs::canonical(path.parent_path()); ; directory = directory.parent_path()) {
        const int parent = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (parent < 0) throw std::system_error(errno, std::generic_category(), "Cannot open retain backup directory");
        const int synced = ::fsync(parent);
        const auto saved_errno = errno;
        ::close(parent);
        if (synced) throw std::system_error(saved_errno, std::generic_category(), "Cannot sync retain backup directory");
        if (directory == directory.parent_path()) break;
    }
    const auto actual = read_local_boot_file(path);
    if (actual.size() != bytes.size() || !std::equal(actual.begin(), actual.end(), bytes.begin())) {
        throw std::runtime_error("Retain backup readback differs; storage initialization refused");
    }
}

fs::path resources()
{
    for (const auto* root : {CX7000_SOURCE_RESOURCES, CX7000_INSTALLED_RESOURCES}) {
        if (fs::is_regular_file(fs::path(root) / "examples/standalone/output_receiver.cpp")) return root;
    }
    throw std::runtime_error("Die C++-Quellen der I/O-SPS fehlen. Open CX7000 mit den Compiler-Ressourcen installieren.");
}

void copy_resources(const fs::path& directory)
{
    const auto root = resources();
    for (const auto* name : {"examples/standalone/entry.cpp", "examples/standalone/output_receiver.cpp",
                            "examples/standalone/output_receiver_memory.hpp", "examples/standalone/watchdog-reference.ld",
                            "include/cx7000/output_frame.hpp", "include/cx7000/watchdog.hpp", "include/cx7000/sketch.hpp",
                            "include/cx7000/arduino.hpp", "include/cx7000/sketch_runtime.hpp", "include/Arduino.h",
                            "include/cx7000/process_image.hpp", "include/cx7000/process_wire.hpp",
                            "include/cx7000/diagnostics.hpp", "include/cx7000/native_services.hpp",
                            "include/cx7000/retain.hpp", "include/cx7000/native_retain.hpp", "include/cx7000/native_spi.hpp",
                            "examples/standalone/sketch_runtime.cpp", "examples/standalone/sketch_module.ld",
                            "examples/standalone/seed_plc.S", "examples/standalone/seed_plc.ld", "examples/standalone/seed_plc_task.cpp",
                            "examples/standalone/sketch_trampoline.S", "examples/standalone/native_services.cpp",
                            "examples/standalone/native_retain.cpp", "examples/standalone/native_spi.cpp"}) {
        const fs::path relative(name);
        fs::create_directories((directory / relative).parent_path());
        fs::copy_file(root / relative, directory / relative);
    }
}

std::string compiler_log(const fs::path& path)
{
    const auto bytes = read_local_boot_file(path);
    const auto start = bytes.size() > 2000 ? bytes.size() - 2000 : 0;
    return std::string(bytes.begin() + start, bytes.end());
}

void run(const std::vector<std::string>& arguments, const fs::path& log, const std::function<void()>& checkpoint)
{
    const int fd = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "Cannot create compiler log");
    std::vector<char*> argv;
    for (const auto& argument : arguments) argv.push_back(const_cast<char*>(argument.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    const int action_error = posix_spawn_file_actions_init(&actions);
    const int attribute_error = posix_spawnattr_init(&attributes);
    if (action_error || attribute_error) {
        if (!action_error) posix_spawn_file_actions_destroy(&actions);
        if (!attribute_error) posix_spawnattr_destroy(&attributes);
        ::close(fd);
        throw std::runtime_error("Cannot prepare the ARM compiler process");
    }
    const int setup_error = posix_spawn_file_actions_adddup2(&actions, fd, STDOUT_FILENO)
        | posix_spawn_file_actions_adddup2(&actions, fd, STDERR_FILENO)
        | posix_spawnattr_setpgroup(&attributes, 0)
        | posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
    pid_t process = -1;
    const int started = setup_error ? setup_error : posix_spawnp(&process, argv.front(), &actions, &attributes, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    ::close(fd);
    if (started) {
        throw std::runtime_error("ARM-Toolchain nicht verfügbar: " + arguments.front()
            + (arguments.front().find("arm-none-eabi") != std::string::npos
                ? ". Unter Debian: sudo apt install gcc-arm-none-eabi libstdc++-arm-none-eabi-dev libnewlib-dev"
                : ". Unter Debian: sudo apt install g++-arm-linux-gnueabihf binutils-arm-linux-gnueabihf"));
    }
    const auto deadline = Gateway::Clock::now() + 60s;
    int status = 0;
    for (;;) {
        const auto result = ::waitpid(process, &status, WNOHANG);
        if (result == process) break;
        if (result < 0 && errno != EINTR) throw std::system_error(errno, std::generic_category(), "Cannot wait for ARM compiler");
        try { checkpoint(); } catch (...) {
            ::kill(-process, SIGKILL);
            while (::waitpid(process, &status, 0) < 0 && errno == EINTR) {}
            throw;
        }
        if (Gateway::Clock::now() >= deadline) {
            ::kill(-process, SIGKILL);
            while (::waitpid(process, &status, 0) < 0 && errno == EINTR) {}
            throw std::runtime_error("Zeitlimit beim Kompilieren des ARM-C++-Programms überschritten.");
        }
        std::this_thread::sleep_for(10ms);
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status)) {
        throw std::runtime_error("Kompilieren des ARM-C++-Programms fehlgeschlagen:\n" + compiler_log(log));
    }
}

std::string artifact_digest(const fs::path& directory, bool custom, bool use_seed = false)
{
    std::string content;
    const auto include = [&](const char* name) {
        const auto bytes = read_local_boot_file(directory / name);
        content += name;
        content += '\n' + std::to_string(bytes.size()) + '\n';
        content.append(bytes.begin(), bytes.end());
    };
    for (const auto* name : {"Port_851.app", "Port_851.crc", "CurrentConfig.xml", "PreviousConfig.xml",
                            "main.bin", "config.json", "cx7000_io.hpp", "IO.md"}) include(name);
    if (!use_seed) {
        for (const auto* name : {"reference/Port_851.app", "reference/Port_851.crc", "reference/CurrentConfig.xml"}) include(name);
    }
    if (custom || fs::exists(directory / "module.bin")) {
        for (const auto* name : {"sketch.cpp", "module.bin", "sketch.elf"}) include(name);
    }
    return digest(content);
}

std::string mcu_tool(const char* name)
{
    if (const char* path = std::getenv("PATH")) {
        std::istringstream directories(path);
        for (std::string directory; std::getline(directories, directory, ':');) {
            const auto candidate = fs::path(directory) / name;
            if (::access(candidate.c_str(), X_OK) == 0) return candidate.string();
        }
    }
    if (const char* home = std::getenv("HOME")) {
        const auto candidate = fs::path(home) / ".local/share/open-cx7000/toolchains/arm-none-eabi/usr/bin" / name;
        if (::access(candidate.c_str(), X_OK) == 0) return candidate.string();
    }
    throw std::runtime_error(std::string("MCU-Toolchain fehlt: ") + name
        + ". Unter Debian: sudo apt install gcc-arm-none-eabi libstdc++-arm-none-eabi-dev libnewlib-dev");
}

std::vector<std::string> mcu_includes(const fs::path& compiler)
{
    const auto prefix = compiler.parent_path().parent_path();
    const auto headers = prefix / "include/newlib/c++";
    if (!fs::is_directory(headers)) return {};
    std::vector<fs::path> versions;
    for (const auto& entry : fs::directory_iterator(headers)) if (entry.is_directory()) versions.push_back(entry.path());
    std::sort(versions.begin(), versions.end());
    if (versions.empty()) return {};
    const auto version = versions.back();
    const auto hard = version / "arm-none-eabi/thumb/v7e-m+dp/hard";
    return {"-isystem", version.string(), "-isystem",
            (fs::is_directory(hard) ? hard : version / "arm-none-eabi").string(),
            "-isystem", (prefix / "include/newlib").string()};
}

void verify_sketch(const View& view, std::uint32_t tag, const std::function<void()>& checkpoint)
{
    OutputReceiver monitor(view.bus.controller, view.bus.local_net_id, tag, true);
    const auto initial = monitor.status();
    if (initial.kind != ProgramKind::sketch) throw std::runtime_error("Der Controller führt den eigenen Sketch nicht aus.");
    const auto deadline = Gateway::Clock::now() + 1s;
    do {
        checkpoint();
        std::this_thread::sleep_for(10ms);
        if (monitor.status().acknowledged != initial.acknowledged) return;
    } while (Gateway::Clock::now() < deadline);
    throw std::runtime_error("Der eigene Sketch bestätigt keine neuen SPS-Zyklen.");
}

void zero_receiver(const View& view, std::uint32_t tag)
{
    OutputReceiver receiver(view.bus.controller, view.bus.local_net_id, tag);
    const auto initial = receiver.status();
    const auto sequence = initial.extended
        ? receiver.send(view.timeout, std::vector<std::uint8_t>(initial.output_image.size(), 0)).acknowledged
        : receiver.send(view.timeout, 0).acknowledged;
    const auto deadline = Gateway::Clock::now() + 1s;
    do {
        const auto status = receiver.status();
        if (status.acknowledged != sequence && !status.outputs
            && std::all_of(status.output_image.begin(), status.output_image.end(), [](auto byte) { return byte == 0; })) return;
        std::this_thread::sleep_for(10ms);
    } while (Gateway::Clock::now() < deadline);
    throw std::runtime_error("Die neue I/O-SPS quittiert das Ausgangsbild mit Nullwerten nicht.");
}

std::string al_state_name(std::uint16_t status)
{
    switch (status & 0x0f) {
    case 1: return "INIT";
    case 2: return "PREOP";
    case 3: return "BOOTSTRAP";
    case 4: return "SAFEOP";
    case 8: return "OP";
    default: return "Unbekannter AL-Zustand " + std::to_string(status & 0x0f);
    }
}

const char* al_code_description(std::uint16_t code)
{
    switch (code) {
    case 0x001a: return "Synchronisationsfehler";
    case 0x001b: return "SyncManager-Watchdog";
    case 0x001d: return "Ungültige SyncManager-Ausgangskonfiguration";
    case 0x001e: return "Ungültige SyncManager-Eingangskonfiguration";
    default: return "";
    }
}

void write_al_code(std::ostream& out, std::uint16_t code)
{
    out << "AL-Code 0x" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << code << std::dec;
    if (const auto* description = al_code_description(code); *description) out << " (" << description << ")";
}

std::string al_report(const Bus& expected, const BusAlStatus& actual,
                      const std::vector<TerminalAlStatus>& earlier_errors = {})
{
    std::ostringstream report;
    if (actual.physical_count) {
        report << *actual.physical_count << " erkannt, " << expected.configured.size()
               << " erwartet. Modelle laut Scan.\n";
    }
    if (!actual.read_error.empty()) report << actual.read_error << '\n';
    if (actual.terminals.empty()) report << "Keine E-Bus-Klemmen.\n";
    for (std::size_t i = 0; i < actual.terminals.size(); ++i) {
        const auto& terminal = actual.terminals[i];
        report << i + 1 << "  ";
        if (i < expected.configured.size()) report << expected.configured[i].model;
        else report << "Zusätzliche Klemme";
        report << "  ·  ";
        const bool error = terminal.status && (*terminal.status & 0x10);
        const unsigned master = terminal.master_status.value_or(0);
        if (!terminal.status) {
            report << (terminal.read_error.empty() ? "Status nicht verfügbar" : terminal.read_error);
        } else {
            report << al_state_name(*terminal.status);
            if (error) report << " + FEHLER";
            else if (!terminal.operational()) report << " · OP fehlt";
            if (*terminal.status & 0x40) report << " + WARNUNG";
            if (terminal.code && (*terminal.code || (*terminal.status & 0x50))) {
                report << " · ";
                write_al_code(report, *terminal.code);
            }
        }
        if (terminal.master_status) {
            report << " · Masterstatus 0x" << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << master << std::dec;
            if (master & 0x40) report << " (Initialisierungskommando fehlgeschlagen)";
            if (master & 0x20) report << " (Klemmenidentität weicht von der Projektierung ab)";
            if ((master & 0x10) && !error) report << " (Fehlerstatus im Master)";
        }
        if (const unsigned link = terminal.link_status.value_or(0); link) {
            report << " · Linkstatus 0x" << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << link << std::dec;
        }
        if (!error && i < earlier_errors.size() && earlier_errors[i].status) {
            report << " · zuvor " << al_state_name(*earlier_errors[i].status) << " + FEHLER";
            if (earlier_errors[i].code) {
                report << " · ";
                write_al_code(report, *earlier_errors[i].code);
            }
        }
        report << '\n';
    }
    return report.str();
}

void operational_bus(const Bus& expected, const BootCheckpoint& checkpoint,
                     const std::function<void(const std::string&)>& publish)
{
    const auto deadline = Gateway::Clock::now() + 5s;
    std::vector<TerminalAlStatus> earlier_errors;
    bool had_count = false;
    std::string inventory_error;
    do {
        checkpoint();
        const auto actual = read_bus_al_status(expected);
        earlier_errors.resize(std::max(earlier_errors.size(), actual.terminals.size()));
        for (std::size_t i = 0; i < actual.terminals.size(); ++i) {
            const auto& terminal = actual.terminals[i];
            if (terminal.status && (*terminal.status & 0x10)) earlier_errors[i] = terminal;
        }
        if (actual.physical_count || !had_count) {
            had_count = actual.physical_count.has_value();
            publish(al_report(expected, actual, earlier_errors));
        }
        if (actual.physical_count == expected.physical_count
            && std::all_of(actual.terminals.begin(), actual.terminals.end(), [](const auto& terminal) {
                return terminal.operational();
            })) {
            std::optional<Bus> scanned;
            try { scanned = inspect_bus(expected.controller, expected.local_net_id); }
            catch (const std::exception& error) { inventory_error = error.what(); }
            if (scanned && scanned->physical_count) {
                require_inventory(expected, *scanned);
                if (std::all_of(scanned->configured.begin(), scanned->configured.end(), [](const Terminal& terminal) {
                    return (terminal.state & 0x1f) == 8;
                })) return;
                inventory_error = "Mindestens eine Klemme hat OP während der Abschlussprüfung verlassen.";
            } else if (scanned) inventory_error = "Klemmenzahl bei der Abschlussprüfung nicht verfügbar.";
        }
        std::this_thread::sleep_for(100ms);
    } while (Gateway::Clock::now() < deadline);
    std::string reason = "E-Bus-Prüfung fehlgeschlagen. Die Klemmenzustände stehen in der Diagnose";
    if (!inventory_error.empty()) reason += " (Abschlussprüfung: " + inventory_error + ")";
    throw std::runtime_error(reason);
}
}

struct IoProgram::State {
    State(fs::path root, fs::path esi) : workspace(std::move(root)), catalog(std::move(esi)) {}
    mutable std::mutex mutex;
    fs::path workspace, build, catalog;
    Bus deployed_bus;
    std::string key, artifact;
    std::optional<std::string> sketch_source;
    bool offline{}, requires_retain{};
    std::atomic<bool> stopping{};
    IoProgramStatus progress{"idle", "I/O-SPS aus dem Scan kompilieren, danach hochladen.", "", 0, 0, false, false};
};

IoProgram::IoProgram(fs::path workspace, fs::path catalog) : state_(std::make_unique<State>(std::move(workspace), std::move(catalog))) {}
IoProgram::~IoProgram() = default;

IoProgramStatus IoProgram::status(const View& view) const
{
    std::scoped_lock lock(state_->mutex);
    auto result = state_->progress;
    if (result.phase == "uploaded" && result.kind == "sketch" && view.standalone) {
        result.message = view.program_running
            ? "Sketch hochgeladen und läuft eigenständig auf dem CX7000."
            : "Sketch hochgeladen und pausiert; Ausgänge AUS. Mit Sketch starten fortsetzen.";
    }
    result.inputs = result.outputs = 0;
    for (const auto& channel : view.channels) ++(channel.output ? result.outputs : result.inputs);
    result.can_compile = result.can_upload = false;
    if (state_->stopping.load()) return result;
    if (result.phase == "compiling" || result.phase == "uploading") return result;
    if (const auto reason = unavailable(view)) {
        if (result.phase != "error") result.message = *reason;
        if (result.phase == "idle") result.phase = "unavailable";
        return result;
    }
    result.can_compile = true;
    if (!state_->key.empty() && state_->key != fingerprint(view)) {
        result.phase = "stale";
        result.message = "Die Konfiguration wurde geändert. I/O-SPS erneut kompilieren.";
    } else result.can_upload = result.phase == "ready" && !state_->offline && !state_->requires_retain;
    return result;
}

void IoProgram::compile(const View& view, std::string_view modbus_address, unsigned modbus_port)
{
    compile_program(view, std::nullopt, modbus_address, modbus_port);
}

void IoProgram::compile_sketch(const View& view, std::string_view source, std::string_view modbus_address, unsigned modbus_port)
{
    if (source.empty() || source.size() > 65536 || source.find('\0') != std::string_view::npos) {
        throw std::invalid_argument("Sketch-Quelltext muss 1 bis 65536 Bytes ohne Nullzeichen enthalten.");
    }
    compile_program(view, source, modbus_address, modbus_port);
}

void IoProgram::compile_program(const View& view, std::optional<std::string_view> sketch,
                                std::string_view modbus_address, unsigned modbus_port,
                                const BootSnapshot* saved_reference, bool use_seed)
{
    require_view(view);
    const bool offline = saved_reference || use_seed;
    const auto checkpoint = [&] {
        if (state_->stopping.load()) throw std::runtime_error("Server wird beendet. I/O-SPS-Aktion abgebrochen.");
    };
    checkpoint();
    {
        std::scoped_lock lock(state_->mutex);
        if (state_->progress.phase == "compiling" || state_->progress.phase == "uploading") throw std::runtime_error("Eine I/O-SPS-Aktion läuft bereits.");
        state_->progress = {"compiling", "Scan und Bootreferenz prüfen …", "", 0, 0, false, false};
        state_->progress.kind = sketch ? "sketch" : "io";
        state_->sketch_source.reset();
        state_->offline = offline;
        state_->requires_retain = false;
        state_->key.clear();
        state_->build.clear();
    }
    try {
        const auto directory = build_directory(state_->workspace.empty() ? default_workspace() : state_->workspace);
        const detail::DeploymentLock deployment(view.bus.controller.net_id);
        auto current_bus = offline ? view.bus : inspect_bus(view.bus.controller, view.bus.local_net_id);
        require_inventory(view.bus, current_bus);
        for (std::size_t i = 0; i < current_bus.configured.size(); ++i) {
            current_bus.configured[i].pdo_assignment = view.bus.configured[i].pdo_assignment;
            current_bus.configured[i].dc_mode = view.bus.configured[i].dc_mode;
        }
        checkpoint();
        BootSnapshot reference;
        if (use_seed) {
            const auto& target = view.bus.controller.net_id;
            const auto xml = add_seed_plc_configuration(build_master_compile_seed(target), target);
            reference.config.assign(xml.begin(), xml.end());
        } else if (saved_reference) {
            reference = *saved_reference;
            fs::create_directory(directory / "reference");
            write_local_boot_file(directory / "reference/Port_851.app", reference.boot.app);
            write_local_boot_file(directory / "reference/Port_851.crc", reference.boot.crc);
            write_local_boot_file(directory / "reference/CurrentConfig.xml", reference.config);
            write_local_boot_file(directory / "reference/Port_851.autostart", reference.autostart);
        } else {
            const auto transport = connect_boot_transport(view.bus.controller, view.bus.local_net_id);
            transport->require_run();
            reference = backup_boot(*transport, directory / "reference", view.bus.controller.net_id);
        }
        checkpoint();
        if (!reference.autostart.empty()) throw std::runtime_error("Die Bootreferenz hat einen nicht unterstützten Autostart-Marker.");
        if (!use_seed) verify_boot_replacement(reference.boot, reference.boot);
        const bool generated = use_seed || boot_is_seed_application(reference.boot);
        const std::string before(reference.config.begin(), reference.config.end());
        std::vector<Identity> identities;
        for (const auto& terminal : current_bus.configured) identities.push_back(terminal.identity);
        if (state_->catalog.empty() && !identities.empty()) throw std::runtime_error("Für die Hardware-Kompilierung den ESI-Katalog mit --esi angeben.");
        std::vector<NativeProfileOptions> profile_options;
        for (const auto& terminal : current_bus.configured) {
            NativeProfileOptions option;
            option.pdo_assignment = terminal.pdo_assignment;
            option.dc_mode = terminal.dc_mode;
            profile_options.push_back(std::move(option));
        }
        const auto profiles = load_native_profiles(state_->catalog, identities, profile_options);
        const auto canonical_channels = native_profile_channels(profiles);
        if (canonical_channels.size() != view.channels.size()) throw std::runtime_error("Die Kanalauswahl stimmt nicht mit den gewählten ESI-PDOs überein. Erneut scannen beziehungsweise PDO-Auswahl übernehmen.");
        for (const auto& channel : view.channels) {
            const auto found = std::find_if(canonical_channels.begin(), canonical_channels.end(), [&](const Channel& expected) { return expected.id == channel.id; });
            if (found == canonical_channels.end() || found->type != channel.type || found->output != channel.output
                || found->station != channel.station || found->pdo != channel.pdo || found->index != channel.index
                || found->subindex != channel.subindex || found->bit_offset != channel.bit_offset || found->bit_length != channel.bit_length) {
                throw std::runtime_error("Die Kanalbeschreibung stimmt nicht mit dem ESI-Profil überein: " + channel.id);
            }
        }
        const auto topology = compile_native_topology(before, current_bus, profiles);
        auto xml = compile_io_configuration(topology.xml, topology.bus, view.channels, IoImageMode::extended);
        const auto layout = process_image_layout(view.channels);
        save(directory / "PreviousConfig.xml", before);
        save(directory / "CurrentConfig.xml", xml);
        auto compiled_view = view;
        compiled_view.bus = topology.bus;
        compiled_view.standalone = sketch.has_value();
        compiled_view.program_running = false;
        const auto bindings = receiver_bindings(xml);
        for (auto& channel : compiled_view.channels) {
            unsigned station = 0;
            if (channel.station) {
                const auto terminal = std::find_if(topology.bus.configured.begin(), topology.bus.configured.end(),
                    [&](const Terminal& terminal) { return terminal.position == channel.station; });
                if (terminal == topology.bus.configured.end()) throw std::runtime_error("Compiled channel has no scanned terminal");
                station = terminal->station;
            }
            const auto binding = std::find_if(bindings.begin(), bindings.end(), [&](const ReceiverBinding& binding) {
                return binding.station == station && binding.output == channel.output && binding.index == channel.index
                    && binding.subindex == channel.subindex && binding.bit_count == channel.bit_length;
            });
            if (binding == bindings.end()) throw std::runtime_error("Compiled channel has no process image binding");
            channel.receiver_bit = binding->image_bit;
        }
        save(directory / "config.json", export_json(compiled_view, modbus_address, modbus_port));
        save(directory / "cx7000_io.hpp", export_cpp(compiled_view));
        save(directory / "IO.md", export_markdown(compiled_view, modbus_address, modbus_port));
        copy_resources(directory / "sources");
        const auto source = directory / "sources";
        {
            std::scoped_lock lock(state_->mutex);
            state_->progress.message = sketch ? "Eigenes Cortex-M7-C++-Programm kompilieren …"
                                               : "ARM-C++-Programm mit Watchdog kompilieren …";
        }
        BootPair pair;
        std::optional<SketchModuleInfo> module_info;
        {
            const auto compiler = mcu_tool("arm-none-eabi-g++");
            const auto objcopy = mcu_tool("arm-none-eabi-objcopy");
            save(directory / "sketch.cpp", "#include <cx7000/arduino.hpp>\n#include <cx7000/diagnostics.hpp>\n#include \"cx7000_io.hpp\"\nusing namespace cx7000::io;\n#line 1 \"user-sketch.cpp\"\n" + (sketch ? std::string(*sketch) : ""));
            std::vector<std::string> arguments{compiler, "-std=c++20", "-Os", "-I", (source / "include").string(), "-I", directory.string(),
                "-mthumb", "-mcpu=cortex-m7", "-mfloat-abi=hard", "-mfpu=fpv5-d16", "-ffreestanding", "-fpie",
                "-fvisibility=hidden", "-mpic-data-is-text-relative", "-fno-builtin", "-fno-exceptions", "-fno-rtti", "-fno-common",
                "-fno-threadsafe-statics", "-fno-use-cxa-atexit", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                "-nostdlib", "-static", "-no-pie", "-Wl,--build-id=none,--emit-relocs,--target1-abs",
                "-T", (source / "examples/standalone/sketch_module.ld").string(),
                (source / "examples/standalone/sketch_runtime.cpp").string(),
                (source / "examples/standalone/native_services.cpp").string(),
                (source / "examples/standalone/native_retain.cpp").string(),
                (source / "examples/standalone/native_spi.cpp").string(), (directory / "sketch.cpp").string(),
                "-lgcc", "-o", (directory / "sketch.elf").string()};
            const auto includes = mcu_includes(compiler);
            arguments.insert(arguments.end(), includes.begin(), includes.end());
            if (!sketch) arguments.push_back("-DCX7000_RUNTIME_IO_RECEIVER");
            run(arguments, directory / "compiler.log", checkpoint);
            std::vector<std::string> glue_args{compiler, "-mthumb", "-mcpu=cortex-m7", "-mfloat-abi=hard", "-mfpu=fpv5-d16",
                "-nostdlib", "-static", "-no-pie", "-Wl,--build-id=none",
                "-T", (source / "examples/standalone" / (generated ? "seed_plc.ld" : "watchdog-reference.ld")).string(),
                (source / "examples/standalone" / (generated ? "seed_plc.S" : "sketch_trampoline.S")).string(),
                "-o", (directory / "trampoline.elf").string()};
            if (generated) {
                for (auto flag : {"-std=c++20", "-Os", "-ffreestanding", "-fpie", "-fno-builtin", "-fno-exceptions",
                                  "-fno-rtti", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                                  "-fvisibility=hidden", "-mpic-data-is-text-relative"}) glue_args.emplace_back(flag);
                glue_args.insert(glue_args.end(), includes.begin(), includes.end());
                glue_args.push_back((source / "examples/standalone/seed_plc_task.cpp").string());
            }
            run(glue_args, directory / "compiler.log", checkpoint);
            run({objcopy, "-j", ".text", "-O", "binary", (directory / "trampoline.elf").string(),
                (directory / "main.bin").string()}, directory / "compiler.log", checkpoint);
            const auto elf = read_local_boot_file(directory / "sketch.elf");
            ProcessRuntimeOptions options;
            if (inspect_sketch_retain_request(elf).payload_bytes) {
                if (generated) throw std::runtime_error("Native retain is unavailable in generated PLC applications");
                const auto retained = compile_native_retain_config(xml);
                xml = retained.xml;
                options.retain.object_id = retained.object_id;
                save(directory / "CurrentConfig.xml", xml);
            }
            verify_io_configuration_replacement(before, xml);
            const auto module = build_sketch_module(elf, boot_configuration_tag(xml), layout,
                sketch ? ProcessProgramMode::sketch : ProcessProgramMode::receiver, options);
            module_info = inspect_sketch_module(module);
            write_local_boot_file(directory / "module.bin", module);
            const auto glue = read_local_boot_file(directory / "main.bin");
            pair = generated ? build_seed_application(glue, module) : pack_boot_module(reference.boot, glue, module);
        }
        if (!use_seed) verify_boot_replacement(reference.boot, pair);
        write_local_boot_file(directory / "Port_851.app", pair.app);
        write_local_boot_file(directory / "Port_851.crc", pair.crc);
        const auto artifact = artifact_digest(directory, sketch.has_value(), use_seed);
        save(directory / "artifact.sha256", artifact + '\n');
        std::scoped_lock lock(state_->mutex);
        state_->key = fingerprint(view);
        state_->build = directory;
        state_->artifact = artifact;
        state_->deployed_bus = topology.bus;
        if (sketch) state_->sketch_source = *sketch;
        state_->progress = {"ready", "I/O-SPS mit Watchdog kompiliert. Bereit zum Upload.", directory.filename().string(), 0, 0, true, true};
        if (module_info) {
            state_->requires_retain = module_info->retain_bytes != 0;
            state_->progress.kind = sketch ? "sketch" : "io";
            state_->progress.code_bytes = module_info->data_offset - sketch_header_bytes;
            state_->progress.data_bytes = module_info->data_bytes;
            state_->progress.bss_bytes = module_info->bss_bytes;
            state_->progress.module_bytes = module_info->image_bytes;
            state_->progress.message = std::string(sketch ? "Eigener Sketch kompiliert: " : "I/O-SPS kompiliert: ") + std::to_string(state_->progress.code_bytes)
                + " Byte Code, " + std::to_string(state_->progress.data_bytes) + " Byte Daten, "
                + std::to_string(state_->progress.bss_bytes) + " Byte BSS."
                + (state_->requires_retain ? " Native NOVRAM-Zugriffe sind am Gerät noch nicht bestätigt; Upload gesperrt." : " Bereit zum Upload.");
            if (state_->requires_retain) state_->progress.can_upload = false;
        }
        if (offline) {
            state_->progress.can_upload = false;
            state_->progress.message += use_seed ? " Experimenteller eigenständiger Boot-Build für SD."
                : " Offline-Build aus gespeicherter Referenz; vor Web-Upload online scannen und kompilieren.";
        }
    } catch (const std::exception& error) {
        std::scoped_lock lock(state_->mutex);
        state_->progress.phase = "error";
        state_->progress.message = error.what();
        throw;
    }
}

void IoProgram::compile_from_seed(const View& plan, std::optional<std::string_view> source)
{
    if (source && (source->empty() || source->size() > 65536 || source->find('\0') != std::string_view::npos)) {
        throw std::invalid_argument("Sketch-Quelltext muss 1 bis 65536 Bytes ohne Nullzeichen enthalten.");
    }
    compile_program(plan, source, "127.0.0.1", 1502, nullptr, true);
}

void IoProgram::compile_from_reference(const View& plan, const BootSnapshot& reference, std::optional<std::string_view> source,
                                       std::string_view address, unsigned port)
{
    if (source && (source->empty() || source->size() > 65536 || source->find('\0') != std::string_view::npos)) {
        throw std::invalid_argument("Sketch-Quelltext muss 1 bis 65536 Bytes ohne Nullzeichen enthalten.");
    }
    compile_program(plan, source, address, port, &reference);
}

void IoProgram::upload(Gateway& gateway, std::optional<std::string_view> expected_source)
{
    const auto view = gateway.view();
    require_view(view);
    const auto checkpoint = [&] {
        if (state_->stopping.load()) throw std::runtime_error("Server wird beendet. I/O-SPS-Aktion abgebrochen.");
    };
    checkpoint();
    fs::path directory;
    bool custom = false;
    std::optional<bool> previous_custom_running;
    Bus deployed_bus;
    {
        std::scoped_lock lock(state_->mutex);
        if (state_->progress.phase != "ready" || state_->key != fingerprint(view)) {
            throw std::runtime_error("Zuerst die aktuelle I/O-Konfiguration kompilieren.");
        }
        if (state_->requires_retain) throw std::runtime_error("Native NOVRAM-Zugriffe sind am Gerät noch nicht bestätigt; der reguläre Upload bleibt gesperrt.");
        if (state_->offline) throw std::runtime_error("Offline-Build: Vor dem Web-Upload den angeschlossenen Controller online scannen und kompilieren.");
        custom = state_->sketch_source.has_value();
        if (custom && (!expected_source || *expected_source != *state_->sketch_source)) {
            throw std::runtime_error("Sketch-Quelltext wurde geändert. Vor dem Upload erneut kompilieren.");
        }
        directory = state_->build;
        deployed_bus = state_->deployed_bus;
        state_->progress.phase = "uploading";
        state_->progress.message = "Sichern, hochladen und CX7000 neu starten …";
        state_->progress.ebus_report.clear();
    }
    try {
        const detail::DeploymentLock deployment(view.bus.controller.net_id);
        require_inventory(view.bus, inspect_bus(view.bus.controller, view.bus.local_net_id));
        checkpoint();
        if (artifact_digest(directory, custom) != state_->artifact) throw std::runtime_error("Das Kompilat wurde nach dem Build verändert. Erneut kompilieren.");
        const auto expected = read_local_boot_pair(directory / "reference");
        const bool previous_custom = boot_has_sketch_module(expected);
        try {
            const auto bytes = read_local_boot_file(directory / "PreviousConfig.xml");
            const auto tag = boot_configuration_tag({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
            OutputReceiver previous(view.bus.controller, view.bus.local_net_id, tag, true);
            const auto status = previous.status();
            if (status.kind == ProgramKind::sketch) previous_custom_running = status.running;
        } catch (const std::exception&) {
            // A supported native reference may predate the I/O/custom signature.
            // Its full application, CRC and configuration are checked below.
            if (previous_custom || view.standalone) throw;
        }
        bool installed = false;
        const auto publish_bus = [&](const std::string& report) {
            std::scoped_lock lock(state_->mutex);
            state_->progress.ebus_report = report;
        };
        try {
            {
                const auto transport = connect_boot_transport(view.bus.controller, view.bus.local_net_id);
                install_io_boot(*transport, directory, directory / "before-upload", view.bus.controller.net_id, checkpoint, &expected.app);
            }
            installed = true;
            checkpoint();
            const auto bytes = read_local_boot_file(directory / "CurrentConfig.xml");
            const std::string xml(bytes.begin(), bytes.end());
            if (custom) {
                verify_sketch(view, boot_configuration_tag(xml), checkpoint);
                const auto module = inspect_sketch_module(read_local_boot_file(directory / "module.bin"));
                if (module.retain_bytes) {
                    OutputReceiver monitor(view.bus.controller, view.bus.local_net_id, boot_configuration_tag(xml), true);
                    const auto snapshot = monitor.retain_snapshot();
                    if (snapshot.metadata.object_id != module.retain.object_id
                        || snapshot.metadata.owner_id != module.retain.owner_id
                        || snapshot.metadata.payload_bytes != module.retain_bytes
                        || snapshot.metadata.reservation_offset != module.retain.offset
                        || snapshot.metadata.reservation_bytes != module.retain.bytes) {
                        throw std::runtime_error("Native retain reservation differs from compiled program");
                    }
                    durable_backup(directory / "retain-before.bin", snapshot.bytes);
                    const auto metadata = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(&snapshot.metadata), sizeof(snapshot.metadata));
                    durable_backup(directory / "retain-before-metadata.bin", metadata);
                    if (snapshot.metadata.state == ProcessRetainState::awaiting_authorization) monitor.authorize_retain(snapshot);
                    else if (snapshot.metadata.state != ProcessRetainState::ready || snapshot.metadata.native_error) {
                        throw std::runtime_error("Native retain storage is unavailable; error " + std::to_string(snapshot.metadata.native_error));
                    }
                }
            }
            else zero_receiver(view, boot_configuration_tag(xml));
            {
                std::scoped_lock lock(state_->mutex);
                state_->progress.message = "E-Bus prüfen und auf OP warten …";
            }
            operational_bus(deployed_bus, checkpoint, publish_bus);
            gateway.preview(deployed_bus, view.channels);
            if (custom) gateway.set_program_running(true);
            checkpoint();
        } catch (const std::exception& error) {
            const std::string failure = error.what();
            if (installed) {
                try {
                    if (status(view).ebus_report.empty()) publish_bus(al_report(deployed_bus, read_bus_al_status(deployed_bus)));
                    save(directory / "ebus-before-rollback.txt", status(view).ebus_report);
                } catch (const std::exception&) {
                    // Keep the report in the UI even if it cannot be saved. Rollback takes priority.
                }
            }
            try {
                if (installed) {
                    const auto transport = connect_boot_transport(view.bus.controller, view.bus.local_net_id);
                    restore_io_boot(*transport, directory / "before-upload", directory / "before-rollback", view.bus.controller.net_id);
                }
            } catch (const std::exception& rollback) {
                throw std::runtime_error(failure + ". ROLLBACK INCOMPLETE: " + rollback.what()
                    + ". Sicherung: " + (directory / "before-upload").string());
            }
            try {
                if (previous_custom_running) {
                    const auto transport = connect_boot_transport(view.bus.controller, view.bus.local_net_id);
                    transport->require_run();
                    const BootPair restored{transport->read(boot_app), transport->read(boot_crc)};
                    if (restored.app != expected.app
                        || transport->read(boot_config) != read_local_boot_file(directory / "PreviousConfig.xml")
                        || !transport->read(boot_autostart).empty()) {
                        throw std::runtime_error("Vorheriger Sketch ist nach dem Uploadfehler nicht vollständig wiederhergestellt.");
                    }
                    verify_boot_replacement(restored, expected);
                    gateway.preview(view.bus, view.channels);
                    gateway.set_program_running(*previous_custom_running);
                }
                else gateway.preview(view.bus, view.channels);
            } catch (const std::exception& rollback) {
                throw std::runtime_error(failure + ". ROLLBACK INCOMPLETE: " + rollback.what()
                    + ". Sicherung: " + (directory / "before-upload").string());
            }
            throw std::runtime_error(failure + ". Vorheriger Stand wiederhergestellt. Sicherung: " + (directory / "before-upload").string());
        }
        std::scoped_lock lock(state_->mutex);
        state_->key = fingerprint(gateway.view());
        state_->progress.phase = "uploaded";
        state_->progress.message = custom
            ? "Sketch hochgeladen: läuft eigenständig auf dem CX7000. PLC RUN, E-Bus OP und Zykluszähler bestätigt."
            : "I/O-SPS hochgeladen, PLC RUN, E-Bus OP und Ausgangsbild mit Nullwerten bestätigt. Mit Activate den I/O-Betrieb starten.";
    } catch (const std::exception& error) {
        std::scoped_lock lock(state_->mutex);
        state_->progress.phase = "error";
        state_->progress.message = error.what();
        throw;
    }
}

void IoProgram::invalidate()
{
    std::scoped_lock lock(state_->mutex);
    if (state_->progress.phase == "compiling" || state_->progress.phase == "uploading") throw std::runtime_error("Eine I/O-SPS-Aktion läuft bereits.");
    if (state_->build.empty()) return;
    state_->key.clear();
    state_->build.clear();
    state_->artifact.clear();
    state_->progress = {"stale", "Der Modbus-Endpunkt wurde geändert. I/O-SPS erneut kompilieren.", "", 0, 0, true, false};
}

void IoProgram::request_stop() { state_->stopping.store(true); }
}
