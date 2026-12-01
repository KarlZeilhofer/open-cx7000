#include "cx7000/boot_deploy.hpp"
#include "cx7000/boot_seed_app.hpp"
#include "cx7000/boot_seed_config.hpp"
#include "cx7000/bootstrap_ads.hpp"
#include "cx7000/bootstrap_config.hpp"
#include "cx7000/io_compiler.hpp"
#include "boot_transaction.hpp"

#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <random>
#include <stdexcept>
#include <system_error>
#include <sys/stat.h>
#include <unistd.h>

namespace cx7000 {
namespace fs = std::filesystem;
namespace {
std::string transaction_id()
{
    std::random_device random;
    std::string id;
    constexpr std::string_view digits = "0123456789abcdef";
    for (unsigned i = 0; i < 16; ++i) {
        const auto byte = random() & 255;
        id += digits[byte >> 4];
        id += digits[byte & 15];
    }
    return id;
}

void require_equal(const BootSnapshot& actual, const BootSnapshot& expected)
{
    const auto file = [&](std::string_view name, const BootBytes& got, const BootBytes& wanted) {
        if (got == wanted) return;
        const auto difference = std::mismatch(got.begin(), got.end(), wanted.begin(), wanted.end());
        throw std::runtime_error("Controller boot files changed or failed byte-for-byte verification: " + std::string(name)
            + " (expected " + std::to_string(wanted.size()) + " bytes, received " + std::to_string(got.size())
            + "; first difference at " + std::to_string(difference.first - got.begin()) + ")");
    };
    file("Port_851.app", actual.boot.app, expected.boot.app);
    file("Port_851.crc", actual.boot.crc, expected.boot.crc);
    file("CurrentConfig.xml", actual.config, expected.config);
    file("Port_851.autostart", actual.autostart, expected.autostart);
}

bool require_started_snapshot(const BootSnapshot& actual, const BootSnapshot& expected)
{
    // The CX7000 rewrites a valid 28-byte companion to its 20-byte form on
    // startup. Only its optional, fixed metadata record may disappear. The
    // checksum itself and every application/configuration byte remain exact.
    constexpr std::array<std::uint8_t, 8> suffix{0xb2, 0x1a, 0x84, 0, 1, 0, 0, 0};
    if (actual.boot.crc.size() == 20 && expected.boot.crc.size() == 28 &&
        std::equal(suffix.begin(), suffix.end(), expected.boot.crc.begin() + 20)) {
        auto normalized = expected;
        normalized.boot.crc.resize(20);
        require_equal(actual, normalized);
        return true;
    }
    require_equal(actual, expected);
    return false;
}

void sync_file(const fs::path& path, std::span<const std::uint8_t> bytes)
{
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "Cannot create " + path.string());
    try {
        while (!bytes.empty()) {
            const auto written = ::write(fd, bytes.data(), bytes.size());
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) throw std::system_error(written ? errno : EIO, std::generic_category(), "Cannot save " + path.string());
            bytes = bytes.subspan(written);
        }
        if (::fsync(fd)) throw std::system_error(errno, std::generic_category(), "Cannot sync " + path.string());
    } catch (...) {
        ::close(fd);
        throw;
    }
    if (::close(fd)) throw std::system_error(errno, std::generic_category(), "Cannot close " + path.string());
}

void sync_directory(const fs::path& directory)
{
    const int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "Cannot open backup directory");
    const int result = ::fsync(fd);
    const int error = errno;
    ::close(fd);
    if (result) throw std::system_error(error, std::generic_category(), "Cannot sync backup directory");
}

