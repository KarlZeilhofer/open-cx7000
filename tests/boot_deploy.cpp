#include "cx7000/boot_deploy.hpp"
#include "cx7000/boot_seed_app.hpp"
#include "cx7000/boot_seed_config.hpp"
#include "cx7000/bootstrap_ads.hpp"
#include "retain_boot_fixture.hpp"
#include "../src/boot_transaction.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <sys/stat.h>
#include <tinyxml2.h>
#include <unistd.h>

namespace {
using namespace cx7000;
namespace fs = std::filesystem;

void check(bool passed, const std::string& description)
{
    if (!passed) throw std::runtime_error(description);
}

template<class Action>
std::string rejects(Action action, std::string_view message)
{
    try { action(); }
    catch (const std::exception& error) {
        check(std::string_view(error.what()).find(message) != std::string_view::npos,
              "Unexpected rejection: " + std::string(error.what()));
        return error.what();
    }
    throw std::runtime_error("Expected rejection containing: " + std::string(message));
}

const BootSnapshot old_boot{{{1, 2, 3}, {4, 5}}, {6, 7}, {}};
const BootSnapshot new_boot{{{9, 8, 7}, {6, 5}}, old_boot.config, {}};

struct Failure {
    unsigned call;
    bool after_mutation;
};

class Fake final : public BootTransport {
public:
    explicit Fake(const BootSnapshot& snapshot = old_boot)
    {
        files = {{boot_app, snapshot.boot.app}, {boot_crc, snapshot.boot.crc},
                 {boot_config, snapshot.config}, {boot_autostart, snapshot.autostart}};
    }

    BootBytes read(const std::string& path) override
    {
        ++reads;
        if (before_read) before_read(path);
        const auto found = files.find(path);
        if (found == files.end()) throw std::runtime_error("Missing fake file: " + path);
        auto bytes = found->second;
        if (staging(path)) {
            verified.insert(path);
            if (corrupt_staging_read) {
                corrupt_staging_read = false;
                bytes.push_back(255);
            }
        }
        if (after_read) after_read(path, bytes);
        return bytes;
    }

    std::optional<BootBytes> read_if_exists(const std::string& path) override
    {
        if (!files.contains(path)) return std::nullopt;
        return read(path);
    }

    void write(const std::string& path, std::span<const std::uint8_t> bytes) override
    {
        ++writes;
        check(staging(path), "An active file was written directly");
        if (write_failure.call == writes && !write_failure.after_mutation) fail("write");
        files[path] = {bytes.begin(), bytes.end()};
        if (write_failure.call == writes && write_failure.after_mutation) fail("write");
    }

    void rename(const std::string& source, const std::string& destination) override
    {
        ++renames;
        check(destination == boot_app || destination == boot_crc || destination == boot_config || destination == boot_autostart,
              "Unexpected rename destination");
        if (renames == 1) {
            check(writes == expected_stages && verified.size() == expected_stages,
                  "Boot exchange started before all staging readbacks");
        }
        const auto failing = std::find_if(rename_failures.begin(), rename_failures.end(),
            [&](const Failure& failure) { return failure.call == renames; });
        if (failing != rename_failures.end() && !failing->after_mutation) fail("rename");
        const auto found = files.find(source);
        if (found == files.end()) throw std::runtime_error("Missing rename source: " + source);
        files[destination] = found->second;
        files.erase(found);
        if (failing != rename_failures.end() && failing->after_mutation) fail("rename response lost");
    }

    void remove(const std::string& path) override
    {
        ++removes;
        if (cleanup_fails) fail("cleanup");
        files.erase(path);
    }

    void require_run() override
    {
        ++run_checks;
        if (before_run_check) before_run_check();
    }

    void restart_and_wait_run() override
    {
        ++restarts;
        if (restart_failure == restarts) fail("restart");
        if (after_restart) after_restart();
    }

    void restart_and_wait_system() override { ++system_restarts; }
    void restart_and_wait_ethercat() override
    {
        restart_and_wait_system();
        if (master_missing) fail("EtherCAT master registration");
    }

    BootSnapshot snapshot()
    {
        return detail::read_boot_snapshot(*this);
    }

    unsigned stages() const
    {
        unsigned result = 0;
        for (const auto& [path, bytes] : files) result += staging(path);
        return result;
    }

