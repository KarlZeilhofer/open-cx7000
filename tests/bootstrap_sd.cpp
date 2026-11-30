#include "cx7000/bootstrap_sd.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using namespace cx7000;
constexpr std::string_view boot_dir = "TwinCAT/3.1/Boot";

const BootBytes factory_config{'<', 'f', '/', '>'};

void check(bool result, std::string_view message)
{
    if (!result) throw std::runtime_error(std::string(message));
}

template<class Operation>
void rejects(Operation operation, std::string_view error_text)
{
    try {
        operation();
    } catch (const std::exception& error) {
        if (std::string_view(error.what()).find(error_text) != std::string_view::npos) return;
        throw;
    }
    throw std::runtime_error("Expected refusal: " + std::string(error_text));
}

struct TemporaryDirectory {
    fs::path path;
    TemporaryDirectory()
    {
        auto pattern = (fs::temp_directory_path() / "cx7000-bootstrap-test-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("Cannot create SD test directory");
        path = pattern;
    }
    ~TemporaryDirectory() { std::error_code ignored; fs::remove_all(path, ignored); }
};

void make_card(const fs::path& path, bool with_factory_config = true)
{
    fs::create_directories(path / boot_dir / "Plc");
    fs::create_directories(path / "etc");
    fs::create_directories(path / "bin");
    write_local_boot_file(path / "etc/Boot.conf", {factory_config});
    write_local_boot_file(path / "CX7000Loader.bin", {factory_config});
    write_local_boot_file(path / "bin/TcOsSys.dll", {factory_config});
    if (with_factory_config) write_local_boot_file(path / boot_dir / "CurrentConfig.xml", factory_config);
}

void guards(const fs::path& base)
{
    const auto card = base / "guard-card";
    make_card(card, false);
    const auto app = card / boot_dir / "Plc/Port_851.app";
    const auto marker = card / boot_dir / "Plc/Port_851.autostart";
    const auto config = card / boot_dir / "CurrentConfig.xml";
    check(!bootstrap_sd_configuration(card), "A missing configuration must remain distinguishable");
    write_local_boot_file(config, {});
    check(bootstrap_sd_configuration(card) == BootBytes{}, "An empty configuration must remain distinguishable");
    write_local_boot_file(config, factory_config);
    check(bootstrap_sd_configuration(card / ".") == factory_config, "Factory configuration changed");

    write_local_boot_file(app, {});
    rejects([&] { bootstrap_sd_configuration(card); }, "incomplete Port_851 boot pair");
    fs::remove(app);
    fs::create_symlink(base / "nowhere", app);
    rejects([&] { bootstrap_sd_configuration(card); }, "regular boot file");
    fs::remove(app);
    write_local_boot_file(marker, factory_config);
    rejects([&] { bootstrap_sd_configuration(card); }, "absent or empty Port_851.autostart");
    write_local_boot_file(marker, {});
    check(bootstrap_sd_configuration(card) == factory_config, "Empty autostart should be accepted");
    const auto backup = base / "guard-backup";
    const std::optional<BootBytes> changed = BootBytes{};
    rejects([&] { install_bootstrap_sd(card, {}, backup, &changed); }, "CurrentConfig.xml changed");
    rejects([&] { install_bootstrap_sd(card, {}, backup); }, "requires CurrentConfig.xml");
    check(!fs::exists(backup), "Invalid install left a backup behind");
    fs::rename(card / "bin", card / "bin-old");
    fs::create_directory_symlink(card / "bin-old", card / "bin");
    rejects([&] { bootstrap_sd_configuration(card); }, "without symlinks");
    fs::remove(card / "bin");
    fs::rename(card / "bin-old", card / "bin");
    fs::remove(card / "CX7000Loader.bin");
    rejects([&] { bootstrap_sd_configuration(card); }, "Expected CX7000 SD marker");
}

void scan_seed_roundtrip(const fs::path& base)
{
    const auto card = base / "scan-card";
    const auto backup = base / "scan-backup";
    const auto app = card / boot_dir / "Plc/Port_851.app";
    const auto crc = card / boot_dir / "Plc/Port_851.crc";
    const auto marker = card / boot_dir / "Plc/Port_851.autostart";
    const auto config = card / boot_dir / "CurrentConfig.xml";
    constexpr std::string_view scan_only = "Generated I/O-only project for regression test";
    make_card(card);
    check(!fs::exists(backup), "Expected new backup path");
    rejects([&] { install_master_seed_sd(card, scan_only, backup, false); }, "use --replace-project");
    write_local_boot_file(app, BootBytes{1});
    write_local_boot_file(crc, BootBytes{2});
    write_local_boot_file(marker, {});
    rejects([&] { install_master_seed_sd(card, scan_only, backup, false); }, "Port_851 boot pair");
    check(!fs::exists(backup), "A refused replacement created a backup");

    install_master_seed_sd(card, scan_only, backup, true);
    check(!fs::exists(app) && !fs::exists(crc) && !fs::exists(marker),
          "The scan-only project contains an old PLC boot file");
    check(bootstrap_sd_configuration(card) == BootBytes(scan_only.begin(), scan_only.end()),
          "The scan-only config differs after installation");
    restore_bootstrap_sd(card, backup);
    check(read_local_boot_file(app) == BootBytes{1} && read_local_boot_file(crc) == BootBytes{2}
          && read_local_boot_file(marker).empty() && read_local_boot_file(config) == factory_config,
          "Rollback did not restore the previous PLC and configuration");
}

// Full file exchanges use an optional real local package. No vendor boot data
// is checked into this repository just to exercise the transaction.
void fixture_roundtrip(const fs::path& base, const fs::path& package)
{
    const BootSnapshot candidate{read_local_boot_pair(package), read_local_boot_file(package / "CurrentConfig.xml"), {}};
    const auto card = base / "fixture-card";
    const auto backup = base / "fixture-backup";
    const auto app = card / boot_dir / "Plc/Port_851.app";
    const auto crc = card / boot_dir / "Plc/Port_851.crc";
    const auto marker = card / boot_dir / "Plc/Port_851.autostart";
    const auto config = card / boot_dir / "CurrentConfig.xml";
    make_card(card);
    const auto before = bootstrap_sd_configuration(card);

    const auto cancelled = base / "cancelled-backup";
    rejects([&] {
        install_bootstrap_sd(card, candidate, cancelled, &before, [&] {
            if (fs::exists(app)) throw std::runtime_error("Test interrupted after APP exchange");
        });
    }, "Previous SD boot files restored");
    check(bootstrap_sd_configuration(card) == factory_config && !fs::exists(marker),
          "Cancellation changed the original SD boot state");
    check(fs::exists(cancelled / "manifest.txt"), "Cancellation lost the durable backup");

    write_local_boot_file(app, candidate.boot.app);
    write_local_boot_file(crc, candidate.boot.crc);
    restore_bootstrap_sd(card, cancelled);
    check(bootstrap_sd_configuration(card) == factory_config && !fs::exists(marker),
          "Restore did not recover an interrupted first installation");
    restore_bootstrap_sd(card, cancelled);

    write_local_boot_file(marker, {});
    install_bootstrap_sd(card, candidate, backup, &before);
    check(read_local_boot_file(app) == candidate.boot.app && read_local_boot_file(crc) == candidate.boot.crc
          && read_local_boot_file(config) == candidate.config, "The installed pair and configuration differ");
    check(read_local_boot_file(marker).empty(), "Installation did not preserve a zero-byte marker");

    const auto other = base / "other-card";
    fs::copy(card, other, fs::copy_options::recursive);
    write_local_boot_file(other / "etc/Boot.conf", BootBytes{1});
    rejects([&] { restore_bootstrap_sd(other, backup); }, "belongs to a different card");

    write_local_boot_file(config, {});
    rejects([&] { restore_bootstrap_sd(card, backup); }, "differs from the expected state");
    write_local_boot_file(config, candidate.config);
    auto normalized = candidate.boot.crc;
    if (normalized.size() == 28) normalized.resize(20);
    write_local_boot_file(crc, normalized);
    restore_bootstrap_sd(card, backup);
    check(bootstrap_sd_configuration(card) == factory_config && read_local_boot_file(marker).empty(),
          "Restore did not recover configuration and original empty marker");

    fs::remove(config);
    fs::remove(marker);
    const auto absent = bootstrap_sd_configuration(card);
    const auto absent_backup = base / "absent-backup";
    install_bootstrap_sd(card, candidate, absent_backup, &absent);
    restore_bootstrap_sd(card, absent_backup);
    check(!bootstrap_sd_configuration(card) && !fs::exists(marker), "Restore did not recover originally absent files");
}
}

int main(int argc, char** argv)
{
    try {
        const TemporaryDirectory root;
        guards(root.path);
        scan_seed_roundtrip(root.path);
        if (argc == 2) fixture_roundtrip(root.path, argv[1]);
        else if (argc != 1) throw std::runtime_error("Usage: cx7000_bootstrap_sd_test [local compiled package]");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
