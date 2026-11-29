#include <cx7000/arduino.hpp>
#include <cx7000/native_retain.hpp>
#ifdef CX7000_EXPERIMENTAL_NATIVE_WATCHDOG
#include <cx7000/native_exception.hpp>
#endif
#include <cx7000/native_services.hpp>
#include <cx7000/sketch_runtime.hpp>

#ifdef CX7000_RUNTIME_IO_RECEIVER
void setup() {}
void loop() {}
#endif

namespace
{
using namespace cx7000;
constexpr std::uint32_t prepared = 0x43585031U;
struct Context
{
    std::uint32_t inputs, outputs, now, input_count, output_count, clock;
    bool fault;
    SketchModuleHeader *header;
    SketchModuleExtension *extension;
    SketchResidentMemory *resident;
    std::uint8_t *area;
    ProcessRuntimeStatus *status;
    std::uint8_t *shadow;
    std::uint32_t last_frame_ms, frame_timeout;
    ProcessRetainMetadata *retain_metadata;
    bool retain_ready;
};
Context context;
constinit NativeRetain retained;
std::uint32_t mask(unsigned count) { return count >= 32 ? 0xffffffffU : (std::uint32_t{1} << count) - 1; }
bool range(std::uint32_t offset, std::uint32_t bytes, std::uint32_t extent)
{
    return offset <= extent && bytes <= extent - offset;
}
void bytes_copy(void *destination, const volatile void *source, unsigned bytes)
{
    auto *out = static_cast<std::uint8_t *>(destination);
    auto *in = static_cast<const volatile std::uint8_t *>(source);
    for (unsigned i = 0; i < bytes; ++i)
        out[i] = in[i];
}
void bytes_publish(volatile void *destination, const void *source, unsigned bytes)
{
    auto *out = static_cast<volatile std::uint8_t *>(destination);
    auto *in = static_cast<const std::uint8_t *>(source);
    for (unsigned i = 0; i < bytes; ++i)
        out[i] = in[i];
}
void zero(volatile void *destination, unsigned bytes)
{
    auto *out = static_cast<volatile std::uint8_t *>(destination);
    for (unsigned i = 0; i < bytes; ++i)
        out[i] = 0;
}
std::uint32_t clock_now()
{
    if (!context.clock)
        return 0;
    alignas(8) std::uint32_t stamp[2]{};
    reinterpret_cast<void (*)(std::uint32_t *)>(std::uintptr_t(context.clock | 1U))(stamp);
    return stamp[0];
}
void fault(ProcessFault reason)
{
    context.fault = true;
    if (context.status && context.status->fault == ProcessFault::none)
        context.status->fault = reason;
}
SketchModuleExtension *extension(SketchModuleHeader *h)
{
    if (h->reserved[2] != process_wire_version || h->reserved[1] != sizeof(SketchModuleExtension) ||
        !range(h->reserved[0], sizeof(SketchModuleExtension), h->image_bytes))
        return nullptr;
    return reinterpret_cast<SketchModuleExtension *>(reinterpret_cast<std::uint8_t *>(h) + h->reserved[0]);
}
bool valid(const SketchModuleHeader &h)
{
    constexpr char magic[] = "CX7MOD01";
    for (unsigned i = 0; i < 8; ++i)
        if (h.magic[i] != magic[i])
            return false;
    if (!(h.header_bytes == sizeof(h) && h.image_bytes <= sketch_module_max_bytes && h.entry_offset >= sizeof(h) &&
          h.entry_offset < h.data_offset && !(h.entry_offset & 1) && h.data_offset >= sizeof(h) &&
          !(h.data_offset & 3) && range(h.data_offset, h.data_bytes, h.image_bytes) &&
          h.bss_offset >= h.data_offset + h.data_bytes && !(h.bss_offset & 3) &&
          range(h.bss_offset, h.bss_bytes, h.image_bytes) && h.data_template_offset >= h.bss_offset + h.bss_bytes &&
          range(h.data_template_offset, h.data_bytes, h.image_bytes) &&
          h.relocations_offset >= h.data_template_offset + h.data_bytes && !(h.relocations_offset & 3) &&
          h.relocation_count <= h.image_bytes / 8 &&
          range(h.relocations_offset, h.relocation_count * 8, h.image_bytes) && !(h.constructors_offset & 3) &&
          h.constructors_offset >= h.data_offset && h.constructor_count <= h.data_bytes / 4 &&
          range(h.constructors_offset - h.data_offset, h.constructor_count * 4, h.data_bytes)))
        return false;
    if (!h.reserved[0] && !h.reserved[1] && !h.reserved[2])
        return h.input_count <= 32 && h.output_count <= 32;
    auto *e = extension(const_cast<SketchModuleHeader *>(&h));
    if (!e || e->magic != sketch_extension_magic || e->version != process_wire_version ||
        e->header_bytes != sizeof(*e) || static_cast<unsigned>(e->mode) > 1 ||
        e->input_address != process_image_input_address || e->output_address != process_image_output_address ||
        e->status_address != process_image_control_address || e->mailbox_address != process_mailbox_address ||
        e->input_bytes > process_image_capacity || e->output_bytes > process_image_capacity ||
        h.input_count > e->input_bytes * 8 || h.output_count > e->output_bytes * 8 ||
        e->export_count > process_variable_capacity || e->reserved || e->reserved2 ||
        e->retain_snapshot_address != process_retain_snapshot_address ||
        e->retain_metadata_address != process_retain_metadata_address || e->retain_flags || e->reserved3[0] ||
        e->reserved3[1] || e->reserved3[2] || e->budget_ms > 60000 ||
        (e->hard_watchdog_ms &&
         (!sketch_native_watchdog_available || !native_watchdog_ticks(e->hard_watchdog_ms, e->native_tick_100ns))))
        return false;
    if (e->retain_bytes)
    {
        if (e->mode != ProcessProgramMode::sketch || e->retain_bytes > retain_max_payload ||
            (e->retain_object_id & 0xffff0000U) != 0x03010000U || e->retain_offset % 32 ||
            e->retain_reservation_bytes < 128 || e->retain_reservation_bytes % 64 || e->retain_offset > 8192 ||
            e->retain_reservation_bytes > 8192 - e->retain_offset ||
            e->retain_bytes > e->retain_reservation_bytes / 2 - 32 || !e->retain_owner_id ||
            e->retain_request_offset < h.data_offset ||
            !range(e->retain_request_offset - h.data_offset, sizeof(SketchRetainRequest), h.data_bytes))
            return false;
        auto *request = reinterpret_cast<const SketchRetainRequest *>(reinterpret_cast<const std::uint8_t *>(&h) +
                                                                      e->retain_request_offset);
        if (request->magic != retain_request_magic || request->payload_bytes != e->retain_bytes ||
            request->owner_id != e->retain_owner_id || request->flags)
            return false;
    }
    else if (e->retain_object_id || e->retain_offset || e->retain_reservation_bytes || e->retain_owner_id ||
             e->retain_snapshot_crc || e->retain_request_offset)
        return false;
    const auto shadow_bytes = e->output_bytes * (e->mode == ProcessProgramMode::receiver ? 2U : 1U);
    return e->output_shadow_offset >= h.bss_offset &&
           range(e->output_shadow_offset - h.bss_offset, shadow_bytes, h.bss_bytes) &&
           (!e->export_count || (e->exports_offset >= h.data_offset &&
                                 range(e->exports_offset - h.data_offset, e->export_count * 16, h.data_bytes)));
}
bool initialize(SketchModuleHeader *header)
{
    auto *base = reinterpret_cast<std::uint8_t *>(header);
    const auto data_end = header->data_offset + header->data_bytes,
               program_end = header->bss_offset + header->bss_bytes;
    auto *relocations = reinterpret_cast<const SketchModuleRelocation *>(base + header->relocations_offset);
    for (unsigned i = 0; i < header->relocation_count; ++i)
    {
        const auto &r = relocations[i];
        if (r.site < sizeof(*header) || (r.site & 3) || !range(r.site, 4, data_end) || r.original > program_end)
            return false;
    }
    bytes_copy(base + header->data_offset, base + header->data_template_offset, header->data_bytes);
    zero(base + header->bss_offset, header->bss_bytes);
    for (unsigned i = 0; i < header->relocation_count; ++i)
        *reinterpret_cast<std::uint32_t *>(base + relocations[i].site) =
            reinterpret_cast<std::uintptr_t>(base) + relocations[i].original;
    return true;
}
unsigned scalar_bytes(unsigned scalar)
{
    return scalar <= 2 ? 1 : scalar <= 4 ? 2 : scalar <= 6 || scalar == 9 ? 4 : 8;
}
const SketchExportDescriptor *exported(unsigned index)
{
    return reinterpret_cast<const SketchExportDescriptor *>(reinterpret_cast<std::uint8_t *>(context.header) +
                                                            context.extension->exports_offset) +
           index;
}
std::uint64_t variable_read(const SketchExportDescriptor &d)
{
    std::uint64_t value = 0;
    bytes_copy(&value, d.address, scalar_bytes(d.scalar));
    return value;
}
void publish_variables()
{
    if (!context.extension)
        return;
    auto *records = reinterpret_cast<volatile ProcessVariableValue *>(context.area + process_variables_address);
    for (unsigned i = 0; i < context.extension->export_count; ++i)
    {
        auto &out = records[i];
        const auto &d = *exported(i);
        out.sequence = out.sequence + 1;
        out.scalar = d.scalar;
        out.flags = d.flags;
        out.value = variable_read(d);
        bool ended = false;
        for (unsigned n = 0; n < sizeof(out.name); ++n)
        {
            const char c = ended || n == sizeof(out.name) - 1 ? 0 : d.name[n];
            out.name[n] = c;
            if (!c)
                ended = true;
        }
        out.sequence = out.sequence + 1;
    }
}
NativeRetainReservation retain_reservation(std::uint32_t crc)
{
    auto *e = context.extension;
    return {e->retain_object_id, e->retain_offset, e->retain_reservation_bytes, e->retain_owner_id, crc};
}
void retain_failure(NativeRetainError error)
{
    if (context.retain_metadata)
    {
        auto &m = *context.retain_metadata;
        const bool publish = !(m.sequence & 1);
        if (publish)
        {
            m.sequence = (m.sequence + 1) | 1U;
            asm volatile("" ::: "memory");
        }
        m.native_error = static_cast<unsigned>(error);
        m.state = ProcessRetainState::fault;
        if (publish)
        {
            asm volatile("" ::: "memory");
            m.sequence = (m.sequence + 1) & ~1U;
        }
    }
    if (context.status)
        context.status->native_service_error = 0x10000U | static_cast<unsigned>(error);
    context.retain_ready = false;
    fault(ProcessFault::native_service);
}
void prepare_retain()
{
    auto *e = context.extension;
    auto &metadata = *context.retain_metadata;
    metadata.sequence = (metadata.sequence + 1) | 1U;
    asm volatile("" ::: "memory");
    zero(&metadata, offsetof(ProcessRetainMetadata, sequence));
    zero(reinterpret_cast<std::uint8_t *>(&metadata) + 16, sizeof(metadata) - 16);
    metadata.magic = process_retain_magic;
    metadata.version = process_retain_version;
    metadata.header_bytes = sizeof(metadata);
    metadata.physical_bytes = process_retain_physical_bytes;
    metadata.object_id = e->retain_object_id;
    metadata.reservation_offset = e->retain_offset;
    metadata.reservation_bytes = e->retain_reservation_bytes;
    metadata.payload_bytes = e->retain_bytes;
    metadata.owner_id = e->retain_owner_id;
    metadata.snapshot_address = process_retain_snapshot_address;
    auto *request = reinterpret_cast<const SketchRetainRequest *>(reinterpret_cast<std::uint8_t *>(context.header) +
                                                                  e->retain_request_offset);
    bytes_copy(metadata.identity, request->identity, sizeof(metadata.identity));
    NativeNovram reader;
    auto *raw = context.area + process_retain_snapshot_address;
    if (!reader.open(context.clock, e->retain_object_id) || !reader.read(0, raw, 8192))
        retain_failure(reader.error());
    else
    {
        auto crc = 0xffffffffU;
        for (unsigned i = 0; i < 8192; ++i)
            crc = process_crc_byte(crc, raw[i]);
        metadata.snapshot_crc = crc ^ 0xffffffffU;
        if (!retained.open(context.clock, retain_reservation(0)))
            retain_failure(retained.error());
        else
        {
            std::uint8_t probe = 0;
            if (retained.load(&probe, 1))
            {
                context.retain_ready = true;
                metadata.state = ProcessRetainState::ready;
            }
            else if (retained.error() == NativeRetainError::invalid_record)
            {
                bool all_zero = true, all_ff = true;
                for (unsigned i = 0; i < e->retain_reservation_bytes; ++i)
                {
                    const auto v = raw[e->retain_offset + i];
                    all_zero = all_zero && v == 0;
                    all_ff = all_ff && v == 0xff;
                }
                if (!all_zero && !all_ff)
                    retain_failure(NativeRetainError::foreign_data);
                else
                {
                    metadata.state = ProcessRetainState::awaiting_authorization;
                    metadata.native_error = static_cast<unsigned>(NativeRetainError::unreserved);
                }
            }
            else
                retain_failure(retained.error());
        }
    }
    asm volatile("" ::: "memory");
    metadata.sequence = (metadata.sequence + 1) & ~1U;
}
ProcessCommandResult authorize_retain(const ProcessRuntimeCommand &command)
{
    if (!context.retain_metadata)
        return ProcessCommandResult::unsupported;
    auto &m = *context.retain_metadata;
    if (m.state != ProcessRetainState::awaiting_authorization || command.index != m.reservation_offset ||
        command.scalar != m.reservation_bytes || command.value_low != m.owner_id || !command.value_high ||
        command.value_high != m.snapshot_crc)
        return ProcessCommandResult::value;
    m.sequence = (m.sequence + 1) | 1U;
    asm volatile("" ::: "memory");
    const std::uint8_t initial = 0;
    if (!retained.open(context.clock, retain_reservation(command.value_high)) || !retained.store(&initial, 1))
        retain_failure(retained.error());
    else
    {
        context.retain_ready = true;
        m.state = ProcessRetainState::ready;
        m.flags = 1;
        m.native_error = 0;
        context.status->native_service_error = 0;
    }
    asm volatile("" ::: "memory");
    m.sequence = (m.sequence + 1) & ~1U;
    return context.retain_ready ? ProcessCommandResult::ok : ProcessCommandResult::native_service;
}
void handle_command()
{
    auto *source = reinterpret_cast<volatile ProcessRuntimeCommand *>(context.area + process_command_address);
    ProcessRuntimeCommand cmd{};
    bytes_copy(&cmd, source, sizeof(cmd));
    auto &s = *context.status;
    if (!cmd.sequence || cmd.sequence == s.command_ack || source->sequence != cmd.sequence ||
        cmd.checksum != process_command_checksum(cmd))
        return;
    auto result = ProcessCommandResult::ok;
    if (cmd.boot_tag != context.header->boot_tag)
        result = ProcessCommandResult::stale;
    else if (cmd.operation == ProcessCommandKind::write_variable)
    {
        if (cmd.index >= context.extension->export_count)
            result = ProcessCommandResult::index;
        else
        {
            const auto &d = *exported(cmd.index);
            const std::uint64_t value = cmd.value_low | (std::uint64_t(cmd.value_high) << 32);
            const auto width = scalar_bytes(d.scalar);
            if (d.flags & process_variable_readonly)
                result = ProcessCommandResult::readonly;
            else if (cmd.scalar != d.scalar)
                result = ProcessCommandResult::scalar;
            else if ((d.scalar == 0 && value > 1) || (width < 8 && (value >> (width * 8))))
                result = ProcessCommandResult::value;
            else
                bytes_publish(const_cast<volatile void *>(d.address), &value, width);
        }
    }
    else if (cmd.operation == ProcessCommandKind::cycle_budget)
    {
        if (cmd.value_high || cmd.value_low > 60000)
            result = ProcessCommandResult::value;
        else
            s.budget_ms = cmd.value_low;
    }
    else if (cmd.operation == ProcessCommandKind::hard_watchdog)
    {
        if (!sketch_native_watchdog_available)
            result = ProcessCommandResult::unsupported;
        else if (cmd.value_high ||
                 (cmd.value_low && !native_watchdog_ticks(cmd.value_low, context.extension->native_tick_100ns)))
            result = ProcessCommandResult::value;
        else
            s.hard_watchdog_ms = cmd.value_low;
    }
    else if (cmd.operation == ProcessCommandKind::authorize_retain)
        result = authorize_retain(cmd);
    else if (cmd.operation == ProcessCommandKind::clear_log)
    {
        zero(context.area + process_log_address, process_log_capacity * sizeof(ProcessLogEntry));
        s.log_sequence = 0;
        s.log_overwrites = 0;
    }
    else
        result = ProcessCommandResult::unsupported;
    s.command_ack = cmd.sequence;
    s.command_result = result;
}
void receive_frame()
{
    auto &s = *context.status;
    auto *e = context.extension;
    auto *source = reinterpret_cast<volatile ProcessImageFrame *>(context.area + e->mailbox_address);
    ProcessImageFrame frame{};
    bytes_copy(&frame, source, sizeof(frame));
    if (frame.sequence && frame.sequence != s.frame_ack && frame.bytes == e->output_bytes && frame.timeout_ms >= 100 &&
        frame.timeout_ms <= 86400000)
    {
        auto *candidate = context.shadow + e->output_bytes;
        bytes_copy(candidate, reinterpret_cast<volatile std::uint8_t *>(source) + sizeof(frame), frame.bytes);
        if (source->sequence == frame.sequence && source->checksum == frame.checksum &&
            process_frame_checksum(frame.sequence, frame.timeout_ms, {candidate, frame.bytes}) == frame.checksum)
        {
            bytes_copy(context.shadow, candidate, frame.bytes);
            s.frame_ack = frame.sequence;
            context.last_frame_ms = context.now;
            // The acknowledged timeout is private to the runtime, never trusted from a later torn frame.
            context.frame_timeout = frame.timeout_ms;
        }
    }
    if (!s.frame_ack || context.now - context.last_frame_ms > context.frame_timeout)
        zero(context.shadow, e->output_bytes);
}
void run_user_cycle(void *)
{
    auto *memory = context.resident;
    auto *header = context.header;
    auto *ext = context.extension;
    if (memory->initialized != custom_program_initialized)
    {
        const auto base = reinterpret_cast<std::uintptr_t>(header);
        auto *constructors = reinterpret_cast<const std::uint32_t *>(base + header->constructors_offset);
        for (unsigned i = 0; i < header->constructor_count; ++i)
        {
            const auto address = constructors[i];
            if (!(address & 1) || address < base + sizeof(*header) || address >= base + header->data_offset)
            {
                fault(ProcessFault::module);
                break;
            }
            reinterpret_cast<void (*)()>(std::uintptr_t(address))();
        }
        if (!context.fault)
            setup();
        memory->initialized = custom_program_initialized;
        memory->cycles = 0;
        if (context.status)
            ++context.status->setup_count;
    }
    if (!context.fault)
    {
        if (ext && ext->mode == ProcessProgramMode::receiver)
            receive_frame();
        else
            loop();
    }
}
} // namespace

