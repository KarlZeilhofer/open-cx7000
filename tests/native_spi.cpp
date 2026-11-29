#include <cx7000/native_spi.hpp>
#include <array>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using cx7000::detail::NativeSpiSession;
using Error = cx7000::detail::NativeSpiError;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
// A media/response model, intentionally independent of the production binding.
// Its cache is separate so cached success cannot satisfy physical readback.
struct Spi {
    std::array<unsigned char, 8192> media{}, cache{};
    std::array<unsigned char, 32> command{};
    unsigned lock_error{}, start_error{}, finish_error{}, release_error{};
    unsigned returned_cookie{2}, calls{}, starts{}, finishes{}, releases{}, busy{2};
    unsigned pending_busy{}, offset{}, lock_start{}, lock_end{};
    bool locked{}, pending{}, writing{}, discard_write{}, freeze_clock{};
    std::uint64_t tick{};
    cx7000::detail::NativeSpiOps ops() {
        return {this,
            [](void* c, std::uint32_t* cookie, std::uint32_t offset, std::uint32_t bytes) -> std::uint32_t {
                auto& s = *static_cast<Spi*>(c); ++s.calls;
                check(!s.locked, "Nested range lock");
                if (s.lock_error && s.returned_cookie == 0xffffffffU) return s.lock_error;
                s.locked = true; s.lock_start = offset; s.lock_end = offset + bytes; *cookie = s.returned_cookie;
                return s.lock_error;
            },
            [](void* c, std::uint32_t cookie) -> std::uint32_t {
                auto& s = *static_cast<Spi*>(c); ++s.calls; ++s.releases;
                check(cookie == s.returned_cookie && s.locked && !s.pending, "Wrong cookie released or command still pending");
                if (s.release_error) return s.release_error;
                s.locked = false; return 0;
            },
            [](void* c, std::uint32_t cookie, bool write, std::uint32_t offset, const void* source) -> std::uint32_t {
                auto& s = *static_cast<Spi*>(c); ++s.calls; ++s.starts;
                check(s.locked && cookie == s.returned_cookie && !s.pending && offset % 32 == 0
                    && offset >= s.lock_start && offset + 32 <= s.lock_end, "Transaction escaped its owned range");
                s.pending = true; s.writing = write; s.offset = offset; s.pending_busy = s.busy;
                if (write) {
                    check(source, "Missing write payload"); std::memcpy(s.command.data(), source, 32);
                    std::memcpy(s.cache.data() + offset, source, 32);
                }
                return s.start_error;
            },
            [](void* c, std::uint32_t cookie, bool write, std::uint32_t offset, void* output) -> std::uint32_t {
                auto& s = *static_cast<Spi*>(c); ++s.calls; ++s.finishes;
                check(s.pending && s.locked && cookie == s.returned_cookie && write == s.writing && offset == s.offset,
                      "Completion polled another command");
                if (s.pending_busy) { --s.pending_busy; return 0x203; }
                s.pending = false;
                if (s.finish_error) return s.finish_error;
                if (write && !s.discard_write) std::memcpy(s.media.data() + s.offset, s.command.data(), 32);
                if (!write) std::memcpy(output, s.media.data() + s.offset, 32);
                return 0;
            },
            [](void* c) -> std::uint64_t {
                auto& s = *static_cast<Spi*>(c); if (!s.freeze_clock) s.tick += 100;
                return s.tick;
            }, 4};
    }
};
void success()
{
    Spi spi; NativeSpiSession session; check(session.configure(spi.ops()), "Cannot configure SPI model");
    for (unsigned i = 0; i < spi.media.size(); ++i) spi.media[i] = static_cast<unsigned char>(i * 13);
    const auto original = spi.media;
    const std::array<unsigned char, 37> update{1, 2, 3, 4, 5};
    check(session.write(19, update.data(), update.size()) && !session.quarantined() && !spi.locked,
          "Asynchronous partial-block write failed");
    check(std::equal(update.begin(), update.end(), spi.media.begin() + 19)
        && std::equal(original.begin(), original.begin() + 19, spi.media.begin())
        && std::equal(original.begin() + 56, original.end(), spi.media.begin() + 56), "RMW changed outside bytes");
    std::array<unsigned char, 8192> read{};
    check(session.read(0, read.data(), read.size()) && read == spi.media, "Full physical read failed");
    check(spi.starts == 6 + 256 && spi.releases == 2, "Unexpected transaction count or cookie release");
    check(!session.read(8191, read.data(), 2) && !session.quarantined(), "Out-of-range request acquired a lock");
    check(!session.write(0, nullptr, 1) && session.error() == Error::invalid_range, "Null source was accepted");
}
void failures()
{
    std::array<unsigned char, 32> value{}; value[0] = 42;
    {
        Spi spi; NativeSpiSession session; spi.lock_error = 0x123; spi.returned_cookie = 0xffffffffU;
        session.configure(spi.ops());
        check(!session.write(0, value.data(), 32) && session.error() == Error::lock_failed
            && session.native_result() == 0x123 && !session.quarantined() && !spi.starts,
            "Lock failure was hidden");
    }
    {
        Spi spi; NativeSpiSession session; spi.lock_error = 0x124; session.configure(spi.ops());
        check(!session.read(0, value.data(), 32) && session.quarantined() && !spi.starts,
            "Failed lock with returned cookie was abandoned");
        check(session.drain() && !spi.locked && !spi.starts, "Returned lock cookie could not be released");
    }
    {
        Spi spi; NativeSpiSession session; spi.returned_cookie = 9; session.configure(spi.ops());
        check(!session.read(0, value.data(), 32) && session.error() == Error::invalid_cookie
            && session.quarantined() && !session.drain() && !spi.releases, "Invalid cookie was used or recycled");
    }
    {
        Spi spi; NativeSpiSession session; spi.start_error = 0x125; session.configure(spi.ops());
        check(!session.write(0, value.data(), 32) && session.error() == Error::start_failed
            && session.quarantined() && spi.releases == 0, "Uncertain start failure released a pending cookie");
        const auto starts = spi.starts;
        check(!session.read(64, value.data(), 32) && session.error() == Error::quarantined && spi.starts == starts,
              "Quarantine permitted a new transaction");
        check(!session.configure(spi.ops()) && session.quarantined(), "Reconfigure discarded a pending cookie");
        check(session.drain() && !spi.locked && spi.starts == starts && spi.media[0] == 42,
              "Late completion was not drained, or drain resumed the interrupted write");
    }
    {
        Spi spi; NativeSpiSession session; spi.busy = 10; spi.freeze_clock = true; session.configure(spi.ops());
        check(!session.write(0, value.data(), 32, 1, 4) && session.error() == Error::timeout
            && session.quarantined() && spi.finishes == 3 && !spi.releases, "Frozen clock evaded poll bound");
        check(!session.drain(1, 2) && session.quarantined() && !spi.releases, "Early drain released pending hardware");
        const auto starts = spi.starts;
        check(session.drain(1, 20) && !session.quarantined() && spi.starts == starts && spi.releases == 1,
              "Late completion did not release the original cookie exactly once");
    }
    {
        Spi spi; NativeSpiSession session; spi.busy = 1000; session.configure(spi.ops());
        check(!session.write(0, value.data(), 32, 1, 50000) && session.error() == Error::timeout
            && session.quarantined() && spi.finishes < 100 && !spi.releases,
            "Native clock deadline did not stop polling before the larger poll allowance");
        spi.pending_busy = 0;
        check(session.drain() && !session.quarantined(), "Clock-expired transaction could not be drained later");
    }
    {
        Spi spi; NativeSpiSession session; spi.finish_error = 0x126; session.configure(spi.ops());
        check(!session.write(0, value.data(), 32) && session.error() == Error::completion_failed
            && session.native_result() == 0x126 && !session.quarantined() && spi.releases == 1,
            "Terminal completion error was hidden or failed to release the completed slot");
    }
    {
        Spi spi; NativeSpiSession session; spi.release_error = 0x127; session.configure(spi.ops());
        check(!session.read(0, value.data(), 32) && session.error() == Error::release_failed
            && session.quarantined(), "Release failure was hidden");
        const auto starts = spi.starts; spi.release_error = 0;
        check(session.drain() && spi.starts == starts && !spi.locked, "Release-only recovery started hardware I/O");
    }
    {
        Spi spi; NativeSpiSession session; spi.discard_write = true; session.configure(spi.ops()); value[0] = 42;
        check(!session.write(0, value.data(), 32) && session.error() == Error::verification_failed
            && spi.cache[0] == 42 && spi.media[0] == 0 && !session.quarantined(),
            "Matching RAM cache incorrectly proved a physical write");
    }
    {
        Spi spi; NativeSpiSession session; spi.busy = 0; session.configure(spi.ops());
        std::array<unsigned char, 64> output{};
        check(!session.read(0, output.data(), 64, 100, 2) && session.error() == Error::timeout
            && !session.quarantined() && spi.starts == 1 && spi.releases == 1,
            "Pre-start budget exhaustion leaked an idle lock");
    }
}
}
int main()
{
    try { success(); failures(); std::cout << "Bounded SPI async/quarantine/readback model tests passed\n"; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