    static bool staging(const std::string& path) { return path.ends_with(".tmp"); }
    [[noreturn]] static void fail(const char* action) { throw std::runtime_error(std::string("Injected ") + action + " failure"); }

    std::map<std::string, BootBytes> files;
    std::set<std::string> verified;
    std::vector<Failure> rename_failures;
    Failure write_failure{};
    std::function<void(const std::string&)> before_read;
    std::function<void(const std::string&, BootBytes&)> after_read;
    std::function<void()> before_run_check;
    std::function<void()> after_restart;
    unsigned reads{}, writes{}, renames{}, removes{}, restarts{}, run_checks{}, restart_failure{};
    unsigned system_restarts{};
    unsigned expected_stages{4};
    bool corrupt_staging_read{}, cleanup_fails{}, master_missing{};
};

struct TemporaryDirectory {
    TemporaryDirectory()
    {
        std::array<char, 40> pattern{};
        const std::string name = "/tmp/cx7000-deploy-test-XXXXXX";
        std::copy(name.begin(), name.end(), pattern.begin());
        const auto created = ::mkdtemp(pattern.data());
        if (!created) throw std::runtime_error("Cannot create test directory");
        path = created;
    }
    ~TemporaryDirectory() { std::error_code ignored; fs::remove_all(path, ignored); }
    fs::path path;
};

unsigned checkpoint_calls{}, interrupt_at{};
void checkpoint()
{
    if (++checkpoint_calls == interrupt_at) throw std::runtime_error("Injected interruption");
}

void transaction_tests()
{
    {
        Fake fake;
        detail::replace_boot(fake, old_boot, new_boot);
        check(fake.snapshot() == new_boot && fake.restarts == 1 && fake.stages() == 0,
              "Successful exchange did not preserve the candidate and clean staging");
    }
    for (unsigned call : {1U, 2U}) {
        for (bool after : {false, true}) {
            Fake fake;
            fake.rename_failures = {{call, after}};
            rejects([&] { detail::replace_boot(fake, old_boot, new_boot); }, "Previous boot pair restored byte for byte");
            check(fake.snapshot() == old_boot && fake.restarts == 1 && fake.stages() == 0,
                  "Rename failure did not restore old boot files");
        }
    }
    // Lost responses during rollback also must not turn verified restoration into failure.
    {
        Fake fake;
        fake.rename_failures = {{2, false}, {3, true}, {4, true}};
        rejects([&] { detail::replace_boot(fake, old_boot, new_boot); }, "Previous boot pair restored byte for byte");
        check(fake.snapshot() == old_boot && fake.restarts == 1, "Rollback ignored authoritative readback");
    }
    for (unsigned call : {1U, 2U, 3U, 4U}) {
        for (bool after : {false, true}) {
            Fake fake;
            fake.write_failure = {call, after};
            rejects([&] { detail::replace_boot(fake, old_boot, new_boot); }, "Active boot pair was not exchanged");
            check(fake.snapshot() == old_boot && fake.renames == 0 && fake.restarts == 0 && fake.stages() == 0,
                  "Staging write failure changed the active boot files");
        }
    }
    {
        Fake fake;
        fake.corrupt_staging_read = true;
        rejects([&] { detail::replace_boot(fake, old_boot, new_boot); }, "SD staging file failed readback");
        check(fake.snapshot() == old_boot && fake.renames == 0 && fake.stages() == 0,
              "Corrupt staging readback changed active boot files");
    }
    {
        Fake fake;
        fake.restart_failure = 1;
        rejects([&] { detail::replace_boot(fake, old_boot, new_boot); }, "Previous boot pair restored byte for byte");
        check(fake.snapshot() == old_boot && fake.restarts == 2 && fake.stages() == 0,
              "Restart failure did not restart the previous boot pair");
    }
    // The reset may succeed while the first file-service read after it fails
    // or returns inconsistent bytes. Neither outcome is a successful install.
    for (const auto& path : {boot_app, boot_crc, boot_config, boot_autostart}) {
        for (const bool mismatch : {false, true}) {
            Fake fake;
            bool injected = false;
            if (mismatch) {
                fake.after_read = [&](const std::string& read_path, BootBytes& bytes) {
                    if (!injected && fake.restarts == 1 && read_path == path) {
                        injected = true;
                        bytes.push_back(255);
                    }
                };
            } else {
                fake.before_read = [&](const std::string& read_path) {
                    if (!injected && fake.restarts == 1 && read_path == path) {
                        injected = true;
                        Fake::fail("post-restart read");
                    }
                };
            }
            const auto message = rejects([&] { detail::replace_boot(fake, old_boot, new_boot); },
                                         "Previous boot pair restored byte for byte");
            check(injected, "Post-restart read failure was not exercised");
            check(message.find(mismatch ? "byte-for-byte verification" : "post-restart read") != std::string::npos,
                  "Post-restart rollback hid the verification failure");
            check(fake.snapshot() == old_boot && fake.restarts == 2 && fake.renames == 4 && fake.stages() == 0,
                  "Post-restart verification failure did not fully restore and restart the original pair");
        }
    }
    for (unsigned interruption = 1; interruption <= 8; ++interruption) {
        Fake fake;
        checkpoint_calls = 0;
        interrupt_at = interruption;
        rejects([&] { detail::replace_boot(fake, old_boot, new_boot, checkpoint); }, "Injected interruption");
        check(fake.snapshot() == old_boot && fake.stages() == 0,
              "Interruption did not preserve or restore previous boot files");
        check(fake.restarts == (interruption <= 5 ? 0U : interruption == 8 ? 2U : 1U),
              "Unexpected restart count after interruption");
    }
    {
        Fake fake;
        fake.rename_failures = {{2, false}, {3, false}};
        rejects([&] { detail::replace_boot(fake, old_boot, new_boot); }, "ROLLBACK INCOMPLETE");
        check(fake.files.at(boot_app) == new_boot.boot.app && fake.stages() > 0 && fake.removes == 0,
              "Incomplete rollback discarded SD recovery files");
    }
    {
        Fake fake;
        fake.cleanup_fails = true;
        detail::replace_boot(fake, old_boot, new_boot);
        check(fake.snapshot() == new_boot && fake.restarts == 1 && fake.stages() == 2,
              "Cleanup errors invalidated a verified successful installation");
    }
    for (const auto& path : {boot_config, boot_autostart}) {
        Fake fake;
        fake.before_run_check = [&] { fake.files[path].push_back(255); };
        rejects([&] { detail::replace_boot(fake, old_boot, new_boot); }, "Active boot pair was not exchanged");
        check(fake.files.at(boot_app) == old_boot.boot.app && fake.files.at(boot_crc) == old_boot.boot.crc
              && fake.renames == 0 && fake.stages() == 0, "Concurrent boot metadata change was not rejected before exchange");
    }
}

void configuration_transaction_tests()
{
    auto candidate = new_boot;
    candidate.config = {8, 9, 10};
    {
        Fake fake;
        fake.expected_stages = 6;
        detail::replace_boot(fake, old_boot, candidate);
        check(fake.snapshot() == candidate && fake.restarts == 1 && fake.renames == 3 && fake.stages() == 0,
              "I/O exchange did not install application, CRC and configuration together");
    }
    for (unsigned call : {1U, 2U, 3U}) {
        for (bool after : {false, true}) {
            Fake fake;
            fake.expected_stages = 6;
            fake.rename_failures = {{call, after}};
            rejects([&] { detail::replace_boot(fake, old_boot, candidate); }, "Previous boot pair restored byte for byte");
            check(fake.snapshot() == old_boot && fake.restarts == 1 && fake.renames == call + 3 && fake.stages() == 0,
                  "I/O exchange rename failure did not restore all three files");
        }
    }
    for (unsigned call : {5U, 6U}) {
        for (bool after : {false, true}) {
            Fake fake;
            fake.expected_stages = 6;
            fake.write_failure = {call, after};
            rejects([&] { detail::replace_boot(fake, old_boot, candidate); }, "Active boot pair was not exchanged");
            check(fake.snapshot() == old_boot && fake.renames == 0 && fake.restarts == 0 && fake.stages() == 0,
                  "Configuration staging write failure changed the active project");
        }
    }
    for (const auto suffix : {"-old-config.tmp", "-new-config.tmp"}) {
        Fake fake;
        fake.expected_stages = 6;
        fake.after_read = [&](const std::string& path, BootBytes& bytes) {
            if (path.ends_with(suffix)) bytes.push_back(255);
        };
        rejects([&] { detail::replace_boot(fake, old_boot, candidate); }, "SD staging file failed readback");
        check(fake.snapshot() == old_boot && fake.renames == 0 && fake.stages() == 0,
              "Configuration staging readback failure changed active files");
    }
    {
        Fake fake;
        fake.expected_stages = 6;
        fake.rename_failures = {{3, false}, {4, true}, {5, true}, {6, true}};
        rejects([&] { detail::replace_boot(fake, old_boot, candidate); }, "Previous boot pair restored byte for byte");
        check(fake.snapshot() == old_boot && fake.restarts == 1 && fake.stages() == 0,
              "Lost rollback responses hid a verified three-file restoration");
    }
    {
        Fake fake;
        fake.expected_stages = 6;
        fake.restart_failure = 1;
        rejects([&] { detail::replace_boot(fake, old_boot, candidate); }, "Previous boot pair restored byte for byte");
        check(fake.snapshot() == old_boot && fake.restarts == 2 && fake.stages() == 0,
              "Failed I/O startup did not restore the previous configuration");
    }
    {
        Fake fake;
        fake.expected_stages = 6;
        fake.restart_failure = 1;
        fake.rename_failures = {{6, false}};
        rejects([&] { detail::replace_boot(fake, old_boot, candidate); }, "ROLLBACK INCOMPLETE");
        check(fake.files.at(boot_config) == candidate.config && fake.stages() > 0 && fake.removes == 0 && fake.restarts == 1,
              "Failed configuration rollback discarded recovery files or restarted an inconsistent project");
    }
    for (unsigned interruption = 1; interruption <= 11; ++interruption) {
        Fake fake;
        fake.expected_stages = 6;
        checkpoint_calls = 0;
        interrupt_at = interruption;
        rejects([&] { detail::replace_boot(fake, old_boot, candidate, checkpoint); }, "Injected interruption");
        check(fake.snapshot() == old_boot && fake.stages() == 0,
              "Interrupted I/O exchange did not preserve or restore all three files");
    }
    {
        Fake fake;
        fake.expected_stages = 6;
        unsigned checks = 0;
        const BootCheckpoint stop = [&] {
            if (++checks == 9) throw std::runtime_error("Captured cancellation");
        };
        rejects([&] { detail::replace_boot(fake, old_boot, candidate, stop); }, "Captured cancellation");
        check(fake.snapshot() == old_boot && fake.stages() == 0 && fake.restarts == 1,
              "Capturing cancellation checkpoint did not restore the previous project");
    }
}

void backup_tests()
{
    TemporaryDirectory root;
    Fake fake;
    const auto directory = root.path / "backup";
    check(backup_boot(fake, directory, "1.2.3.4.5.6") == old_boot, "Backup returned different snapshot");
    check(fake.writes == 0 && fake.renames == 0 && fake.restarts == 0, "Backup mutated controller state");
    check(read_local_boot_pair(directory) == old_boot.boot
          && read_local_boot_file(directory / "CurrentConfig.xml") == old_boot.config
          && read_local_boot_file(directory / "Port_851.autostart").empty(), "Saved backup is incomplete");
    struct stat metadata{};
    check(::stat(directory.c_str(), &metadata) == 0 && (metadata.st_mode & 0777) == 0700,
          "Backup directory is not private");
    for (const auto& name : {"Port_851.app", "Port_851.crc", "CurrentConfig.xml", "Port_851.autostart", "controller-ams.txt"}) {
        check(::stat((directory / name).c_str(), &metadata) == 0 && (metadata.st_mode & 0777) == 0600,
              "Backup file is not private: " + std::string(name));
    }
    rejects([&] { backup_boot(fake, directory, "1.2.3.4.5.6"); }, "Select a new backup directory");
    rejects([&] { restore_boot(fake, directory, root.path / "wrong-restore", "1.2.3.4.5.7"); }, "different controller");
    check(!fs::exists(root.path / "wrong-restore") && fake.writes == 0, "Wrong-controller restore started deployment");
    {
        Fake changing;
        unsigned seen = 0;
        changing.before_read = [&](const std::string& path) {
            if (path == boot_app && ++seen == 2) changing.files[boot_app].push_back(255);
        };
        rejects([&] { backup_boot(changing, root.path / "changed", "1.2.3.4.5.6"); }, "changed");
        check(!fs::exists(root.path / "changed"), "An inconsistent snapshot was saved as a complete backup");
    }
}

void crc_normalization_tests()
{
    const BootBytes optional_tail{0xb2, 0x1a, 0x84, 0, 1, 0, 0, 0};
    auto original = old_boot;
    auto candidate = new_boot;
    original.boot.crc = BootBytes(20, 0x11);
    original.boot.crc.insert(original.boot.crc.end(), optional_tail.begin(), optional_tail.end());
    candidate.boot.crc = BootBytes(20, 0x22);
    candidate.boot.crc.insert(candidate.boot.crc.end(), optional_tail.begin(), optional_tail.end());
    {
        Fake fake(original);
        fake.after_restart = [&] { fake.files[boot_crc].resize(20); };
        detail::replace_boot(fake, original, candidate);
        auto normalized = candidate;
        normalized.boot.crc.resize(20);
        check(fake.snapshot() == normalized && fake.restarts == 1 && fake.stages() == 0,
              "Runtime removal of the known CRC suffix was rejected after successful restart");
    }
    // The same shortening is not allowed for staged files or before restart.
    {
        Fake fake(original);
        fake.after_read = [&](const std::string& path, BootBytes& bytes) {
            if (path.ends_with("-new-crc.tmp")) bytes.resize(20);
        };
        rejects([&] { detail::replace_boot(fake, original, candidate); }, "SD staging file failed readback");
        check(fake.snapshot() == original && fake.renames == 0 && fake.restarts == 0 && fake.stages() == 0,
              "Staging CRC shortening was accepted before exchange");
    }
    {
        Fake fake(original);
        fake.before_run_check = [&] { fake.files[boot_crc].resize(20); };
        rejects([&] { detail::replace_boot(fake, original, candidate); }, "Active boot pair was not exchanged");
        check(fake.files.at(boot_app) == original.boot.app && fake.renames == 0 && fake.restarts == 0,
              "CRC shortening before exchange was accepted");
    }
    {
        Fake fake(original);
        fake.after_read = [&](const std::string& path, BootBytes& bytes) {
            if (fake.renames == 2 && fake.restarts == 0 && path == boot_crc) bytes.resize(20);
        };
        rejects([&] { detail::replace_boot(fake, original, candidate); }, "Previous boot pair restored byte for byte");
        check(fake.snapshot() == original && fake.restarts == 1 && fake.stages() == 0,
              "CRC shortening after exchange but before restart was accepted");
    }
    // Accept only 28 -> 20 with matching prefix and precisely the known tail.
    for (unsigned variant = 0; variant < 9; ++variant) {
        auto unsupported = candidate;
        if (variant == 1) unsupported.boot.crc.back() ^= 1;
        if (variant == 8) unsupported.boot.crc.resize(20);
        Fake fake(original);
        fake.after_restart = [&] {
            if (fake.restarts != 1) return;
            auto& bytes = fake.files[boot_crc];
            if (variant == 0) {
                bytes.resize(20);
                bytes[4] ^= 1;
            } else if (variant == 1) {
                bytes.resize(20);
            } else if (variant < 6) {
                const std::array<unsigned, 4> lengths{19, 21, 27, 29};
                bytes.resize(lengths[variant - 2]);
            } else if (variant == 6) {
                bytes.back() ^= 1;
            } else if (variant == 7) {
                bytes.resize(20);
                bytes[19] ^= 1;
            } else {
                bytes.insert(bytes.end(), optional_tail.begin(), optional_tail.end());
            }
        };
        rejects([&] { detail::replace_boot(fake, original, unsupported); }, "Previous boot pair restored byte for byte");
        check(fake.snapshot() == original && fake.restarts == 2 && fake.stages() == 0,
              "Unsupported runtime CRC change was accepted or was not rolled back");
    }
    {
        Fake fake(original);
        fake.restart_failure = 1;
        fake.after_restart = [&] { fake.files[boot_crc].resize(20); };
        rejects([&] { detail::replace_boot(fake, original, candidate); },
                "Previous application restored byte for byte; CRC normalized to 20 bytes; PLC is in RUN");
        auto normalized_original = original;
        normalized_original.boot.crc.resize(20);
        check(fake.snapshot() == normalized_original && fake.restarts == 2 && fake.stages() == 0,
              "Rollback did not accept runtime normalization of the original CRC");
    }
    {
        Fake fake(original);
        fake.restart_failure = 1;
        fake.after_restart = [&] {
            fake.files[boot_crc].resize(20);
            fake.files[boot_crc][0] ^= 1;
        };
        rejects([&] { detail::replace_boot(fake, original, candidate); }, "ROLLBACK INCOMPLETE");
        check(fake.restarts == 2 && fake.removes == 0,
              "Invalid normalized rollback CRC was accepted or triggered staging cleanup");
    }
}

// Optional local fixture: use the already verified application and compiled
// receiver kept outside this repository. No manufacturer's bytes are embedded.
void ads_bootstrap_tests()
{
    const TemporaryDirectory root;
    constexpr auto target = "192.0.2.77.1.1";
    const auto xml = build_master_seed_config(target);
    const BootBytes scan_config(xml.begin(), xml.end());
    {
        Fake blank;
        blank.files.clear();
        blank.expected_stages = 1;
        const auto backup = root.path / "blank";
        install_master_seed_ads(blank, target, backup, false);
        check(blank.files.size() == 1 && blank.files.at(boot_config) == scan_config
              && blank.system_restarts == 1 && !blank.restarts && !blank.run_checks,
              "ADS master bootstrap depended on a PLC boot project");
        rejects([&] { restore_bootstrap_ads(blank, "192.0.2.78.1.1", backup); }, "different controller");
        restore_bootstrap_ads(blank, target, backup);
        check(blank.files.empty() && blank.system_restarts == 2, "ADS restore did not restore absence");
    }
    {
        Fake existing;
        existing.expected_stages = 5;
        const auto backup = root.path / "existing";
        rejects([&] { install_master_seed_ads(existing, target, backup, false); }, "--replace-project");
        check(!existing.writes && !fs::exists(backup), "Existing PLC project was staged without explicit replacement");
        install_master_seed_ads(existing, target, backup, true);
        check(existing.files.size() == 1 && existing.files.at(boot_config) == scan_config,
              "Scan-only stage left an old PLC boot file");
        restore_bootstrap_ads(existing, target, backup);
        check(existing.snapshot() == old_boot && !existing.restarts, "ADS rollback did not restore the old PLC project");
    }
    {
        Fake failing;
        failing.expected_stages = 5;
        failing.rename_failures = {{1, true}};
        rejects([&] { install_master_seed_ads(failing, target, root.path / "lost-response", true); },
                "Previous controller boot files restored");
        check(failing.snapshot() == old_boot && failing.system_restarts == 1 && failing.stages() == 0,
              "Lost config rename response did not restore the old boot project");
    }
    {
        Fake failing;
        failing.expected_stages = 5;
        failing.master_missing = true;
        rejects([&] { install_master_seed_ads(failing, target, root.path / "missing-master", true); },
                "EtherCAT master registration failure");
        check(failing.snapshot() == old_boot && failing.system_restarts == 2 && failing.stages() == 0,
              "Missing scan master did not restore the preceding boot files");
    }

    // Transport exercise with a source-generated application and a fabricated
    // configuration. The actual generated XML is tested independently.
    auto module = test::retained_module();
    const auto word = [&](std::size_t offset, std::uint32_t value) {
        for (unsigned byte = 0; byte < 4; ++byte) module.at(offset + byte) = std::uint8_t(value >> (8 * byte));
    };
    constexpr unsigned extension = 244;
    word(extension + 52, 7);
    word(extension + 72, 0);
    word(extension + 112, 0);
    for (unsigned at = 80; at <= 96; at += 4) word(extension + at, 0);
    const BootSnapshot next{build_seed_application(BootBytes(0xc4), module), {1, 2, 3}, {}};
    {
        Fake master;
        master.files = {{boot_config, scan_config}};
        master.expected_stages = 5;
        master.after_restart = [&] { master.files.at(boot_crc).resize(20); };
        const auto backup = root.path / "generated";
        install_generated_boot_ads(master, target, next, backup);
        check(master.files.at(boot_app) == next.boot.app && master.files.at(boot_config) == next.config
              && master.files.at(boot_autostart).empty() && master.restarts == 1 && !master.system_restarts,
              "Generated project did not reach PLC restart with all files in place");
        restore_bootstrap_ads(master, target, backup);
        check(master.files.size() == 1 && master.files.at(boot_config) == scan_config && master.system_restarts == 1,
              "ADS generated project restore did not go back to scan-only");
    }
    {
        Fake failing;
        failing.files = {{boot_config, scan_config}};
        failing.expected_stages = 5;
        failing.restart_failure = 1;
        rejects([&] { install_generated_boot_ads(failing, target, next, root.path / "failed-plc"); },
                "Previous controller boot files restored");
        check(failing.files.size() == 1 && failing.files.at(boot_config) == scan_config
              && failing.restarts == 1 && failing.system_restarts == 1 && failing.stages() == 0,
              "Failed PLC start did not restore scan-only boot files");
    }
}

void fixture_tests(const fs::path& fixture)
{
    const auto config = read_local_boot_file(fixture / "CurrentConfig.xml");
    const BootSnapshot original{read_local_boot_pair(fixture), config, {}};
    const BootSnapshot receiver{read_local_boot_pair(fixture / "receiver"), config, {}};
    TemporaryDirectory root;
    const auto package = root.path / "package";
    fs::create_directory(package);
    write_local_boot_file(package / "Port_851.app", receiver.boot.app);
    write_local_boot_file(package / "Port_851.crc", receiver.boot.crc);
    write_local_boot_file(package / "CurrentConfig.xml", config);
    {
        auto trampoline=BootBytes(424);trampoline[420]=0xa4;trampoline[421]=0xe6;trampoline[422]=5;
        const auto retained=pack_boot_module(original.boot,trampoline,test::retained_module(160*1024));
        write_local_boot_file(package / "Port_851.app",retained.app);
        write_local_boot_file(package / "Port_851.crc",retained.crc);
        write_local_boot_file(package / "PreviousConfig.xml",config);
        for(bool io:{false,true}) {
            Fake blocked(original);
            const auto backup=root.path/(io?"blocked-retain-io":"blocked-retain");
            rejects([&]{if(io)install_io_boot(blocked,package,backup,"1.2.3.4.5.6");else install_boot(blocked,package,backup,"1.2.3.4.5.6");},"Native NOVRAM persistence is unverified");
            check(!blocked.reads&&!blocked.writes&&!blocked.renames&&!blocked.restarts&&!fs::exists(backup),
                  "Retain install gate touched transport or created a backup/staging directory");
        }
        const BootSnapshot retained_snapshot{retained,config,{}};
        Fake retained_device(retained_snapshot);
        const auto saved_retain=root.path/"saved-retain";
        backup_boot(retained_device,saved_retain,"1.2.3.4.5.6");
        for(bool io:{false,true}) {
            Fake recovery(original);
            if(io)restore_io_boot(recovery,saved_retain,root.path/"recover-retain-io","1.2.3.4.5.6");
            else restore_boot(recovery,saved_retain,root.path/"recover-retain","1.2.3.4.5.6");
            check(recovery.snapshot()==retained_snapshot,"Retain recovery path was incorrectly gated");
        }
        write_local_boot_file(package / "Port_851.app",receiver.boot.app);
        write_local_boot_file(package / "Port_851.crc",receiver.boot.crc);
    }
    Fake fake(original);
    install_boot(fake, package, root.path / "original", "1.2.3.4.5.6");
    const auto staging_record = read_local_boot_file(root.path / "original" / "staging-prefix.txt");
    check(std::string(staging_record.begin(), staging_record.end()).starts_with(std::string(boot_root) + "OpenCX-")
          && !staging_record.empty() && staging_record.back() == '\n', "Missing durable staging recovery prefix");
    struct stat staging_metadata{};
    check(::stat((root.path / "original" / "staging-prefix.txt").c_str(), &staging_metadata) == 0
          && (staging_metadata.st_mode & 0777) == 0600, "Staging recovery record is not private");
    check(fake.snapshot() == receiver && read_local_boot_pair(root.path / "original") == original.boot,
          "Public install failed or saved the wrong original pair");
    // Each transaction starts with four new staging writes, so reset counters.
    fake.writes = fake.renames = 0;
    fake.verified.clear();
    restore_boot(fake, root.path / "original", root.path / "receiver", "1.2.3.4.5.6");
    check(fake.snapshot() == original && read_local_boot_pair(root.path / "receiver") == receiver.boot,
          "Public restore failed or did not retain the replaced receiver pair");
    {
        Fake wrong_config(original);
        wrong_config.files[boot_config].push_back(255);
        rejects([&] { install_boot(wrong_config, package, root.path / "wrong-config", "1.2.3.4.5.6"); }, "does not match");
        check(wrong_config.writes == 0 && !fs::exists(root.path / "wrong-config"), "Mismatched package wrote staging files");
    }
    {
        Fake nonempty_autostart(original);
        nonempty_autostart.files[boot_autostart] = {1};
        rejects([&] { install_boot(nonempty_autostart, package, root.path / "nonempty-autostart", "1.2.3.4.5.6"); }, "empty Port_851.autostart");
        check(nonempty_autostart.writes == 0, "Unsupported autostart marker was overwritten");
    }
    {
        Fake existing_backup(original);
        rejects([&] { install_boot(existing_backup, package, root.path / "original", "1.2.3.4.5.6"); }, "Select a new backup directory");
        check(existing_backup.writes == 0 && existing_backup.snapshot() == original, "Existing backup was overwritten during install");
    }
    {
        Fake failing(original);
        failing.restart_failure = 1;
        rejects([&] { install_boot(failing, package, root.path / "failed-install", "1.2.3.4.5.6"); }, "Local backup:");
        check(failing.snapshot() == original && read_local_boot_pair(root.path / "failed-install") == original.boot,
              "Public installation failure lost original local backup");
    }
    // The I/O installer accepts only a package compiled against exactly the
    // active configuration. Reformatting it exercises the three-file transport
    // without embedding a manufacturer's native records in the public tests.
    {
        tinyxml2::XMLDocument doc;
        check(doc.Parse(reinterpret_cast<const char*>(config.data()), config.size()) == tinyxml2::XML_SUCCESS,
              "Cannot parse private fixture configuration");
        tinyxml2::XMLPrinter printer(nullptr, true);
        doc.Print(&printer);
        const BootBytes compiled(reinterpret_cast<const std::uint8_t*>(printer.CStr()),
                                 reinterpret_cast<const std::uint8_t*>(printer.CStr()) + printer.CStrSize() - 1);
        check(compiled != config, "Private fixture did not exercise a changed configuration file");
        write_local_boot_file(package / "CurrentConfig.xml", compiled);
        write_local_boot_file(package / "PreviousConfig.xml", config);
        Fake io(original);
        io.expected_stages = 6;
        install_io_boot(io, package, root.path / "io-original", "1.2.3.4.5.6");
        check(io.files.at(boot_config) == compiled && io.files.at(boot_app) == receiver.boot.app,
              "Public I/O install did not replace the compiled project");
        io.writes = io.renames = 0;
        io.verified.clear();
        restore_io_boot(io, root.path / "io-original", root.path / "io-receiver", "1.2.3.4.5.6");
        check(io.snapshot() == original && read_local_boot_file(root.path / "io-receiver" / "CurrentConfig.xml") == compiled,
              "Public I/O restore did not restore and retain hardware configurations");
        Fake stale(original);
        auto stale_previous = config;
        stale_previous.push_back(32);
        write_local_boot_file(package / "PreviousConfig.xml", stale_previous);
        rejects([&] { install_io_boot(stale, package, root.path / "stale-io", "1.2.3.4.5.6"); }, "changed after compilation");
        check(stale.writes == 0 && !fs::exists(root.path / "stale-io"), "Stale I/O package reached staging");
        write_local_boot_file(package / "PreviousConfig.xml", config);
        check(receiver.boot.app != original.boot.app, "Private fixture has no alternative valid application");
        Fake changed_application(receiver);
        rejects([&] {
            install_io_boot(changed_application, package, root.path / "stale-application", "1.2.3.4.5.6",
                            nullptr, &original.boot.app);
        }, "Controller application changed after compilation; scan and compile again");
        check(changed_application.writes == 0 && changed_application.renames == 0
              && changed_application.restarts == 0 && !fs::exists(root.path / "stale-application"),
              "Changed application reached backup or remote staging");
    }
}
}

int main(int argc, char** argv)
{
    try {
        transaction_tests();
        configuration_transaction_tests();
        backup_tests();
        crc_normalization_tests();
        ads_bootstrap_tests();
        if (argc == 2) fixture_tests(argv[1]);
        else if (argc != 1) throw std::runtime_error("Usage: boot_deploy_test [local-fixture-directory]");
        std::cout << "Boot deployment tests passed" << (argc == 2 ? " with local fixture" : "") << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