namespace cx7000::detail
{
std::uint32_t sketch_millis() { return clock_now(); }
std::uint64_t sketch_load(std::uint32_t bit, unsigned count, bool output)
{
    if (!context.extension)
    {
        if (count != 1 || bit >= 32 || bit >= (output ? context.output_count : context.input_count))
        {
            fault(ProcessFault::pin);
            return 0;
        }
        return ((output ? context.outputs : context.inputs) >> bit) & 1;
    }
    auto *e = context.extension;
    std::uint64_t value = 0;
    const auto *bytes = output ? context.shadow : context.area + e->input_address;
    if (!read_process_bits({bytes, output ? e->output_bytes : e->input_bytes}, bit, count, value))
        fault(ProcessFault::pin);
    return value;
}
void sketch_store(std::uint32_t bit, unsigned count, std::uint64_t value)
{
    if (!context.extension)
    {
        if (count != 1 || bit >= context.output_count || bit >= 32)
        {
            fault(ProcessFault::pin);
            return;
        }
        const auto b = std::uint32_t{1} << bit;
        context.outputs = value ? context.outputs | b : context.outputs & ~b;
        return;
    }
    if (!write_process_bits({context.shadow, context.extension->output_bytes}, bit, count, value))
        fault(ProcessFault::pin);
}
bool sketch_read(std::uint32_t slot, bool output) { return sketch_load(slot, 1, output) != 0; }
void sketch_write(std::uint32_t slot, bool value) { sketch_store(slot, 1, value); }
void sketch_invalid_value() { fault(ProcessFault::pin); }
void sketch_direction(bool output, bool requested)
{
    if (output != requested)
        fault(ProcessFault::direction);
}
std::uint32_t sketch_retain_capacity() { return context.extension ? context.extension->retain_bytes : 0; }
std::uint32_t sketch_retain_error()
{
    return context.retain_metadata ? context.retain_metadata->native_error
                                   : static_cast<unsigned>(NativeRetainError::unreserved);
}
bool sketch_retain_load(void *destination, std::uint32_t bytes, std::uint32_t offset)
{
    if (!context.retain_ready)
        return false;
    const auto capacity = sketch_retain_capacity();
    if (!destination || !bytes || offset >= capacity || bytes > capacity - offset)
    {
        retain_failure(NativeRetainError::invalid_range);
        return false;
    }
    if (!retained.load(destination, bytes, offset))
    {
        retain_failure(retained.error());
        return false;
    }
    return true;
}
bool sketch_retain_store(const void *source, std::uint32_t bytes, std::uint32_t offset)
{
    if (!context.retain_ready)
        return false;
    const auto capacity = sketch_retain_capacity();
    if (!source || !bytes || offset >= capacity || bytes > capacity - offset)
    {
        retain_failure(NativeRetainError::invalid_range);
        return false;
    }
    if (!retained.store(source, bytes, offset))
    {
        retain_failure(retained.error());
        return false;
    }
    return true;
}
ProcessRuntimeStatus sketch_diagnostics() { return context.status ? *context.status : ProcessRuntimeStatus{}; }
void sketch_log(const char *message, ProcessImageScalar scalar, std::uint64_t value, bool has_value)
{
    if (!context.status || !message)
        return;
    auto &s = *context.status;
    auto *ring = reinterpret_cast<volatile ProcessLogEntry *>(context.area + process_log_address);
    const auto sequence = s.log_sequence + 1;
    auto &out = ring[(sequence - 1) % process_log_capacity];
    out.sequence = 0;
    out.clock_ms = clock_now();
    out.scalar = static_cast<unsigned>(scalar);
    out.flags = has_value ? 1 : 0;
    out.value = value;
    bool ended = false;
    for (unsigned i = 0; i < sizeof(out.message); ++i)
    {
        const char c = ended || i == sizeof(out.message) - 1 ? 0 : message[i];
        out.message[i] = c;
        if (!c)
            ended = true;
    }
    out.sequence = sequence;
    s.log_sequence = sequence;
    if (sequence > process_log_capacity)
        ++s.log_overwrites;
}
} // namespace cx7000::detail

