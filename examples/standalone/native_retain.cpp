#include <cx7000/native_retain.hpp>
#include <cx7000/native_services.hpp>

#include <cstddef>

namespace cx7000 {
namespace {
constexpr std::uint32_t ram_begin = 0x70000000, ram_end = 0x72000000;
constexpr std::uint32_t physical_bytes = 8192;
#ifndef CX7000_NATIVE_RETAIN_TRANSPORT_MODEL
struct Guid { std::uint32_t a; std::uint16_t b, c; unsigned char d[8]; };
constexpr Guid object_iid{0x12, 0, 0, {0xe0, 0, 0, 0, 0, 0, 0, 0x64}};
constexpr Guid memory_iid{0x030100b0, 0, 0, {0xe0, 0, 0, 0, 0, 0, 0, 0x64}};

bool ram(std::uint32_t address, std::uint32_t bytes)
{
    return address >= ram_begin && address <= ram_end && bytes <= ram_end - address;
}
std::uint32_t word(std::uint32_t address)
{
    return *reinterpret_cast<const volatile std::uint32_t*>(std::uintptr_t(address));
}
std::uint32_t fingerprint(std::uint32_t address, unsigned bytes)
{
    const auto* data = reinterpret_cast<const volatile unsigned char*>(std::uintptr_t(address));
    std::uint32_t hash = 2166136261U;
    for (unsigned i = 0; i < bytes; ++i) hash = (hash ^ data[i]) * 16777619U;
    return hash;
}
bool code(std::uint32_t base, std::uint32_t address)
{
    return (address & 1U) && address >= base + 0x1000 && address < base + 0x344000;
}
void* pointer(std::uint32_t address) { return reinterpret_cast<void*>(std::uintptr_t(address)); }

using Release = std::uint32_t (*)(void*);
void release(std::uint32_t base, std::uint32_t object)
{
    if (object % 4 || !ram(object, 4)) return;
    const auto table = word(object);
    if (table % 4 || !ram(table, 12) || !code(base, word(table + 8))) return;
    reinterpret_cast<Release>(std::uintptr_t(word(table + 8)))(pointer(object));
}
bool property(std::uint32_t object, std::uint32_t key, void* destination, std::uint32_t bytes)
{
    using Get = std::uint32_t (*)(void*, std::uint32_t, std::uint32_t*, void**, std::uint32_t);
    auto size = bytes;
    auto* data = destination;
    return !reinterpret_cast<Get>(std::uintptr_t(word(word(object) + 0x28)))
        (pointer(object), key, &size, &data, 0) && size == bytes && data == destination;
}
#ifdef CX7000_EXPERIMENTAL_NATIVE_RETAIN_WRITES
bool physical_profile(std::uint32_t base)
{
    // These instruction windows contain no PE base-relocation fixups.
    return fingerprint(base + 0x160c64, 64) == 0x72e2b960U
        && fingerprint(base + 0x160d94, 64) == 0x727b5b2aU
        && fingerprint(base + 0x160824, 32) == 0x25b16292U
        && fingerprint(base + 0x160a2c, 32) == 0xc558a57cU
        && fingerprint(base + 0x15fd26, 16) == 0x65c9d86fU
        && fingerprint(base + 0x360f2, 16) == 0xb81a713cU;
}
detail::NativeSpiOps physical_ops(NativeNovramInfo& info)
{
    return {&info,
        [](void* context, std::uint32_t* cookie, std::uint32_t offset, std::uint32_t bytes) {
            auto& i = *static_cast<NativeNovramInfo*>(context);
            using Lock = std::uint32_t (*)(void*, std::uint32_t*, std::uint32_t, std::uint32_t);
            return reinterpret_cast<Lock>(std::uintptr_t(i.firmware_base + 0x160c65))
                (pointer(i.spi_object), cookie, offset, bytes);
        },
        [](void* context, std::uint32_t cookie) {
            auto& i = *static_cast<NativeNovramInfo*>(context);
            using Unlock = std::uint32_t (*)(void*, std::uint32_t);
            return reinterpret_cast<Unlock>(std::uintptr_t(i.firmware_base + 0x160d95))(pointer(i.spi_object), cookie);
        },
        [](void* context, std::uint32_t cookie, bool write, std::uint32_t offset, const void* source) {
            auto& i = *static_cast<NativeNovramInfo*>(context);
            using Start = std::uint32_t (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const void*);
            return reinterpret_cast<Start>(std::uintptr_t(i.firmware_base + 0x160825))
                (pointer(i.spi_object), cookie, write ? 8 : 6, offset, 32, source);
        },
        [](void* context, std::uint32_t cookie, bool write, std::uint32_t offset, void* destination) {
            auto& i = *static_cast<NativeNovramInfo*>(context);
            using Finish = std::uint32_t (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, void*);
            return reinterpret_cast<Finish>(std::uintptr_t(i.firmware_base + 0x160a2d))
                (pointer(i.spi_object), cookie, write ? 8 : 6, offset, 32, write ? nullptr : destination);
        },
        [](void* context) {
            auto& i = *static_cast<NativeNovramInfo*>(context);
            return reinterpret_cast<std::uint64_t (*)()>(std::uintptr_t(i.firmware_base + 0x360e3))();
        }, 4};
}
NativeRetainError physical_error(const detail::NativeSpiSession& session)
{
    if (session.quarantined()) return NativeRetainError::transport_quarantined;
    if (session.error() == detail::NativeSpiError::timeout) return NativeRetainError::transport_timeout;
    if (session.error() == detail::NativeSpiError::verification_failed) return NativeRetainError::verification_failed;
    return NativeRetainError::io_failure;
}
#endif
#endif
}

#ifndef CX7000_NATIVE_RETAIN_TRANSPORT_MODEL
bool NativeNovram::open(std::uint32_t clock_import, std::uint32_t object_id)
{
#ifdef CX7000_EXPERIMENTAL_NATIVE_RETAIN_WRITES
    if (physical_.quarantined()) return fail(NativeRetainError::transport_quarantined);
#endif
    close();
    info_ = {};
    if constexpr (sizeof(void*) != 4) return fail(NativeRetainError::invalid_profile);
    NativeCpuWatchdog profile;
    if (!profile.probe(clock_import)) return fail(NativeRetainError::invalid_profile);
    const auto base = profile.info().firmware_base;
    info_.firmware_base = base;
    info_.object_id = object_id;
    if ((object_id & 0xffff0000U) != 0x03010000U) return fail(NativeRetainError::invalid_object);
    if (fingerprint(base + 0x276e56, 26) != 0x34d48e04U
        || fingerprint(base + 0x158868, 72) != 0x83a7fc19U
        || fingerprint(base + 0x1588b0, 72) != 0x5d9423a1U) {
        return fail(NativeRetainError::invalid_profile);
    }
    using Resolve = std::uint32_t (*)(const char*, std::uint32_t*, std::uint32_t);
    std::uint32_t get_server = 0;
    info_.native_result = reinterpret_cast<Resolve>(std::uintptr_t(base + 0x276e57))
        ("FW_ObjMgr_GetTComObjectServer", &get_server, 0);
    if (info_.native_result || get_server != base + 0x26fc35) return fail(NativeRetainError::unavailable_service);
    std::uint32_t request[2]{};
    reinterpret_cast<void (*)(std::uint32_t*)>(std::uintptr_t(get_server))(request);
    const auto server = request[1];
    if (server % 4 || !ram(server, 4) || !ram(word(server), 0x2c)
        || !code(base, word(word(server) + 0x28))) return fail(NativeRetainError::unavailable_service);
    using Query = std::uint32_t (*)(void*, std::uint32_t, const Guid*, std::uint32_t*);
    const auto query = reinterpret_cast<Query>(std::uintptr_t(word(word(server) + 0x28)));
    std::uint32_t object = 0;
    info_.native_result = query(pointer(server), object_id, &object_iid, &object);
    if (info_.native_result || object % 4 || !ram(object, 0x1a4)) return fail(NativeRetainError::invalid_object);
    // Keep this reference until close(); reject every other device class.
    info_.object = object;
    if (word(object) != base + 0x364760) {
        close();
        return fail(NativeRetainError::invalid_device);
    }
    std::uint32_t window[2]{}, spi_id = 0;
    std::uint16_t slot = 0;
    if (!property(object, 0x03010062, window, sizeof(window)) || window[0] || window[1] != physical_bytes
        || !property(object, 0x03000007, &slot, sizeof(slot)) || slot != 11
        || !property(object, 0x03002040, &spi_id, sizeof(spi_id)) || !spi_id || spi_id == object_id) {
        close();
        return fail(NativeRetainError::invalid_device);
    }
    info_.spi_object_id = spi_id;
    std::uint32_t spi = 0;
    info_.native_result = query(pointer(server), spi_id, &object_iid, &spi);
    if (info_.native_result || spi % 4 || !ram(spi, 0x2b4)) {
        close();
        return fail(NativeRetainError::invalid_device);
    }
    info_.spi_object = spi;
    const bool valid_spi = word(spi) == base + 0x3652e0 && word(object + 0x60) == spi + 4
        && word(spi + 4) == base + 0x365350;
    const bool ready = valid_spi && word(object + 0x2c) == 8 && word(spi + 0x20) == 8
        && word(spi + 0x38) && ram(word(spi + 0x29c), physical_bytes);
    release(base, spi);
    if (!ready) {
        close();
        return fail(valid_spi ? NativeRetainError::not_ready : NativeRetainError::invalid_device);
    }
    info_.native_result = query(pointer(server), object_id, &memory_iid, &interface_);
    if (info_.native_result || interface_ != object + 12 || word(interface_) != base + 0x364800) {
        close();
        return fail(NativeRetainError::invalid_device);
    }
    info_.physical_bytes = physical_bytes;
#ifdef CX7000_EXPERIMENTAL_NATIVE_RETAIN_WRITES
    if (!physical_profile(base)) { close(); return fail(NativeRetainError::invalid_profile); }
    if (word(spi + 0x18) != server || word(spi + 0x2b0) != object_id) {
        close(); return fail(NativeRetainError::invalid_device);
    }
    // Resolve the firmware's ADI mapping without issuing a write, before using
    // range locks. This is the native read interface's own lazy initialization.
    reinterpret_cast<void (*)(void*)>(std::uintptr_t(base + 0x15fd27))(pointer(spi));
    const auto transport = word(spi + 0x2a4);
    const bool valid_transport = transport % 4 == 0 && ram(transport, 4) && ram(word(transport), 0x14)
        && code(base, word(word(transport) + 0xc)) && code(base, word(word(transport) + 0x10));
    const bool physical_ready = word(spi + 0x48) == 0x000a0402 && word(spi + 0x68) == 4
        && word(spi + 0x6c) == 1024 && word(spi + 0x60) == 256 && word(spi + 0x290) == physical_bytes
        && ram(word(spi + 0x40), 4 * 0x24) && ram(word(spi + 0x54), 0xc0)
        && ram(word(spi + 0x58), 1024) && ram(word(spi + 0x5c), 1024)
        && word(word(spi) + 0x5c) == base + 0x160c65 && word(word(spi) + 0x60) == base + 0x160d95
        && valid_transport;
    if (!physical_ready || !physical_.configure(physical_ops(info_))) {
        close(); return fail(NativeRetainError::invalid_device);
    }
#endif
    error_ = NativeRetainError::none;
    return true;
}

void NativeNovram::close()
{
#ifdef CX7000_EXPERIMENTAL_NATIVE_RETAIN_WRITES
    // Pin the object reference and cookie while hardware may still complete.
    // Releasing an object or recycling its slot is not a cancellation protocol.
    if (physical_.quarantined()) { error_ = NativeRetainError::transport_quarantined; return; }
#endif
    if (interface_) {
        release(info_.firmware_base, interface_);
        interface_ = 0;
    }
    if (info_.object) {
        release(info_.firmware_base, info_.object);
        info_.object = 0;
    }
    info_.physical_bytes = 0;
}

bool NativeNovram::read(std::uint32_t offset, void* destination, std::uint32_t bytes)
{
    if (!interface_) return fail(NativeRetainError::not_ready);
    if (!destination || !bytes || offset >= physical_bytes || bytes > physical_bytes - offset) {
        return fail(NativeRetainError::invalid_range);
    }
#ifdef CX7000_EXPERIMENTAL_NATIVE_RETAIN_WRITES
    const auto ok = physical_.read(offset, destination, bytes);
    info_.native_result = physical_.native_result();
    if (!ok) return fail(physical_error(physical_));
#else
    // The public firmware read sees only a cache. Do not label that data as a
    // verified physical backup in the ordinary installer/runtime workflow.
    return fail(NativeRetainError::persistence_unverified);
#endif
    error_ = NativeRetainError::none;
    return true;
}

bool NativeNovram::write(std::uint32_t offset, const void* source, std::uint32_t bytes)
{
    if (!interface_) return fail(NativeRetainError::not_ready);
    if (!source || !bytes || offset >= physical_bytes || bytes > physical_bytes - offset) {
        return fail(NativeRetainError::invalid_range);
    }
#ifndef CX7000_EXPERIMENTAL_NATIVE_RETAIN_WRITES
    // The firmware API can return success after updating only its RAM cache.
    // Enable solely in isolated, explicitly authorized persistence HIL probes.
    return fail(NativeRetainError::persistence_unverified);
#else
    const auto ok = physical_.write(offset, source, bytes);
    info_.native_result = physical_.native_result();
    if (!ok) return fail(physical_error(physical_));
    error_ = NativeRetainError::none;
    return true;
#endif
}
bool NativeNovram::recover_transport()
{
#ifdef CX7000_EXPERIMENTAL_NATIVE_RETAIN_WRITES
    const auto ok = physical_.drain();
    info_.native_result = physical_.native_result();
    if (!ok) return fail(physical_error(physical_));
#endif
    error_ = NativeRetainError::none;
    return true;
}
#endif

namespace {
constexpr std::uint32_t header_bytes = 32, max_payload = physical_bytes / 2 - header_bytes;
constexpr std::uint32_t magic0 = 0x54525843, magic1 = 0x3130304e, format = 0x00200001;
class RetainTransport {
public:
    explicit RetainTransport(detail::RetainStorage storage) : storage_(storage) {}
    bool read(std::uint32_t offset, void* data, std::uint32_t bytes) {
        error_ = storage_.read ? storage_.read(storage_.context, offset, data, bytes) : NativeRetainError::io_failure;
        return error_ == NativeRetainError::none;
    }
    bool write(std::uint32_t offset, const void* data, std::uint32_t bytes) {
        error_ = storage_.write ? storage_.write(storage_.context, offset, data, bytes) : NativeRetainError::io_failure;
        return error_ == NativeRetainError::none;
    }
    NativeRetainError error() const { return error_; }
private:
    detail::RetainStorage storage_;
    NativeRetainError error_{};
};
std::uint32_t journal_capacity(NativeRetainReservation reservation)
{
    if (!reservation.owner_id || reservation.offset % 32 || reservation.bytes % 64
        || reservation.bytes < 128 || reservation.offset > physical_bytes
        || reservation.bytes > physical_bytes - reservation.offset) return 0;
    return reservation.bytes / 2 - header_bytes;
}


std::uint32_t crc_bytes(std::uint32_t crc, const unsigned char* bytes, std::uint32_t size)
{
    for (std::uint32_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = crc & 1 ? (crc >> 1) ^ 0xedb88320U : crc >> 1;
    }
    return crc;
}
std::uint32_t crc(const void* bytes, std::uint32_t size)
{
    return crc_bytes(0xffffffffU, static_cast<const unsigned char*>(bytes), size) ^ 0xffffffffU;
}
struct Record {
    std::uint32_t fields[8]{};
    bool valid{}, foreign{};
};
bool physical_crc(RetainTransport& device, std::uint32_t offset, std::uint32_t size, std::uint32_t& result,
                  bool* blank = nullptr)
{
    unsigned char block[256];
    auto value = 0xffffffffU;
    bool all_zero = true, all_ff = true;
    while (size) {
        const auto count = size < sizeof(block) ? size : static_cast<std::uint32_t>(sizeof(block));
        if (!device.read(offset, block, count)) return false;
        value = crc_bytes(value, block, count);
        for (unsigned i = 0; i < count; ++i) {
            all_zero = all_zero && block[i] == 0;
            all_ff = all_ff && block[i] == 0xff;
        }
        offset += count;
        size -= count;
    }
    result = value ^ 0xffffffffU;
    if (blank) *blank = all_zero || all_ff;
    return true;
}
bool record(RetainTransport& device, std::uint32_t offset, std::uint32_t capacity,
            std::uint32_t owner, Record& result)
{
    if (!device.read(offset, result.fields, header_bytes)) return false;
    const auto* f = result.fields;
    if (f[0] != magic0 || f[1] != magic1 || f[2] != format || f[5] != capacity
        || f[7] != crc(f, header_bytes - 4)) return true;
    result.foreign = f[3] != owner;
    if (result.foreign) return true;
    std::uint32_t value = 0;
    if (!physical_crc(device, offset + header_bytes, capacity, value)) return false;
    result.valid = value == f[6];
    return true;
}
int latest(const Record (&records)[2])
{
    if (!records[0].valid) return records[1].valid ? 1 : -1;
    if (!records[1].valid) return 0;
    const auto difference = records[1].fields[4] - records[0].fields[4];
    return difference && difference < 0x80000000U ? 1 : 0;
}
}

bool NativeRetain::open(std::uint32_t clock_import, NativeRetainReservation reservation)
{
    close();
    reservation_ = {};
    if (!reservation.owner_id || reservation.offset % 32 || reservation.bytes % 64
        || reservation.bytes < 128 || reservation.offset > physical_bytes
        || reservation.bytes > physical_bytes - reservation.offset) return fail(NativeRetainError::invalid_range);
    if (!device_.open(clock_import, reservation.object_id)) return fail(device_.error());
    reservation_ = reservation;
    error_ = NativeRetainError::none;
    return true;
}

std::uint32_t NativeRetain::capacity() const
{
    return device_.info().physical_bytes && reservation_.bytes >= 128 ? reservation_.bytes / 2 - header_bytes : 0;
}

detail::RetainStorage NativeRetain::storage()
{
    return {&device_,
        [](void* context, std::uint32_t offset, void* data, std::uint32_t bytes) {
            auto& device = *static_cast<NativeNovram*>(context);
            return device.read(offset, data, bytes) ? NativeRetainError::none : device.error();
        },
        [](void* context, std::uint32_t offset, const void* data, std::uint32_t bytes) {
            auto& device = *static_cast<NativeNovram*>(context);
            return device.write(offset, data, bytes) ? NativeRetainError::none : device.error();
        }};
}
bool NativeRetain::load(void* destination, std::uint32_t bytes, std::uint32_t offset)
{
    if (!capacity()) return fail(NativeRetainError::not_ready);
    error_ = detail::retain_load(storage(), reservation_, destination, bytes, offset);
    return error_ == NativeRetainError::none;
}
bool NativeRetain::store(const void* source, std::uint32_t bytes, std::uint32_t offset)
{
    if (!capacity()) return fail(NativeRetainError::not_ready);
    error_ = detail::retain_store(storage(), reservation_, workspace_, source, bytes, offset);
    return error_ == NativeRetainError::none;
}

NativeRetainError detail::retain_load(RetainStorage storage, NativeRetainReservation reservation, void* destination, std::uint32_t bytes, std::uint32_t offset)
{
    const auto capacity = journal_capacity(reservation);
    RetainTransport device_(storage);
    if (!destination || !bytes || offset >= capacity || bytes > capacity - offset) return NativeRetainError::invalid_range;
    Record records[2];
    const auto half = reservation.bytes / 2;
    for (unsigned i = 0; i < 2; ++i) {
        if (!record(device_, reservation.offset + i * half, capacity, reservation.owner_id, records[i])) {
            return device_.error();
        }
    }
    if (records[0].foreign || records[1].foreign) return NativeRetainError::foreign_data;
    const auto selected = latest(records);
    if (selected < 0) return NativeRetainError::invalid_record;
    if (!device_.read(reservation.offset + selected * half + header_bytes + offset, destination, bytes)) {
        return device_.error();
    }
    return NativeRetainError::none;
}

NativeRetainError detail::retain_store(RetainStorage storage, NativeRetainReservation reservation,
    RetainWorkspace& workspace, const void* source, std::uint32_t bytes, std::uint32_t offset)
{
    const auto capacity = journal_capacity(reservation);
    RetainTransport device_(storage);
    if (!source || !bytes || offset >= capacity || bytes > capacity - offset || capacity > max_payload) {
        return NativeRetainError::invalid_range;
    }
    Record records[2];
    const auto half = reservation.bytes / 2;
    for (unsigned i = 0; i < 2; ++i) {
        if (!record(device_, reservation.offset + i * half, capacity, reservation.owner_id, records[i])) {
            return device_.error();
        }
    }
    if (records[0].foreign || records[1].foreign) return NativeRetainError::foreign_data;
    const auto selected = latest(records);
    auto& payload = workspace.payload;
    for (unsigned i = 0; i < capacity; ++i) payload[i] = 0;
    if (selected >= 0) {
        if (!device_.read(reservation.offset + selected * half + header_bytes, payload, capacity)) {
            return device_.error();
        }
    } else {
        std::uint32_t value;
        bool blank;
        if (!physical_crc(device_, reservation.offset, reservation.bytes, value, &blank)) return device_.error();
        if (!blank) return NativeRetainError::foreign_data;
        if (!reservation.snapshot_crc) return NativeRetainError::unreserved;
        if (!physical_crc(device_, 0, physical_bytes, value)) return device_.error();
        if (value != reservation.snapshot_crc) return NativeRetainError::snapshot_mismatch;
    }
    const auto* input = static_cast<const unsigned char*>(source);
    for (unsigned i = 0; i < bytes; ++i) payload[offset + i] = input[i];
    const auto target = selected == 0 ? 1U : 0U;
    const auto address = reservation.offset + target * half;
    std::uint32_t header[8]{magic0, magic1, format, reservation.owner_id,
        selected < 0 ? 1U : records[selected].fields[4] + 1U, capacity, crc(payload, capacity), 0};
    header[7] = crc(header, header_bytes - 4);
    const std::uint32_t invalid_magic[2]{};
    if (!device_.write(address, invalid_magic, sizeof(invalid_magic))
        || !device_.write(address + header_bytes, payload, capacity)
        || !device_.write(address, header, sizeof(header))) return device_.error();
    Record verify;
    if (!record(device_, address, capacity, reservation.owner_id, verify)) return device_.error();
    if (!verify.valid || verify.fields[4] != header[4]) return NativeRetainError::verification_failed;
    return NativeRetainError::none;
}

}
