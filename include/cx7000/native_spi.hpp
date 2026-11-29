#pragma once
#include <cstdint>

namespace cx7000::detail {
enum class NativeSpiError : std::uint32_t {
    none, unavailable, invalid_range, lock_failed, start_failed, completion_failed,
    timeout, quarantined, release_failed, verification_failed, invalid_cookie
};
// Independent transport boundary for fault injection. Hardware binding supplies
// firmware-validated callbacks; no simulated storage is used by normal builds.
struct NativeSpiOps {
    void* context{};
    std::uint32_t (*lock)(void*, std::uint32_t*, std::uint32_t, std::uint32_t){};
    std::uint32_t (*release)(void*, std::uint32_t){};
    std::uint32_t (*start)(void*, std::uint32_t, bool, std::uint32_t, const void*){};
    std::uint32_t (*finish)(void*, std::uint32_t, bool, std::uint32_t, void*){};
    std::uint64_t (*clock)(void*){};
    std::uint32_t cookies{};
};
class NativeSpiSession {
public:
    bool configure(NativeSpiOps ops);
    bool read(std::uint32_t offset, void* destination, std::uint32_t bytes,
              std::uint32_t timeout_ms = 250, std::uint32_t max_polls = 65536);
    bool write(std::uint32_t offset, const void* source, std::uint32_t bytes,
               std::uint32_t timeout_ms = 250, std::uint32_t max_polls = 65536);
    // Only drains the outstanding transaction and releases its original lock.
    // It never resumes an interrupted write or starts a new media transaction.
    bool drain(std::uint32_t timeout_ms = 5, std::uint32_t max_polls = 4096);
    bool quarantined() const { return held_; }
    NativeSpiError error() const { return error_; }
    std::uint32_t native_result() const { return native_result_; }
    std::uint32_t cookie() const { return cookie_; }

private:
    bool begin(std::uint32_t offset, std::uint32_t bytes, std::uint32_t timeout_ms, std::uint32_t max_polls);
    bool transfer(bool write, std::uint32_t offset, const void* source = nullptr);
    bool complete();
    bool release();
    bool expired();
    bool fail(NativeSpiError error) { error_ = error; return false; }
    NativeSpiOps ops_{};
    NativeSpiError error_{};
    std::uint32_t native_result_{}, cookie_{0xffffffffU}, polls_{}, pending_offset_{};
    std::uint64_t started_{}, duration_{};
    bool held_{}, pending_{}, writing_{}, invalid_cookie_{};
    unsigned char response_[32]{}, expected_[32]{};
};
}