extern "C" __attribute__((section(".text.module_entry"))) void cx7000_module_entry(cx7000::SketchResidentMemory *memory,
                                                                                   cx7000::SketchModuleHeader *header)
{
    using namespace cx7000;
    if (!valid(*header))
    {
        // A previously running V2 module can still publish a useful diagnosis
        // using fixed, independently bounded addresses if its header is damaged.
        const bool prior_v2 =
            memory->signature == process_sketch_signature || memory->signature == process_receiver_signature;
        if (prior_v2)
        {
            auto *area = reinterpret_cast<std::uint8_t *>(memory) - 0x5e6a4;
            auto *status = reinterpret_cast<ProcessRuntimeStatus *>(area + process_image_control_address);
            status->snapshot_sequence = (status->snapshot_sequence + 1) | 1U;
            asm volatile("" ::: "memory");
            zero(area + process_image_output_address, process_image_capacity);
            zero(area + process_output_snapshot_address, process_image_capacity);
            status->fault = ProcessFault::module;
            status->run_state = 2;
            status->cycles = memory->cycles + 1;
            asm volatile("" ::: "memory");
            status->snapshot_sequence = (status->snapshot_sequence + 1) & ~1U;
            memory->cycles = memory->cycles + 1;
        }
        memory->physical_outputs = 0;
        if (!prior_v2)
            memory->signature = 0;
        memory->initialized = 0;
        memory->run_state = 2;
        return;
    }
    auto *ext = extension(header);
    const bool first = memory->initialized != custom_program_initialized && memory->initialized != prepared;
    const bool restart = memory->control_word == custom_program_restart;
    if ((first || restart) && context.header == header && context.retain_metadata)
        retained.close();
    if (ext && (first || restart))
        zero(reinterpret_cast<std::uint8_t *>(memory) - 0x5e6a4 + ext->output_address, ext->output_bytes);
    if ((first || restart) && !initialize(header))
    {
        memory->physical_outputs = 0;
        memory->signature = 0;
        memory->run_state = 2;
        return;
    }
    if (first || restart)
        memory->initialized = prepared;
    if (restart)
        memory->control_word = 0;
    context.header = header;
    context.extension = ext;
    context.resident = memory;
    context.clock = memory->clock_import;
    context.input_count = header->input_count;
    context.output_count = header->output_count;
    context.area = reinterpret_cast<std::uint8_t *>(memory) - 0x5e6a4;
    context.status = ext ? reinterpret_cast<ProcessRuntimeStatus *>(context.area + ext->status_address) : nullptr;
    context.shadow = ext ? reinterpret_cast<std::uint8_t *>(header) + ext->output_shadow_offset : nullptr;
    context.retain_metadata =
        ext && ext->retain_bytes
            ? reinterpret_cast<ProcessRetainMetadata *>(context.area + process_retain_metadata_address)
            : nullptr;
    if (ext && (first || restart))
    {
        context.status->snapshot_sequence = (context.status->snapshot_sequence + 1) | 1U;
        asm volatile("" ::: "memory");
        zero(context.status, offsetof(ProcessRuntimeStatus, snapshot_sequence));
        zero(reinterpret_cast<std::uint8_t *>(context.status) + 40, sizeof(*context.status) - 40);
        zero(context.area + process_command_address, sizeof(ProcessRuntimeCommand));
        zero(context.area + process_mailbox_address, sizeof(ProcessImageFrame));
        zero(context.area + process_variables_address, process_variable_capacity * sizeof(ProcessVariableValue));
        zero(context.area + process_log_address, process_log_capacity * sizeof(ProcessLogEntry));
        auto &s = *context.status;
        s.magic = process_wire_magic;
        s.version = process_wire_version;
        s.header_bytes = sizeof(s);
        s.boot_tag = header->boot_tag;
        s.mode = ext->mode;
        s.input_bytes = ext->input_bytes;
        s.output_bytes = ext->output_bytes;
        s.input_count = header->input_count;
        s.output_count = header->output_count;
        s.variable_count = ext->export_count;
        s.features = ext->features;
        s.program_bytes = header->image_bytes;
        s.budget_ms = ext->budget_ms;
        s.hard_watchdog_ms = ext->hard_watchdog_ms;
        if (context.retain_metadata)
            prepare_retain();
    }
    if (context.status)
    {
        context.status->snapshot_sequence = (context.status->snapshot_sequence + 1) | 1U;
        asm volatile("" ::: "memory");
    }
    context.now = clock_now();
    context.inputs = memory->physical_inputs & mask(header->input_count);
    if (!context.clock)
        fault(ProcessFault::clock);
    if (context.status)
    {
        context.status->clock_ms = context.now;
        context.status->control = memory->control_word;
        handle_command();
    }
    const bool stopped = memory->control_word == custom_program_stop;
    const bool retain_wait = context.retain_metadata && !context.retain_ready;
    const bool already_fault = context.status && context.status->fault != ProcessFault::none;
    const auto start = context.now;
    if (!stopped && !retain_wait && !context.fault && !already_fault)
    {
#ifdef CX7000_EXPERIMENTAL_NATIVE_WATCHDOG
        if (context.status && context.status->hard_watchdog_ms)
        {
            NativeExceptionScope scope;
            context.status->native_watchdog_active = 1;
            const auto result = scope.run(context.clock, context.status->hard_watchdog_ms, ext->native_tick_100ns,
                                          run_user_cycle, nullptr);
            context.status->native_watchdog_active = 0;
            if (result != NativeExceptionResult::completed)
            {
                context.status->native_service_error = 0x20000U | static_cast<unsigned>(result);
                fault(result == NativeExceptionResult::watchdog ? ProcessFault::cpu_watchdog
                                                                : ProcessFault::native_service);
                detail::sketch_log("native watchdog PC", ProcessImageScalar::u32, scope.info().interrupted_pc, true);
                detail::sketch_log("native scope stage", ProcessImageScalar::u32, scope.info().validation_stage, true);
            }
        }
        else
#endif
            run_user_cycle(nullptr);
    }
    if (context.status)
    {
        auto &s = *context.status;
        s.native_watchdog_active = 0;
        s.last_duration_ms = clock_now() - start;
        if (s.last_duration_ms > s.max_duration_ms)
            s.max_duration_ms = s.last_duration_ms;
        if (!stopped && s.budget_ms && s.last_duration_ms > s.budget_ms)
        {
            ++s.overruns;
            fault(ProcessFault::cycle_budget);
        }
    }
    const bool failed = context.fault || (context.status && context.status->fault != ProcessFault::none);
    if (ext)
    {
        if (stopped || retain_wait || failed)
            zero(context.area + ext->output_address, ext->output_bytes);
        else
            bytes_publish(context.area + ext->output_address, context.shadow, ext->output_bytes);
        memory->physical_outputs = 0;
        bytes_copy(const_cast<std::uint32_t *>(&memory->physical_outputs), context.area + ext->output_address,
                   ext->output_bytes < 4 ? ext->output_bytes : 4);
        bytes_copy(context.area + process_input_snapshot_address, context.area + ext->input_address, ext->input_bytes);
        bytes_copy(context.area + process_output_snapshot_address, context.area + ext->output_address,
                   ext->output_bytes);
        publish_variables();
    }
    else
        memory->physical_outputs = stopped || failed ? 0 : context.outputs & mask(header->output_count);
    memory->boot_tag = header->boot_tag;
    memory->signature =
        ext ? (ext->mode == ProcessProgramMode::receiver ? process_receiver_signature : process_sketch_signature)
            : (failed ? 0 : custom_program_signature);
    memory->run_state = failed ? 2 : stopped || retain_wait ? 0 : 1;
    memory->cycles = memory->cycles + 1;
    if (context.status)
    {
        context.status->run_state = memory->run_state;
        context.status->cycles = memory->cycles;
        asm volatile("" ::: "memory");
        context.status->snapshot_sequence = (context.status->snapshot_sequence + 1) & ~1U;
    }
    else if (failed && !context.clock)
        memory->initialized = 0;
}