void save_snapshot(const BootSnapshot& snapshot, const fs::path& directory, const std::string& net_id)
{
    if (::mkdir(directory.c_str(), 0700)) {
        throw std::system_error(errno, std::generic_category(), "Select a new backup directory: " + directory.string());
    }
    sync_file(directory / "Port_851.app", snapshot.boot.app);
    sync_file(directory / "Port_851.crc", snapshot.boot.crc);
    sync_file(directory / "CurrentConfig.xml", snapshot.config);
    sync_file(directory / "Port_851.autostart", snapshot.autostart);
    // Written last: a partial backup cannot be mistaken for a completed one.
    const auto identity = net_id + '\n';
    sync_file(directory / "controller-ams.txt", {reinterpret_cast<const std::uint8_t*>(identity.data()), identity.size()});
    sync_directory(directory);
    sync_directory(directory.parent_path().empty() ? fs::path(".") : directory.parent_path());
}

BootSnapshot load_snapshot(const fs::path& directory)
{
    return {read_local_boot_pair(directory), read_local_boot_file(directory / "CurrentConfig.xml"),
            read_local_boot_file(directory / "Port_851.autostart")};
}

std::string_view as_text(const BootBytes& bytes)
{
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

enum class ConfigurationPolicy { unchanged, io_mappings };

void deploy(BootTransport& transport, const BootSnapshot& candidate, const fs::path& backup,
            const std::string& net_id, BootCheckpoint checkpoint,
            ConfigurationPolicy policy = ConfigurationPolicy::unchanged,
            const BootBytes* previous_config = nullptr,
            const BootBytes* expected_application = nullptr)
{
    if (checkpoint) checkpoint();
    transport.require_run();
    const auto current = detail::read_boot_snapshot(transport);
    if (!current.autostart.empty() || !candidate.autostart.empty()) {
        throw std::runtime_error("Only the supported empty Port_851.autostart marker is accepted");
    }
    if (previous_config && current.config != *previous_config) {
        throw std::runtime_error("Controller CurrentConfig.xml changed after compilation; scan and compile again");
    }
    if (expected_application && current.boot.app != *expected_application) {
        throw std::runtime_error("Controller application changed after compilation; scan and compile again");
    }
    if (policy == ConfigurationPolicy::io_mappings) {
        verify_io_configuration_replacement(as_text(current.config), as_text(candidate.config));
    } else if (current.config != candidate.config) {
        throw std::runtime_error("Package CurrentConfig.xml does not match the controller; hardware configuration changes are not supported yet");
    }
    verify_boot_replacement(current.boot, candidate.boot);
    require_equal(detail::read_boot_snapshot(transport), current);
    save_snapshot(current, backup, net_id);
    const std::string prefix = std::string(boot_root) + "OpenCX-" + transaction_id();
    const auto recovery = prefix + '\n';
    sync_file(backup / "staging-prefix.txt", {reinterpret_cast<const std::uint8_t*>(recovery.data()), recovery.size()});
    sync_directory(backup);
    try {
        detail::replace_boot(transport, current, candidate, checkpoint, prefix);
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string(error.what()) + ". Local backup: " + backup.string());
    }
}
}

BootSnapshot detail::read_boot_snapshot(BootTransport& transport)
{
    return {{transport.read(boot_app), transport.read(boot_crc)},
            transport.read(boot_config), transport.read(boot_autostart)};
}

