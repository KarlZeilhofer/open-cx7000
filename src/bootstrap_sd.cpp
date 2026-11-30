#include "cx7000/bootstrap_sd.hpp"
#include "cx7000/bootstrap_config.hpp"

#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <stdexcept>
#include <system_error>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace cx7000 {
namespace fs = std::filesystem;
namespace {
enum File { app, crc, autostart, configuration, file_count };
using Files = std::array<std::optional<BootBytes>, file_count>;
using Paths = std::array<fs::path, file_count>;

// The configuration is installed last so that its new task only becomes
// visible once the complete PLC application and marker are in place.
constexpr std::array names{"Port_851.app", "Port_851.crc", "Port_851.autostart", "CurrentConfig.xml"};
constexpr std::array markers{"etc/Boot.conf", "CX7000Loader.bin", "bin/TcOsSys.dll"};

class Descriptor {
public:
    explicit Descriptor(int fd) : fd_(fd) {}
    Descriptor(const Descriptor&) = delete;
    ~Descriptor() { if (fd_ >= 0) ::close(fd_); }
    int get() const { return fd_; }
private:
    int fd_;
};

fs::file_status path_status(const fs::path& path)
{
    std::error_code error;
    const auto result = fs::symlink_status(path, error);
    if (error && error != std::errc::no_such_file_or_directory) {
        throw fs::filesystem_error("Cannot inspect boot file", path, error);
    }
    return result;
}

fs::path directory(const fs::path& path)
{
    if (path.empty()) throw std::runtime_error("Select a CX7000 SD or backup directory");
    const auto full = fs::absolute(path);
    fs::path current;
    for (const auto& part : full) {
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            current = current.parent_path();
            continue;
        }
        current /= part;
        if (!fs::is_directory(path_status(current))) {
            throw std::runtime_error("Expected a directory without symlinks: " + current.string());
        }
    }
    return current;
}

std::optional<BootBytes> contents(const fs::path& path)
{
    const auto kind = path_status(path);
    if (kind.type() == fs::file_type::not_found) return std::nullopt;
    if (!fs::is_regular_file(kind)) throw std::runtime_error("Expected a regular boot file: " + path.string());
    return read_local_boot_file(path);
}

Files read_files(const Paths& paths)
{
    Files result;
    for (unsigned i = 0; i < file_count; ++i) result[i] = contents(paths[i]);
    return result;
}