// Freestanding sketches can use ordinary aggregate copies without a C library.
extern "C" __attribute__((optimize("no-tree-loop-distribute-patterns"))) void *
memcpy(void *destination, const void *source, std::size_t bytes)
{
    auto *out = static_cast<unsigned char *>(destination);
    const auto *in = static_cast<const unsigned char *>(source);
    for (std::size_t i = 0; i < bytes; ++i)
        out[i] = in[i];
    return destination;
}
extern "C" __attribute__((optimize("no-tree-loop-distribute-patterns"))) void *memset(void *destination, int value,
                                                                                      std::size_t bytes)
{
    auto *out = static_cast<unsigned char *>(destination);
    for (std::size_t i = 0; i < bytes; ++i)
        out[i] = static_cast<unsigned char>(value);
    return destination;
}
extern "C" __attribute__((optimize("no-tree-loop-distribute-patterns"))) void *
memmove(void *destination, const void *source, std::size_t bytes)
{
    auto *out = static_cast<unsigned char *>(destination);
    const auto *in = static_cast<const unsigned char *>(source);
    if (reinterpret_cast<std::uintptr_t>(out) < reinterpret_cast<std::uintptr_t>(in))
        for (std::size_t i = 0; i < bytes; ++i)
            out[i] = in[i];
    else
        for (std::size_t i = bytes; i; --i)
            out[i - 1] = in[i - 1];
    return destination;
}
extern "C" int memcmp(const void *first, const void *second, std::size_t bytes)
{
    const auto *a = static_cast<const unsigned char *>(first);
    const auto *b = static_cast<const unsigned char *>(second);
    for (std::size_t i = 0; i < bytes; ++i)
        if (a[i] != b[i])
            return int(a[i]) - int(b[i]);
    return 0;
}
extern "C" void __aeabi_memcpy(void *d, const void *s, std::size_t n) { memcpy(d, s, n); }
extern "C" void __aeabi_memcpy4(void *d, const void *s, std::size_t n) { memcpy(d, s, n); }
extern "C" void __aeabi_memcpy8(void *d, const void *s, std::size_t n) { memcpy(d, s, n); }
extern "C" void __aeabi_memmove(void *d, const void *s, std::size_t n) { memmove(d, s, n); }
extern "C" void __aeabi_memmove4(void *d, const void *s, std::size_t n) { memmove(d, s, n); }
extern "C" void __aeabi_memmove8(void *d, const void *s, std::size_t n) { memmove(d, s, n); }
extern "C" void __aeabi_memset(void *d, std::size_t n, int value) { memset(d, value, n); }
extern "C" void __aeabi_memset4(void *d, std::size_t n, int value) { memset(d, value, n); }
extern "C" void __aeabi_memset8(void *d, std::size_t n, int value) { memset(d, value, n); }
extern "C" void __aeabi_memclr(void *d, std::size_t n) { memset(d, 0, n); }
extern "C" void __aeabi_memclr4(void *d, std::size_t n) { memset(d, 0, n); }
extern "C" void __aeabi_memclr8(void *d, std::size_t n) { memset(d, 0, n); }
extern "C" int __cxa_atexit(void (*)(void *), void *, void *) { return 0; }
extern "C" int atexit(void (*)()) { return 0; }
extern "C" void __cxa_pure_virtual() { context.fault = true; }
extern "C" int __aeabi_idiv0(int value)
{
    context.fault = true;
    return value;
}
extern "C" long long __aeabi_ldiv0(long long value)
{
    context.fault = true;
    return value;
}
