#include <cstring>
#include <cx7000/native_retain.hpp>
#include <cx7000/sketch_runtime.hpp>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <sys/mman.h>
#include <vector>
namespace
{
using namespace cx7000;
constexpr unsigned bank_address = 0x60000000;
void clock_read(std::uint32_t *stamp)
{
    stamp[0] = 123;
    stamp[1] = 0;
}
void check(bool ok, const char *why)
{
    if (!ok)
        throw std::runtime_error(why);
}
std::vector<std::uint8_t> load(const char *p)
{
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
auto *bank = reinterpret_cast<std::uint8_t *>(bank_address);
volatile std::uint32_t &writes() { return *reinterpret_cast<volatile std::uint32_t *>(bank_address + 8192); }
void fresh()
{
    std::memset(bank, 0, 8192 + 4096);
    std::memset(bank + 320, 0xa7, 8192 - 320);
}
struct Device
{
    std::uint8_t *area;
    std::uint8_t *code;
    SketchResidentMemory *resident;
    SketchModuleHeader *header;
    ProcessRuntimeStatus *status;
    ProcessRetainMetadata *meta;
    using Entry = void (*)(SketchResidentMemory *, SketchModuleHeader *);
    Entry entry;
    explicit Device(const std::vector<std::uint8_t> &image)
    {
        area = static_cast<std::uint8_t *>(
            mmap(nullptr, 0x100000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        code = static_cast<std::uint8_t *>(
            mmap(nullptr, 0x100000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        check(area != MAP_FAILED && code != MAP_FAILED, "device map failed");
        std::memcpy(code, image.data(), image.size());
        resident = reinterpret_cast<SketchResidentMemory *>(area + 0x5e6a4);
        header = reinterpret_cast<SketchModuleHeader *>(code);
        status = reinterpret_cast<ProcessRuntimeStatus *>(area + process_image_control_address);
        meta = reinterpret_cast<ProcessRetainMetadata *>(area + process_retain_metadata_address);
        resident->clock_import = reinterpret_cast<std::uintptr_t>(clock_read);
        entry = reinterpret_cast<Entry>(reinterpret_cast<std::uintptr_t>(code + header->entry_offset) | 1);
        __builtin___clear_cache(reinterpret_cast<char *>(code), reinterpret_cast<char *>(code + image.size()));
    }
    ~Device()
    {
        munmap(area, 0x100000);
        munmap(code, 0x100000);
    }
    void cycle()
    {
        entry(resident, header);
        check(!(status->snapshot_sequence & 1) && !(meta->sequence & 1), "published metadata left open");
    }
    ProcessVariableValue &value(const char *name)
    {
        auto *values = reinterpret_cast<ProcessVariableValue *>(area + process_variables_address);
        for (unsigned i = 0; i < status->variable_count; ++i)
            if (!std::strcmp(values[i].name, name))
                return values[i];
        throw std::runtime_error("export not found");
    }
    void command(ProcessRuntimeCommand c)
    {
        c.boot_tag = header->boot_tag;
        c.checksum = process_command_checksum(c);
        std::memcpy(area + process_command_address, &c, sizeof(c));
        cycle();
        check(status->command_ack == c.sequence, "command not ACKed");
    }
    void authorize(unsigned seq, bool correct = true)
    {
        command({seq, ProcessCommandKind::authorize_retain, meta->reservation_offset, meta->reservation_bytes,
                 meta->owner_id, meta->snapshot_crc ^ (correct ? 0U : 1U), 0, 0});
    }
    void write_bool(const char *name, unsigned seq)
    {
        auto *start = reinterpret_cast<ProcessVariableValue *>(area + process_variables_address);
        command({seq, ProcessCommandKind::write_variable, static_cast<unsigned>(&value(name) - start), 0, 1, 0, 0, 0});
    }
};
void tests(const std::vector<std::uint8_t> &image, const std::vector<std::uint8_t> &foreign)
{
    fresh();
    std::vector<std::uint8_t> before(bank, bank + 8192);
    Device first(image);
    first.cycle();
    check(first.meta->state == ProcessRetainState::awaiting_authorization && first.status->setup_count == 0 &&
              first.status->run_state == 0 && first.value("constructor_calls").value == 0 && writes() == 0,
          "blank store ran constructors/setup or wrote before backup authorization");
    check(!std::strcmp(first.meta->identity, "open-cx7000/counter-v1") &&
              !std::memcmp(first.area + process_retain_snapshot_address, before.data(), 8192),
          "pre-user physical backup/identity missing");
    first.authorize(1, false);
    check(first.status->command_result == ProcessCommandResult::value && writes() == 0,
          "bad snapshot CRC authorized a write");
    first.authorize(2);
    check(first.status->command_result == ProcessCommandResult::ok && first.meta->state == ProcessRetainState::ready &&
              first.status->setup_count == 1 && first.value("constructor_calls").value == 1 &&
              first.value("constructor_value").value == 0 && first.value("counter").value == 42,
          "fresh zero journal not ready before constructors/setup");
    check(!std::memcmp(first.area + process_retain_snapshot_address, before.data(), 8192) &&
              !std::memcmp(bank + 320, before.data() + 320, 8192 - 320),
          "write altered baseline snapshot or unreserved physical bytes");
    first.write_bool("save", 3);
    check(first.value("counter").value == 43, "user retainStore failed");
    auto write_count = writes();
    first.resident->initialized = 0;
    first.cycle();
    check(first.meta->state == ProcessRetainState::ready && first.value("counter").value == 43 &&
              first.value("constructor_value").value == 43 && writes() == write_count,
          "repeat startup required Linux or lost saved data");
    {
        Device reboot(image);
        reboot.header->boot_tag ^= 0x01000000;
        reboot.cycle();
        check(reboot.meta->state == ProcessRetainState::ready && reboot.value("counter").value == 43 &&
                  reboot.value("constructor_value").value == 43 && writes() == write_count,
              "new program instance/tag did not autonomously load owned journal");
    }
    before.assign(bank, bank + 8192);
    {
        Device other(foreign);
        other.cycle();
        check(other.meta->state == ProcessRetainState::fault && other.status->fault == ProcessFault::native_service &&
                  other.status->setup_count == 0 && other.value("constructor_calls").value == 0 &&
                  writes() == write_count && !std::memcmp(bank, before.data(), 8192),
              "foreign owner modified persistent storage or ran setup");
    }
    first.write_bool("invalid_store", 4);
    check(first.status->fault == ProcessFault::native_service &&
              first.meta->native_error == static_cast<unsigned>(NativeRetainError::invalid_range) &&
              writes() == write_count,
          "out-of-bounds retain call wrote data");
    fresh();
    bank[0] = 0x12;
    before.assign(bank, bank + 8192);
    {
        Device unknown(image);
        unknown.cycle();
        check(unknown.meta->state == ProcessRetainState::fault && writes() == 0 &&
                  !std::memcmp(bank, before.data(), 8192),
              "unknown nonblank bytes accepted as blank reservation");
    }
    fresh();
    {
        Device changed(image);
        changed.cycle();
        bank[1000] ^= 1;
        before.assign(bank, bank + 8192);
        changed.authorize(1);
        check(changed.status->fault == ProcessFault::native_service &&
                  changed.meta->native_error == static_cast<unsigned>(NativeRetainError::snapshot_mismatch) &&
                  writes() == 0 && !std::memcmp(bank, before.data(), 8192),
              "changed physical backup CRC allowed initialization");
    }
    fresh();
    *reinterpret_cast<volatile std::uint32_t *>(bank_address + 8196) = 1;
    {
        Device failed(image);
        failed.cycle();
        check(failed.meta->state == ProcessRetainState::fault && failed.status->setup_count == 0 && writes() == 0,
              "read transport failure ran setup or wrote storage");
    }
}
} // namespace
int main(int argc, char **argv)
{
    try
    {
        check(argc == 3, "usage: custom_retain retained-model.bin foreign-model.bin");
        auto *mapped =
            mmap(bank, 12288, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        check(mapped != MAP_FAILED, "persistent transport model map failed");
        tests(load(argv[1]), load(argv[2]));
        std::cout << "Retain backup authorization, deferred constructors, owned reboot, foreign preservation and "
                     "SPI-error model checks passed.\n";
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