void detail::replace_boot(BootTransport& transport, const BootSnapshot& current,
                          const BootSnapshot& candidate, BootCheckpoint checkpoint,
                          const std::string& staging_prefix)
{
    const std::string prefix = staging_prefix.empty() ? std::string(boot_root) + "OpenCX-" + transaction_id() : staging_prefix;
    std::vector<std::string> stages{prefix + "-old-app.tmp", prefix + "-old-crc.tmp",
                                   prefix + "-new-app.tmp", prefix + "-new-crc.tmp"};
    const bool changing_config = current.config != candidate.config;
    if (changing_config) {
        stages.push_back(prefix + "-old-config.tmp");
        stages.push_back(prefix + "-new-config.tmp");
    }
    const auto cleanup = [&] {
        for (const auto& path : stages) {
            try { transport.remove(path); } catch (...) { /* Retained staging files are harmless. */ }
        }
    };
    const auto put = [&](const std::string& path, const BootBytes& bytes) {
        if (checkpoint) checkpoint();
        transport.write(path, bytes);
        if (transport.read(path) != bytes) throw std::runtime_error("SD staging file failed readback: " + path);
    };
    bool exchanging = false;
    std::string_view phase = "SD staging";
    try {
        put(stages[0], current.boot.app);
        put(stages[1], current.boot.crc);
        put(stages[2], candidate.boot.app);
        put(stages[3], candidate.boot.crc);
        if (changing_config) {
            put(stages[4], current.config);
            put(stages[5], candidate.config);
        }
        transport.require_run();
        require_equal(read_boot_snapshot(transport), current);
        if (checkpoint) checkpoint();
        // Set before the call: a lost response can hide a completed rename.
        exchanging = true;
        phase = "Boot pair exchange";
        transport.rename(stages[2], boot_app);
        if (checkpoint) checkpoint();
        transport.rename(stages[3], boot_crc);
        if (changing_config) {
            if (checkpoint) checkpoint();
            transport.rename(stages[5], boot_config);
        }
        require_equal(read_boot_snapshot(transport), candidate);
        if (checkpoint) checkpoint();
        phase = "Controller restart";
        transport.restart_and_wait_run();
        phase = "Boot files after restart";
        require_started_snapshot(read_boot_snapshot(transport), candidate);
        if (checkpoint) checkpoint();
    } catch (const std::exception& failure) {
        const std::string reason = std::string(phase) + ": " + failure.what();
        if (!exchanging) {
            cleanup();
            throw std::runtime_error(reason + ". Active boot pair was not exchanged");
        }
        // Attempt both restorations even if one reports an error. Readback is
        // authoritative when a rename succeeded but its response was lost.
        try { transport.rename(stages[0], boot_app); } catch (...) {}
        try { transport.rename(stages[1], boot_crc); } catch (...) {}
        if (changing_config) {
            try { transport.rename(stages[4], boot_config); } catch (...) {}
        }
        bool normalized_crc = false;
        try {
            require_equal(read_boot_snapshot(transport), current);
            transport.restart_and_wait_run();
            normalized_crc = require_started_snapshot(read_boot_snapshot(transport), current);
        } catch (const std::exception& rollback) {
            throw std::runtime_error(reason + ". ROLLBACK INCOMPLETE: " + rollback.what()
                + ". Preserve the SD staging files at " + prefix);
        }
        cleanup();
        if (normalized_crc) {
            throw std::runtime_error(reason + ". Previous application restored byte for byte; CRC normalized to 20 bytes; PLC is in RUN");
        }
        throw std::runtime_error(reason + ". Previous boot pair restored byte for byte; PLC is in RUN");
    }
    cleanup();
}

BootSnapshot backup_boot(BootTransport& transport, const fs::path& directory, const std::string& net_id)
{
    const auto snapshot = detail::read_boot_snapshot(transport);
    require_equal(detail::read_boot_snapshot(transport), snapshot);
    save_snapshot(snapshot, directory, net_id);
    return snapshot;
}

void install_boot(BootTransport& transport, const fs::path& package, const fs::path& backup,
                  const std::string& net_id, BootCheckpoint checkpoint)
{
    const BootSnapshot candidate{read_local_boot_pair(package), read_local_boot_file(package / "CurrentConfig.xml"), {}};
    if (boot_requires_native_retain(candidate.boot)) {
        throw std::runtime_error("Native NOVRAM persistence is unverified; installing a retain program is disabled");
    }
    deploy(transport, candidate, backup, net_id, checkpoint);
}

void restore_boot(BootTransport& transport, const fs::path& saved, const fs::path& backup,
                  const std::string& net_id, BootCheckpoint checkpoint)
{
    const auto identity = read_local_boot_file(saved / "controller-ams.txt");
    if (std::string(identity.begin(), identity.end()) != net_id + '\n') {
        throw std::runtime_error("Backup belongs to a different controller AMS Net ID or is incomplete");
    }
    deploy(transport, load_snapshot(saved), backup, net_id, checkpoint);
}

