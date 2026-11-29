#include <cx7000/native_retain.hpp>

#include <boost/crc.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using Error = cx7000::NativeRetainError;
using Reservation = cx7000::NativeRetainReservation;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

// Fault-injection transport for journal tests only. This is not a retain
// implementation or a substitute for testing the actual NOVRAM power cycle.
struct BlockDevice {
    std::array<unsigned char, 8192> data;
    std::size_t write_limit{std::numeric_limits<std::size_t>::max()};
    unsigned writes{};
    bool fail_reads{};

    BlockDevice() { data.fill(0xff); }
    std::uint32_t crc() const {
        boost::crc_32_type hash;
        hash.process_bytes(data.data(), data.size());
        return hash.checksum();
    }
    cx7000::detail::RetainStorage storage() {
        return {this,
            [](void* context, std::uint32_t offset, void* destination, std::uint32_t bytes) {
                auto& self = *static_cast<BlockDevice*>(context);
                if (self.fail_reads || offset > self.data.size() || bytes > self.data.size() - offset) return Error::io_failure;
                std::memcpy(destination, self.data.data() + offset, bytes);
                return Error::none;
            },
            [](void* context, std::uint32_t offset, const void* source, std::uint32_t bytes) {
                auto& self = *static_cast<BlockDevice*>(context);
                if (offset > self.data.size() || bytes > self.data.size() - offset) return Error::io_failure;
                ++self.writes;
                const auto count = std::min<std::size_t>(self.write_limit, bytes);
                std::memcpy(self.data.data() + offset, source, count);
                self.write_limit -= count;
                return count == bytes ? Error::none : Error::io_failure;
            }};
    }
};

void journal()
{
    using cx7000::detail::retain_load;
    cx7000::detail::RetainWorkspace workspace;
    const auto retain_store = [&](auto storage, auto reservation, const void* source,
                                  std::uint32_t bytes, std::uint32_t offset = 0) {
        return cx7000::detail::retain_store(storage, reservation, workspace, source, bytes, offset);
    };
    BlockDevice device;
    const Reservation full{0x03010030, 0, 8192, 0x12345678, device.crc()};
    const std::uint32_t initial = 0x12345678, replacement = 0xdeadbeef;
    std::uint32_t result = 0;
    check(retain_load(device.storage(), full, &result, 4) == Error::invalid_record, "Blank storage pretended to contain retained data");
    auto unreserved = full;
    unreserved.snapshot_crc = 0;
    check(retain_store(device.storage(), unreserved, &initial, 4) == Error::unreserved && !device.writes,
          "First write did not require a physical snapshot");
    unreserved.snapshot_crc = full.snapshot_crc ^ 1;
    check(retain_store(device.storage(), unreserved, &initial, 4) == Error::snapshot_mismatch && !device.writes,
          "Changed physical snapshot was accepted");
    check(retain_store(device.storage(), full, &initial, 4) == Error::none, "First transaction failed");
    check(retain_load(device.storage(), full, &result, 4) == Error::none && result == initial, "Initial retained value differs");
    const auto stable = device;
    check(retain_store(device.storage(), full, &replacement, 4) == Error::none, "Second transaction failed");
    check(retain_load(device.storage(), full, &result, 4) == Error::none && result == replacement, "Newest record was not selected");
    device.data[4096 + 32] ^= 1;
    check(retain_load(device.storage(), full, &result, 4) == Error::none && result == initial,
          "Corrupt newest record did not fall back to the previous committed value");

    auto foreign = full;
    foreign.owner_id++;
    const auto protected_bytes = device.data;
    const auto writes = device.writes;
    check(retain_store(device.storage(), foreign, &replacement, 4) == Error::foreign_data
          && device.data == protected_bytes && device.writes == writes, "Foreign owner data was overwritten");
    check(retain_load(device.storage(), foreign, &result, 4) == Error::foreign_data, "Foreign owner was silently loaded");

    // Interrupt every stage of invalidation, payload and final header writes.
    const std::array<unsigned, 17> interruptions{0, 1, 7, 8, 9, 32, 100, 2048, 4071, 4072, 4073, 4080, 4087, 4088, 4095, 4103, 4104};
    for (const auto limit : interruptions) {
        auto interrupted = stable;
        interrupted.write_limit = limit;
        const auto status = retain_store(interrupted.storage(), full, &replacement, 4);
        check((limit >= 4104 && status == Error::none) || (limit < 4104 && status == Error::io_failure),
              "Interrupted transaction reported success before commit");
        check(retain_load(interrupted.storage(), full, &result, 4) == Error::none
              && result == (limit >= 4104 ? replacement : initial), "Interrupted transaction lost the committed value");
        interrupted.write_limit = std::numeric_limits<std::size_t>::max();
        check(retain_store(interrupted.storage(), full, &replacement, 4) == Error::none,
              "A torn inactive slot prevented a later transaction");
    }

    BlockDevice small;
    small.data[0] = 0x51;
    small.data[8191] = 0x29;
    const Reservation region{0x03010030, 512, 1024, 42, small.crc()};
    const auto original = small.data;
    check(retain_store(small.storage(), region, &initial, 4, 7) == Error::none, "Subregion write failed");
    check(retain_load(small.storage(), region, &result, 4, 7) == Error::none && result == initial, "Subregion offset differs");
    check(std::equal(small.data.begin(), small.data.begin() + 512, original.begin())
          && std::equal(small.data.begin() + 1536, small.data.end(), original.begin() + 1536),
          "Retain changed bytes outside its reservation");
    check(retain_store(small.storage(), region, &initial, 4, 479) == Error::invalid_range, "Payload boundary was exceeded");
    auto invalid = region;
    invalid.offset++;
    check(retain_store(small.storage(), invalid, &initial, 4) == Error::invalid_range, "Unaligned physical reservation accepted");

    BlockDevice unknown;
    unknown.data[100] = 5;
    const auto unknown_bytes = unknown.data;
    auto unknown_reservation = full;
    unknown_reservation.snapshot_crc = unknown.crc();
    check(retain_store(unknown.storage(), unknown_reservation, &initial, 4) == Error::foreign_data
          && unknown.data == unknown_bytes && !unknown.writes, "Unformatted nonblank storage was destroyed");
    BlockDevice failed;
    failed.fail_reads = true;
    check(retain_store(failed.storage(), full, &initial, 4) == Error::io_failure && !failed.writes,
          "Read failure did not prevent a write");
}
}

int main()
{
    try {
        journal();
        cx7000::NativeNovram hardware;
        check(!hardware.open(0, 0x03010030), "Invalid native profile accepted");
        std::cout << "Retain ownership, CRC, partial-update and interrupted-commit tests passed (synthetic transport only)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