std::string digest(std::span<const std::uint8_t> data)
{
    std::array<unsigned char, SHA256_DIGEST_LENGTH> bytes{};
    SHA256(data.data(), data.size(), bytes.data());
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    for (const auto byte : bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

struct Card {
    fs::path root;
    Paths paths;
    std::string identity;
};

Card inspect_card(const fs::path& sd_root)
{
    const auto root = directory(sd_root);
    const auto boot = directory(root / "TwinCAT/3.1/Boot");
    const auto plc = directory(boot / "Plc");
    directory(root / "etc");
    directory(root / "bin");
    Card card{root, {plc / names[app], plc / names[crc], plc / names[autostart],
                     boot / names[configuration]}, {}};
    for (const auto* marker : markers) {
        const auto data = contents(root / marker);
        if (!data || data->empty()) throw std::runtime_error("Expected CX7000 SD marker: " + std::string(marker));
        card.identity += digest(*data) + '\n';
    }
    return card;
}

void require_blank(const Files& files)
{
    if (files[app] || files[crc]) {
        throw std::runtime_error("The SD card already contains a complete or incomplete Port_851 boot pair");
    }
    if (files[autostart] && !files[autostart]->empty()) {
        throw std::runtime_error("Only an absent or empty Port_851.autostart marker is supported");
    }
}

void check_backup_location(const Card& card, const fs::path& backup)
{
    const auto root = card.root;
    const auto found = std::mismatch(root.begin(), root.end(), backup.begin(), backup.end());
    if (found.first == root.end()) throw std::runtime_error("Select a backup directory outside the CX7000 SD card");
}

std::string manifest(const Card& card, const Files& original, const Files& installed)
{
    std::string result = "open-cx7000-sd-bootstrap-v1\n" + card.identity;
    for (const auto* files : {&original, &installed}) {
        for (const auto& bytes : *files) result += (bytes ? digest(*bytes) : "absent") + '\n';
    }
    return result;
}

Paths backup_files(const fs::path& path)
{
    Paths files;
    for (unsigned i = 0; i < file_count; ++i) files[i] = path / names[i];
    return files;
}

void sync_directory(const fs::path& path)
{
    const Descriptor fd(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (fd.get() < 0 || ::fsync(fd.get())) {
        throw std::system_error(errno, std::generic_category(), "Cannot sync " + path.string());
    }
}

void write_data(int fd, std::span<const std::uint8_t> data, const fs::path& path)
{
    while (!data.empty()) {
        const auto count = ::write(fd, data.data(), data.size());
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw std::system_error(count < 0 ? errno : EIO, std::generic_category(),
                                              "Cannot write " + path.string());
        data = data.subspan(static_cast<std::size_t>(count));
    }
    if (::fsync(fd)) throw std::system_error(errno, std::generic_category(), "Cannot sync " + path.string());
}

void write_new(const fs::path& path, const BootBytes& bytes)
{
    const Descriptor fd(::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (fd.get() < 0) throw std::system_error(errno, std::generic_category(), "Cannot create " + path.string());
    write_data(fd.get(), bytes, path);
}

void make_private_directory(const fs::path& path)
{
    if (::mkdir(path.c_str(), 0700)) {
        throw std::system_error(errno, std::generic_category(), "Cannot create new backup directory " + path.string());
    }
}

void save_backup(const Card& card, const fs::path& path, const Files& original, const Files& installed)
{
    make_private_directory(path);
    const auto save = [&](const char* subdirectory, const Files& files) {
        const auto subdir = path / subdirectory;
        make_private_directory(subdir);
        const auto targets = backup_files(subdir);
        for (unsigned i = 0; i < file_count; ++i) {
            if (files[i]) write_new(targets[i], *files[i]);
        }
        sync_directory(subdir);
    };
    save("original", original);
    save("installed", installed);
    const auto record = manifest(card, original, installed);
    write_new(path / "manifest.txt", BootBytes(record.begin(), record.end()));
    sync_directory(path);
    sync_directory(path.parent_path());
}

void require_equal(const Card& card, const Files& expected)
{
    const auto actual = read_files(card.paths);
    for (unsigned i = 0; i < file_count; ++i) {
        if (actual[i] != expected[i]) throw std::runtime_error("SD boot file differs from the expected state: " + std::string(names[i]));
    }
}

class Stages {
public:
    ~Stages()
    {
        if (preserve_) return;
        for (const auto& path : paths_) {
            std::error_code ignored;
            fs::remove(path, ignored);
        }
    }

    fs::path write(const fs::path& destination, const BootBytes& bytes)
    {
        auto name = (destination.parent_path() / "OpenCX-SD-XXXXXX").string();
        const Descriptor fd(::mkostemp(name.data(), O_CLOEXEC));
        if (fd.get() < 0) throw std::system_error(errno, std::generic_category(), "Cannot stage " + destination.string());
        paths_.emplace_back(name);
        write_data(fd.get(), bytes, name);
        if (contents(name) != bytes) throw std::runtime_error("Cannot verify staged boot file: " + name);
        return name;
    }

    void preserve() { preserve_ = true; }
private:
    std::vector<fs::path> paths_;
    bool preserve_ = false;
};

void sync_boot(const Card& card)
{
    sync_directory(card.paths[app].parent_path());
    sync_directory(card.paths[configuration].parent_path());
}

void apply_files(const Card& card, const Files& before, const Files& after, const fs::path& backup,
                 const BootCheckpoint& checkpoint)
{
    Stages stages;
    Paths proposed, rollback;
    for (unsigned i = 0; i < file_count; ++i) {
        if (before[i] == after[i]) continue;
        if (checkpoint) checkpoint();
        if (before[i]) rollback[i] = stages.write(card.paths[i], *before[i]);
        if (after[i]) proposed[i] = stages.write(card.paths[i], *after[i]);
    }
    sync_boot(card);
    require_equal(card, before);
    const auto replace = [&](unsigned i, const Paths& staged) {
        if (staged[i].empty()) fs::remove(card.paths[i]);
        else fs::rename(staged[i], card.paths[i]);
    };
    bool exchanging = false;
    try {
        for (unsigned i = 0; i < file_count; ++i) {
            if (before[i] == after[i]) continue;
            if (checkpoint) checkpoint();
            exchanging = true;
            replace(i, proposed);
        }
        require_equal(card, after);
        sync_boot(card);
        if (checkpoint) checkpoint();
    } catch (const std::exception& failure) {
        if (!exchanging) throw;
        try {
            for (unsigned i = 0; i < file_count; ++i) {
                if (before[i] != after[i]) replace(i, rollback);
            }
            require_equal(card, before);
            sync_boot(card);
        } catch (const std::exception& recovery) {
            stages.preserve();
            throw std::runtime_error(std::string(failure.what()) + ". SD rollback incomplete: "
                + recovery.what() + ". Backup: " + backup.string());
        }
        throw std::runtime_error(std::string(failure.what()) + ". Previous SD boot files restored. Backup: " + backup.string());
    }
}

fs::path backup_location(const Card& card, const fs::path& backup_directory)
{
    const auto backup = fs::absolute(backup_directory);
    auto path = directory(backup.parent_path()) / backup.filename();
    check_backup_location(card, path);
    return path;
}

void lock_card(const Descriptor& card)
{
    if (card.get() < 0 || ::flock(card.get(), LOCK_EX | LOCK_NB)) {
        throw std::system_error(errno, std::generic_category(), "Cannot lock the CX7000 SD directory");
    }
}

Files first_install_files(const BootSnapshot& candidate)
{
    if (!candidate.autostart.empty() || candidate.config.empty()) {
        throw std::runtime_error("First installation requires CurrentConfig.xml and an empty Port_851.autostart marker");
    }
    if (!boot_has_sketch_module(candidate.boot)) throw std::runtime_error("First installation requires a compiled Open CX7000 program");
    if (boot_requires_native_retain(candidate.boot)) {
        throw std::runtime_error("Native NOVRAM persistence is unverified; installing a retain program is disabled");
    }
    return {candidate.boot.app, candidate.boot.crc, candidate.autostart, candidate.config};
}
}

std::optional<BootBytes> bootstrap_sd_configuration(const fs::path& sd_root)
{
    const auto files = read_files(inspect_card(sd_root).paths);
    require_blank(files);
    return files[configuration];
}

void install_bootstrap_sd(const fs::path& sd_root, const BootSnapshot& candidate, const fs::path& backup_directory,
                          const std::optional<BootBytes>* expected_configuration, BootCheckpoint checkpoint)
{
    const auto card = inspect_card(sd_root);
    const Descriptor lock(::open(card.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    lock_card(lock);
    const auto original = read_files(card.paths);
    require_blank(original);
    if (expected_configuration && original[configuration] != *expected_configuration) {
        throw std::runtime_error("CurrentConfig.xml changed while preparing the first installation");
    }
    const auto installed = first_install_files(candidate);
    const auto backup_path = backup_location(card, backup_directory);
    if (checkpoint) checkpoint();
    save_backup(card, backup_path, original, installed);
    apply_files(card, original, installed, backup_path, checkpoint);
}

void install_master_seed_sd(const fs::path& sd_root, std::string_view configuration,
                            const fs::path& backup_directory, bool replace_project, BootCheckpoint checkpoint)
{
    if (configuration.empty()) throw std::invalid_argument("No EtherCAT seed configuration supplied");
    const auto card = inspect_card(sd_root);
    const Descriptor lock(::open(card.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    lock_card(lock);
    const auto original = read_files(card.paths);
    if (!replace_project) {
        require_blank(original);
        if (original[File::configuration]) {
            const auto& xml = *original[File::configuration];
            if (!is_factory_boot_configuration({reinterpret_cast<const char*>(xml.data()), xml.size()})) {
                throw std::runtime_error("The SD already contains a TwinCAT configuration; use --replace-project to replace it with a backup");
            }
        }
    }

    Files installed;
    installed[File::configuration] = BootBytes(configuration.begin(), configuration.end());
    const auto backup_path = backup_location(card, backup_directory);
    if (checkpoint) checkpoint();
    save_backup(card, backup_path, original, installed);
    apply_files(card, original, installed, backup_path, checkpoint);
}

void restore_bootstrap_sd(const fs::path& sd_root, const fs::path& backup_directory, BootCheckpoint checkpoint)
{
    const auto card = inspect_card(sd_root);
    const Descriptor lock(::open(card.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    lock_card(lock);
    const auto backup = directory(backup_directory);
    check_backup_location(card, backup);
    const auto original = read_files(backup_files(directory(backup / "original")));
    auto installed = read_files(backup_files(directory(backup / "installed")));
    const auto saved = contents(backup / "manifest.txt");
    const auto expected = manifest(card, original, installed);
    if (!saved || !std::equal(saved->begin(), saved->end(), expected.begin(), expected.end())) {
        throw std::runtime_error("The SD backup is incomplete, changed, or belongs to a different card");
    }
    const auto current = read_files(card.paths);
    constexpr std::array<std::uint8_t, 8> suffix{0xb2, 0x1a, 0x84, 0, 1, 0, 0, 0};
    if (current[crc] && current[crc]->size() == 20 && installed[crc] && installed[crc]->size() == 28
        && std::equal(suffix.begin(), suffix.end(), installed[crc]->begin() + 20)) {
        installed[crc]->resize(20);
    }
    // Individual atomic renames can leave a mixture if the host loses power.
    // The durable backup records both byte sequences for each path.
    for (unsigned i = 0; i < file_count; ++i) {
        if (current[i] != original[i] && current[i] != installed[i]) {
            throw std::runtime_error("SD boot file differs from the expected state: " + std::string(names[i]));
        }
    }
    apply_files(card, current, original, backup, checkpoint);
}
}
