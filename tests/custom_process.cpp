#include <bit>
#include <cstring>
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
std::uint32_t now;
void read_clock(std::uint32_t *stamp)
{
    stamp[0] = now;
    stamp[1] = 0;
}
void check(bool ok, const char *reason)
{
    if (!ok)
        throw std::runtime_error(reason);
}
std::vector<std::uint8_t> load(const char *path)
{
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
struct Device
{
    std::uint8_t *area;
    std::uint8_t *code;
    SketchResidentMemory *resident;
    SketchModuleHeader *header;
    ProcessRuntimeStatus *status;
    using Entry = void (*)(SketchResidentMemory *, SketchModuleHeader *);
    Entry entry;
    explicit Device(const std::vector<std::uint8_t> &image)
    {
        area = static_cast<std::uint8_t *>(
            mmap(nullptr, 0x100000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        code = static_cast<std::uint8_t *>(
            mmap(nullptr, 0x100000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        check(area != MAP_FAILED && code != MAP_FAILED, "mmap failed");
        std::memcpy(code, image.data(), image.size());
        resident = reinterpret_cast<SketchResidentMemory *>(area + 0x5e6a4);
        header = reinterpret_cast<SketchModuleHeader *>(code);
        status = reinterpret_cast<ProcessRuntimeStatus *>(area + process_image_control_address);
        resident->clock_import = reinterpret_cast<std::uintptr_t>(read_clock);
        entry = reinterpret_cast<Entry>(reinterpret_cast<std::uintptr_t>(code + header->entry_offset) | 1U);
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
        check(!(status->snapshot_sequence & 1), "status snapshot left open");
    }
    std::span<std::uint8_t> inputs()
    {
        return {area + process_image_input_address,
                reinterpret_cast<SketchModuleExtension *>(code + header->reserved[0])->input_bytes};
    }
    std::span<std::uint8_t> outputs()
    {
        return {area + process_image_output_address,
                reinterpret_cast<SketchModuleExtension *>(code + header->reserved[0])->output_bytes};
    }
    std::uint64_t read(unsigned bit, unsigned count)
    {
        std::uint64_t v{};
        check(read_process_bits(outputs(), bit, count, v), "read bits failed");
        return v;
    }
    unsigned variable(const char *name)
    {
        auto *v = reinterpret_cast<ProcessVariableValue *>(area + process_variables_address);
        for (unsigned i = 0; i < status->variable_count; ++i)
            if (!std::strcmp(v[i].name, name))
                return i;
        throw std::runtime_error("export name not published");
    }
    ProcessVariableValue &value(unsigned index)
    {
        return reinterpret_cast<ProcessVariableValue *>(area + process_variables_address)[index];
    }
    void command(ProcessCommandKind op, unsigned index, unsigned scalar, std::uint64_t value, unsigned seq)
    {
        ProcessRuntimeCommand cmd{seq,
                                  op,
                                  index,
                                  scalar,
                                  static_cast<std::uint32_t>(value),
                                  static_cast<std::uint32_t>(value >> 32),
                                  header->boot_tag,
                                  0};
        cmd.checksum = process_command_checksum(cmd);
        std::memcpy(area + process_command_address, &cmd, sizeof(cmd));
        cycle();
        check(status->command_ack == seq, "command did not ACK");
    }
    void frame(unsigned seq, unsigned timeout, std::uint8_t fill, bool valid = true)
    {
        std::vector<std::uint8_t> payload(outputs().size(), fill);
        ProcessImageFrame f{seq, timeout, static_cast<std::uint32_t>(payload.size()),
                            process_frame_checksum(seq, timeout, payload)};
        if (!valid)
            f.checksum ^= 1;
        std::memcpy(area + process_mailbox_address, &f, sizeof(f));
        std::memcpy(area + process_mailbox_address + sizeof(f), payload.data(), payload.size());
    }
};
void mixed(const std::vector<std::uint8_t> &image)
{
    Device a(image), b(image);
    check(a.code != b.code, "relocation bases equal");
    for (auto *d : {&a, &b})
    {
        auto input = d->inputs();
        write_process_bits(input, 0, 1, 1);
        write_process_bits(input, 1, 3, 5);
        write_process_bits(input, 4, 4, 0xd);
        write_process_bits(input, 16, 16, 0xfedc);
        write_process_bits(input, 32, 32, 0xfedcba98);
        write_process_bits(input, 64, 64, 0xfeedfacef00dbeefULL);
        write_process_bits(input, 128, 32, std::bit_cast<std::uint32_t>(1.25F));
        write_process_bits(input, 192, 64, std::bit_cast<std::uint64_t>(-1234.5678));
        write_process_bits(input, 501, 11, 0x5aa);
        d->cycle();
        check(d->resident->signature == process_sketch_signature && d->status->run_state == 1 &&
                  d->status->setup_count == 1,
              "V2 start failed");
        check(d->read(0, 1) == 1 && d->read(1, 3) == 5 && d->read(4, 4) == 0xd && d->read(16, 16) == 0xfedc,
              "partial/signed scalar failed");
        check(d->read(32, 32) == 0xfedcba99 && d->read(64, 64) == 0xfeedfacef00dbeefULL && d->read(501, 11) == 0x5aa,
              "wide/unaligned scalar failed");
        check(d->read(128, 32) == std::bit_cast<std::uint32_t>(3.125F) &&
                  d->read(192, 64) == std::bit_cast<std::uint64_t>(-1234.5678),
              "float scalar failed");
        check(!std::memcmp(d->area + process_input_snapshot_address, input.data(), 64) &&
                  !std::memcmp(d->area + process_output_snapshot_address, d->outputs().data(), 64),
              "snapshot image differs from cycle image");
        const auto counter = d->variable("iterations"), gain = d->variable("gain"), ro = d->variable("device_version"),
                   bad = d->variable("trigger_bad_pin");
        check(d->value(counter).value == 1 && d->value(ro).value == 7, "export publication failed");
        check(d->status->log_sequence == 2, "setup/loop logs not published");
        d->command(ProcessCommandKind::write_variable, gain, 9, std::bit_cast<std::uint32_t>(4.F), 1);
        check(d->status->command_result == ProcessCommandResult::ok &&
                  d->read(128, 32) == std::bit_cast<std::uint32_t>(5.F),
              "typed exported write failed");
        d->command(ProcessCommandKind::write_variable, ro, 4, 9, 2);
        check(d->status->command_result == ProcessCommandResult::readonly && d->value(ro).value == 7,
              "readonly export changed");
        d->command(ProcessCommandKind::write_variable, gain, 6, 1, 3);
        check(d->status->command_result == ProcessCommandResult::scalar, "wrong scalar accepted");
        const auto iterations = d->value(counter).value;
        d->resident->control_word = custom_program_stop;
        d->cycle();
        d->cycle();
        check(d->read(0, 64) == 0 && d->status->run_state == 0 && d->value(counter).value == iterations,
              "pause changed state or left outputs");
        d->resident->control_word = 0;
        d->cycle();
        check(d->value(counter).value == iterations + 1, "resume lost globals");
        for (unsigned i = 0; i < 70; ++i)
            d->cycle();
        check(d->status->log_sequence > 64 && d->status->log_overwrites > 0, "log ring did not wrap");
        d->command(ProcessCommandKind::write_variable, bad, 0, 1, 4);
        check(d->status->fault == ProcessFault::pin && d->status->run_state == 2 &&
                  d->resident->signature == process_sketch_signature && d->read(0, 64) == 0,
              "pin fault not diagnosed safely");
        d->resident->control_word = custom_program_restart;
        d->cycle();
        check(d->status->fault == ProcessFault::none && d->value(counter).value == 1 && d->status->setup_count == 1,
              "restart did not restore globals");
        d->header->magic[0] ^= 1;
        d->cycle();
        check(d->status->fault == ProcessFault::module && d->resident->signature == process_sketch_signature &&
                  d->read(0, 64) == 0,
              "damaged V2 module did not preserve fault diagnosis and clear outputs");
        d->header->magic[0] ^= 1;
        d->resident->control_word = custom_program_restart;
        d->cycle();
        d->command(ProcessCommandKind::hard_watchdog, 0, 0, 10, 5);
        check(d->status->command_result == ProcessCommandResult::unsupported, "unproven native watchdog enabled");
        d->resident->clock_import = 0;
        d->cycle();
        check(d->status->fault == ProcessFault::clock && d->resident->signature == process_sketch_signature &&
                  d->read(0, 64) == 0,
              "V2 clock fault lost diagnosis");
    }
}
void receiver(const std::vector<std::uint8_t> &image)
{
    Device d(image);
    d.frame(77, 500, 0xff);
    now = 0;
    d.cycle();
    check(d.resident->signature == process_receiver_signature && d.read(0, 64) == 0,
          "receiver initial output unsafe or stale mailbox accepted");
    d.frame(1, 500, 0xa5);
    d.cycle();
    check(d.status->frame_ack == 1 && d.read(0, 64) == 0xa5a5a5a5a5a5a5a5ULL, "wide frame not committed");
    check(d.outputs().back() == 0xa5, "last output byte was not committed");
    d.frame(2, 500, 0x5a, false);
    d.cycle();
    check(d.status->frame_ack == 1 && d.read(0, 64) == 0xa5a5a5a5a5a5a5a5ULL, "bad CRC altered output");
    now = 500;
    d.cycle();
    check(d.read(0, 64) == 0xa5a5a5a5a5a5a5a5ULL, "watchdog expired too early");
    now = 501;
    d.cycle();
    check(d.read(0, 64) == 0, "watchdog did not clear image");
    check(d.outputs().back() == 0, "watchdog did not clear last output byte");
    d.frame(2, 100, 0x5a);
    d.cycle();
    check(d.status->frame_ack == 2 && d.read(0, 64) == 0x5a5a5a5a5a5a5a5aULL, "receiver did not recover");
    d.resident->control_word = custom_program_stop;
    d.cycle();
    check(d.read(0, 64) == 0 && d.status->run_state == 0, "receiver pause failed");
}
} // namespace
int main(int argc, char **argv)
{
    try
    {
        check(argc == 3 || argc == 4, "usage: custom_process mixed.bin receiver.bin [receiver-capacity.bin]");
        mixed(load(argv[1]));
        receiver(load(argv[2]));
        if (argc == 4)
            receiver(load(argv[3]));
        std::cout << "Mixed numeric PDOs, exports, commands, logs, faults, restart and wide receiver watchdog passed "
                     "at distinct ARM bases.\n";
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
