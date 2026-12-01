#pragma once

#include "cx7000/boot_image.hpp"

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace cx7000 {
inline constexpr std::string_view boot_root = R"(TwinCAT\3.1\Boot\)";
inline const std::string boot_app = std::string(boot_root) + R"(Plc\Port_851.app)";
inline const std::string boot_crc = std::string(boot_root) + R"(Plc\Port_851.crc)";
inline const std::string boot_config = std::string(boot_root) + "CurrentConfig.xml";
inline const std::string boot_autostart = std::string(boot_root) + R"(Plc\Port_851.autostart)";

// One exclusive deployment session. The ADS adapter supplies bounded requests.
class BootTransport {
public:
    virtual ~BootTransport() = default;
    virtual BootBytes read(const std::string& path) = 0;
    // Only an explicit file-not-found response may produce an empty optional.
    // A readable zero-byte file is still present.
    virtual std::optional<BootBytes> read_if_exists(const std::string& path) { return read(path); }
    virtual void write(const std::string& path, std::span<const std::uint8_t> bytes) = 0;
    virtual void rename(const std::string& source, const std::string& destination) = 0;
    virtual void remove(const std::string& path) = 0;
    virtual void require_run() = 0;
    virtual void restart_and_wait_run() = 0;
    virtual void restart_and_wait_system() { restart_and_wait_run(); }
    virtual void restart_and_wait_ethercat() { restart_and_wait_system(); }
};

struct BootSnapshot {
    BootPair boot;
    BootBytes config, autostart;
    bool operator==(const BootSnapshot&) const = default;
};

using BootCheckpoint = std::function<void()>;

BootSnapshot backup_boot(BootTransport& transport, const std::filesystem::path& directory,
                         const std::string& controller_net_id);
void install_boot(BootTransport& transport, const std::filesystem::path& package,
                  const std::filesystem::path& backup_directory, const std::string& controller_net_id,
                  BootCheckpoint checkpoint = nullptr);
void restore_boot(BootTransport& transport, const std::filesystem::path& saved_directory,
                  const std::filesystem::path& backup_directory, const std::string& controller_net_id,
                  BootCheckpoint checkpoint = nullptr);
// The I/O compiler package additionally contains PreviousConfig.xml. This must
// exactly match the current controller; only supported PLC copy mappings change.
void install_io_boot(BootTransport& transport, const std::filesystem::path& package,
                     const std::filesystem::path& backup_directory, const std::string& controller_net_id,
                     BootCheckpoint checkpoint = nullptr,
                     const BootBytes* expected_application = nullptr);
void restore_io_boot(BootTransport& transport, const std::filesystem::path& saved_directory,
                     const std::filesystem::path& backup_directory, const std::string& controller_net_id,
                     BootCheckpoint checkpoint = nullptr);
}
