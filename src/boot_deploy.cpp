#include "cx7000/boot_deploy.hpp"
#include "cx7000/io_compiler.hpp"
#include "boot_transaction.hpp"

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
}
