#pragma once

#include <cstdint>
#include "cx7000/native_spi.hpp"

namespace cx7000 {

enum class NativeRetainError : std::uint32_t {
    none, invalid_profile, unavailable_service, invalid_object, invalid_device,
    not_ready, invalid_range, io_failure, unreserved, foreign_data, invalid_record,
    snapshot_mismatch, verification_failed, persistence_unverified,
    transport_timeout, transport_quarantined
};

struct NativeNovramInfo {
    std::uint32_t firmware_base{}, object_id{}, object{}, spi_object_id{}, spi_object{};
    std::uint32_t physical_bytes{}, native_result{};
};

// Firmware binding for the CX7000 SPI-backed NOV-DP-RAM device. Normal builds
// refuse reads/writes pending physical HIL verification. Experimental reads
// bypass the native public cache; they are not a verified persistence claim.
class NativeNovram {
public:
    NativeNovram() = default;
    ~NativeNovram() { close(); }
    NativeNovram(const NativeNovram&) = delete;
    NativeNovram& operator=(const NativeNovram&) = delete;

    bool open(std::uint32_t clock_import, std::uint32_t object_id);
    void close();
    bool read(std::uint32_t offset, void* destination, std::uint32_t bytes);
    bool recover_transport();
    NativeRetainError error() const { return error_; }
    const NativeNovramInfo& info() const { return info_; }

private:
    friend class NativeRetain;
    bool write(std::uint32_t offset, const void* source, std::uint32_t bytes);
    bool fail(NativeRetainError error) { error_ = error; return false; }
    NativeNovramInfo info_{};
    NativeRetainError error_{};
    std::uint32_t interface_{};
    detail::NativeSpiSession physical_{};
};

struct NativeRetainReservation {
    std::uint32_t object_id{}, offset{}, bytes{}, owner_id{}, snapshot_crc{};
};
static_assert(sizeof(NativeRetainReservation) == 20);

namespace detail {
// Transport boundary for testing power interruption and ownership rules. The
// production binding always uses NativeNovram; this supplies no RAM fallback.
struct RetainStorage {
    void* context;
    NativeRetainError (*read)(void*, std::uint32_t, void*, std::uint32_t);
    NativeRetainError (*write)(void*, std::uint32_t, const void*, std::uint32_t);
};
struct RetainWorkspace { unsigned char payload[4064]; };
NativeRetainError retain_load(RetainStorage storage, NativeRetainReservation reservation,
                             void* destination, std::uint32_t bytes, std::uint32_t offset = 0);
NativeRetainError retain_store(RetainStorage storage, NativeRetainReservation reservation,
                              RetainWorkspace& workspace, const void* source,
                              std::uint32_t bytes, std::uint32_t offset = 0);
}

// A reservation owns two equal physical slots. Each has a 32-byte versioned
// header and CRC. The largest 8192-byte reservation therefore stores 4064
// payload bytes. Foreign records and nonblank unformatted data are preserved.
// snapshot_crc is the CRC32 of the complete 8192-byte physical backup, saved
// and verified by the installer before it permits first-time initialization.
class NativeRetain {
public:
    bool open(std::uint32_t clock_import, NativeRetainReservation reservation);
    void close() { device_.close(); }
    std::uint32_t capacity() const;
    bool load(void* destination, std::uint32_t bytes, std::uint32_t offset = 0);
    bool store(const void* source, std::uint32_t bytes, std::uint32_t offset = 0);
    bool recover_transport() {
        if (!device_.recover_transport()) return fail(device_.error());
        error_ = NativeRetainError::none;
        return true;
    }
    NativeRetainError error() const { return error_; }
    const NativeNovramInfo& info() const { return device_.info(); }

private:
    detail::RetainStorage storage();
    bool fail(NativeRetainError error) { error_ = error; return false; }
    NativeNovram device_;
    NativeRetainReservation reservation_{};
    NativeRetainError error_{};
    // Resident module storage, keeping large journal payloads off the PLC stack.
    detail::RetainWorkspace workspace_{};
};

}