void install_io_boot(BootTransport& transport, const fs::path& package, const fs::path& backup,
                     const std::string& net_id, BootCheckpoint checkpoint,
                     const BootBytes* expected_application)
{
    const BootSnapshot candidate{read_local_boot_pair(package), read_local_boot_file(package / "CurrentConfig.xml"), {}};
    if (boot_requires_native_retain(candidate.boot)) {
        throw std::runtime_error("Native NOVRAM persistence is unverified; installing a retain program is disabled");
    }
    const auto previous = read_local_boot_file(package / "PreviousConfig.xml");
    deploy(transport, candidate, backup, net_id, checkpoint, ConfigurationPolicy::io_mappings,
           &previous, expected_application);
}

void restore_io_boot(BootTransport& transport, const fs::path& saved, const fs::path& backup,
                     const std::string& net_id, BootCheckpoint checkpoint)
{
    const auto identity = read_local_boot_file(saved / "controller-ams.txt");
    if (std::string(identity.begin(), identity.end()) != net_id + '\n') {
        throw std::runtime_error("Backup belongs to a different controller AMS Net ID or is incomplete");
    }
    deploy(transport, load_snapshot(saved), backup, net_id, checkpoint, ConfigurationPolicy::io_mappings);
}

namespace {
enum BootFile { application, checksum, start_marker, configuration, boot_file_count };
using OptionalBootFiles = std::array<std::optional<BootBytes>, boot_file_count>;
using StagePaths = std::array<std::string, boot_file_count>;
const std::array<std::string, boot_file_count> boot_paths{boot_app, boot_crc, boot_autostart, boot_config};
constexpr std::array<const char*, boot_file_count> file_names{
    "Port_851.app", "Port_851.crc", "Port_851.autostart", "CurrentConfig.xml"
};

OptionalBootFiles read_boot_files(BootTransport& transport)
{
    OptionalBootFiles files;
    for (unsigned i = 0; i < files.size(); ++i) files[i] = transport.read_if_exists(boot_paths[i]);
    return files;
}

bool matches_file(unsigned index, const std::optional<BootBytes>& actual, const std::optional<BootBytes>& expected,
                  bool after_restart = false)
{
    if (actual == expected) return true;
    constexpr std::array<std::uint8_t, 8> crc_suffix{0xb2, 0x1a, 0x84, 0, 1, 0, 0, 0};
    return index == checksum && after_restart && actual && expected && actual->size() == 20 && expected->size() == 28
        && std::equal(actual->begin(), actual->end(), expected->begin())
        && std::equal(crc_suffix.begin(), crc_suffix.end(), expected->begin() + 20);
}

void check_boot_files(BootTransport& transport, const OptionalBootFiles& expected, bool after_restart = false)
{
    const auto actual = read_boot_files(transport);
    for (unsigned i = 0; i < actual.size(); ++i) {
        if (!matches_file(i, actual[i], expected[i], after_restart)) {
            throw std::runtime_error(std::string("Controller boot file differs from the expected state: ") + file_names[i]);
        }
    }
}

std::string fingerprint_file(const std::optional<BootBytes>& bytes)
{
    if (!bytes) return "absent";
    std::array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
    SHA256(bytes->data(), bytes->size(), hash.data());
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    for (auto byte : hash) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

std::string bootstrap_manifest(std::string_view target, const OptionalBootFiles& original,
                               const OptionalBootFiles& installed)
{
    std::string manifest = "open-cx7000-ads-bootstrap-v1\n" + std::string(target) + '\n';
    for (const auto* snapshot : {&original, &installed}) {
        for (unsigned i = 0; i < snapshot->size(); ++i) {
            manifest += std::string(file_names[i]) + ' ' + fingerprint_file((*snapshot)[i]) + '\n';
        }
    }
    return manifest;
}

void new_backup_directory(const fs::path& directory)
{
    if (::mkdir(directory.c_str(), 0700)) {
        throw std::system_error(errno, std::generic_category(), "Select a new backup directory: " + directory.string());
    }
}

void save_bootstrap_backup(const fs::path& directory, const OptionalBootFiles& original,
                           const OptionalBootFiles& installed, std::string_view target)
{
    new_backup_directory(directory);
    const auto save = [&](const char* name, const OptionalBootFiles& files) {
        const auto subdir = directory / name;
        new_backup_directory(subdir);
        for (unsigned i = 0; i < files.size(); ++i) {
            if (files[i]) sync_file(subdir / file_names[i], *files[i]);
        }
        sync_directory(subdir);
    };
    save("original", original);
    save("installed", installed);
    const auto manifest = bootstrap_manifest(target, original, installed);
    sync_file(directory / "manifest.txt", {reinterpret_cast<const std::uint8_t*>(manifest.data()), manifest.size()});
    sync_directory(directory);
    sync_directory(directory.parent_path().empty() ? fs::path(".") : directory.parent_path());
}

OptionalBootFiles load_bootstrap_files(const fs::path& directory)
{
    if (!fs::is_directory(fs::symlink_status(directory))) {
        throw std::runtime_error("Missing or invalid bootstrap backup directory: " + directory.string());
    }
    OptionalBootFiles files;
    for (unsigned i = 0; i < files.size(); ++i) {
        const auto path = directory / file_names[i];
        const auto kind = fs::symlink_status(path);
        if (kind.type() == fs::file_type::not_found) continue;
        if (!fs::is_regular_file(kind)) throw std::runtime_error("Invalid bootstrap backup file: " + path.string());
        files[i] = read_local_boot_file(path);
    }
    return files;
}

enum class BootstrapStartup { system, ethercat, plc };

void exchange_bootstrap_files(BootTransport& transport, const OptionalBootFiles& before, const OptionalBootFiles& after,
                              const fs::path& local_backup, BootstrapStartup startup, const BootCheckpoint& checkpoint)
{
    if (before == after) {
        if (startup == BootstrapStartup::ethercat) transport.restart_and_wait_ethercat();
        return;
    }
    const auto token = "OpenCX-Commission-" + transaction_id();
    std::vector<std::string> staging_files;
    StagePaths proposed, original;
    const auto cleanup = [&] {
        for (const auto& path : staging_files) {
            try { transport.remove(path); } catch (const std::exception&) {}
        }
    };
    const auto stage = [&](unsigned index, const BootBytes& bytes, const char* suffix) {
        if (checkpoint) checkpoint();
        const auto dir = index == configuration ? std::string(boot_root) : std::string(boot_root) + "Plc\\";
        const auto path = dir + token + suffix + std::to_string(index) + ".tmp";
        staging_files.push_back(path);
        transport.write(path, bytes);
        if (transport.read(path) != bytes) throw std::runtime_error("Boot staging readback failed: " + path);
        return path;
    };
    const auto replace = [&](unsigned index, const StagePaths& paths) {
        if (!paths[index].empty()) transport.rename(paths[index], boot_paths[index]);
        else if (transport.read_if_exists(boot_paths[index])) transport.remove(boot_paths[index]);
    };

    bool exchanging = false;
    std::string_view phase = "ADS boot file staging";
    try {
        for (unsigned i = 0; i < before.size(); ++i) {
            if (before[i] == after[i]) continue;
            if (before[i]) original[i] = stage(i, *before[i], "-old-");
            if (after[i]) proposed[i] = stage(i, *after[i], "-new-");
        }
        check_boot_files(transport, before);
        phase = "ADS boot file exchange";
        for (unsigned i = 0; i < before.size(); ++i) {
            if (before[i] == after[i]) continue;
            if (checkpoint) checkpoint();
            // A rename or deletion may finish even if its response is lost.
            exchanging = true;
            replace(i, proposed);
        }
        check_boot_files(transport, after);
        if (checkpoint) checkpoint();
        phase = "Controller restart";
        switch (startup) {
        case BootstrapStartup::system: transport.restart_and_wait_system(); break;
        case BootstrapStartup::ethercat: transport.restart_and_wait_ethercat(); break;
        case BootstrapStartup::plc: transport.restart_and_wait_run(); break;
        }
        check_boot_files(transport, after, true);
        if (checkpoint) checkpoint();
    } catch (const std::exception& failure) {
        const std::string reason = std::string(phase) + ": " + failure.what() + ". Backup: " + local_backup.string();
        if (!exchanging) {
            cleanup();
            throw std::runtime_error(reason + ". Active boot files were not exchanged");
        }
        for (unsigned i = 0; i < before.size(); ++i) {
            if (before[i] == after[i]) continue;
            try { replace(i, original); } catch (const std::exception&) {}
        }
        try {
            check_boot_files(transport, before);
            transport.restart_and_wait_system();
            check_boot_files(transport, before, true);
        } catch (const std::exception& recovery) {
            throw std::runtime_error(reason + ". ROLLBACK INCOMPLETE: " + recovery.what()
                                     + ". Staging file names start with " + token);
        }
        cleanup();
        throw std::runtime_error(reason + ". Previous controller boot files restored");
    }
    cleanup();
}
}

void install_master_seed_ads(BootTransport& transport, std::string_view target_ams, const fs::path& backup,
                             bool replace_project, BootCheckpoint checkpoint)
{
    const auto xml = build_master_seed_config(target_ams);
    if (checkpoint) checkpoint();
    const auto original = read_boot_files(transport);
    if (!replace_project && (original[application] || original[checksum]
        || (original[start_marker] && !original[start_marker]->empty())
        || (original[configuration] && !is_factory_boot_configuration(as_text(*original[configuration]))))) {
        throw std::runtime_error("The controller already contains a TwinCAT project; use --replace-project to replace it with a backup");
    }
    OptionalBootFiles installed;
    installed[configuration] = BootBytes(xml.begin(), xml.end());
    check_boot_files(transport, original);
    save_bootstrap_backup(backup, original, installed, target_ams);
    exchange_bootstrap_files(transport, original, installed, backup, BootstrapStartup::ethercat, checkpoint);
}

void install_generated_boot_ads(BootTransport& transport, std::string_view target_ams, const BootSnapshot& candidate,
                                 const fs::path& backup, BootCheckpoint checkpoint)
{
    if (candidate.config.empty() || !candidate.autostart.empty() || !boot_is_seed_application(candidate.boot)
        || !boot_has_sketch_module(candidate.boot) || boot_requires_native_retain(candidate.boot)) {
        throw std::invalid_argument("Expected a complete generated Open CX7000 boot project");
    }
    const auto master = build_master_seed_config(target_ams);
    const OptionalBootFiles original{std::nullopt, std::nullopt, std::nullopt, BootBytes(master.begin(), master.end())};
    const OptionalBootFiles installed{candidate.boot.app, candidate.boot.crc, candidate.autostart, candidate.config};
    if (checkpoint) checkpoint();
    check_boot_files(transport, original);
    save_bootstrap_backup(backup, original, installed, target_ams);
    exchange_bootstrap_files(transport, original, installed, backup, BootstrapStartup::plc, checkpoint);
}

void restore_bootstrap_ads(BootTransport& transport, std::string_view target_ams, const fs::path& backup,
                           BootCheckpoint checkpoint)
{
    const auto original = load_bootstrap_files(backup / "original");
    const auto installed = load_bootstrap_files(backup / "installed");
    const auto manifest = read_local_boot_file(backup / "manifest.txt");
    if (as_text(manifest) != bootstrap_manifest(target_ams, original, installed)) {
        throw std::runtime_error("The ADS bootstrap backup is incomplete, changed, or belongs to a different controller");
    }
    if (checkpoint) checkpoint();
    const auto current = read_boot_files(transport);
    for (unsigned i = 0; i < current.size(); ++i) {
        if (!matches_file(i, current[i], original[i], true) && !matches_file(i, current[i], installed[i], true)) {
            throw std::runtime_error(std::string("Controller boot file differs from the backup: ") + file_names[i]);
        }
    }
    exchange_bootstrap_files(transport, current, original, backup, BootstrapStartup::system, checkpoint);
}
}
