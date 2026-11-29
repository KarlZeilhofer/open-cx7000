#include <cx7000/native_spi.hpp>

namespace cx7000::detail {
bool NativeSpiSession::configure(NativeSpiOps ops)
{
    if (held_) return fail(NativeSpiError::quarantined);
    if (!ops.context || !ops.lock || !ops.release || !ops.start || !ops.finish || !ops.clock || !ops.cookies)
        return fail(NativeSpiError::unavailable);
    ops_ = ops; native_result_ = 0; error_ = NativeSpiError::none;
    return true;
}
bool NativeSpiSession::expired()
{
    if (!polls_ || ops_.clock(ops_.context) - started_ >= duration_) return true;
    --polls_;
    return false;
}
bool NativeSpiSession::begin(std::uint32_t offset, std::uint32_t bytes,
    std::uint32_t timeout_ms, std::uint32_t max_polls)
{
    if (held_) return fail(NativeSpiError::quarantined);
    if (!ops_.clock) return fail(NativeSpiError::unavailable);
    if (!bytes || !timeout_ms || !max_polls || offset >= 8192 || bytes > 8192 - offset)
        return fail(NativeSpiError::invalid_range);
    started_ = ops_.clock(ops_.context); duration_ = std::uint64_t(timeout_ms) * 10000;
    polls_ = max_polls; error_ = NativeSpiError::none; native_result_ = 0;
    cookie_ = 0xffffffffU; invalid_cookie_ = false; pending_ = false;
    const auto start = offset & ~31U, end = (offset + bytes + 31) & ~31U;
    native_result_ = ops_.lock(ops_.context, &cookie_, start, end - start);
    if (cookie_ != 0xffffffffU) held_ = true;
    if (held_ && cookie_ >= ops_.cookies) {
        invalid_cookie_ = true;
        return fail(NativeSpiError::invalid_cookie);
    }
    if (native_result_) return fail(NativeSpiError::lock_failed);
    if (!held_ || cookie_ >= ops_.cookies) {
        held_ = invalid_cookie_ = true;
        return fail(NativeSpiError::invalid_cookie);
    }
    return true;
}
bool NativeSpiSession::release()
{
    if (!held_) return true;
    if (pending_ || invalid_cookie_) return fail(NativeSpiError::quarantined);
    native_result_ = ops_.release(ops_.context, cookie_);
    if (native_result_) return fail(NativeSpiError::release_failed);
    held_ = false; cookie_ = 0xffffffffU;
    return true;
}
bool NativeSpiSession::complete()
{
    for (;;) {
        if (expired()) return fail(NativeSpiError::timeout);
        native_result_ = ops_.finish(ops_.context, cookie_, writing_, pending_offset_, response_);
        if (native_result_ == 0x203) continue;
        pending_ = false;
        if (native_result_) return fail(NativeSpiError::completion_failed);
        if (ops_.clock(ops_.context) - started_ >= duration_) return fail(NativeSpiError::timeout);
        return true;
    }
}
bool NativeSpiSession::transfer(bool write, std::uint32_t offset, const void* source)
{
    if (expired()) {
        const auto released = release();
        return released ? fail(NativeSpiError::timeout) : false;
    }
    writing_ = write; pending_ = true; pending_offset_ = offset;
    native_result_ = ops_.start(ops_.context, cookie_, write, offset, source);
    // A start failure may occur after the trigger reached hardware. Keep the
    // exact cookie pinned until a later completion proves it can be released.
    if (native_result_) return fail(NativeSpiError::start_failed);
    if (complete()) return true;
    if (!pending_) {
        const auto failure = error_;
        const auto result = native_result_;
        if (release()) { error_ = failure; native_result_ = result; }
    }
    return false;
}
bool NativeSpiSession::read(std::uint32_t offset, void* destination, std::uint32_t bytes,
    std::uint32_t timeout_ms, std::uint32_t max_polls)
{
    if (!destination) return fail(NativeSpiError::invalid_range);
    if (!begin(offset, bytes, timeout_ms, max_polls)) return false;
    auto* output = static_cast<unsigned char*>(destination);
    while (bytes) {
        const auto block = offset & ~31U, within = offset & 31U;
        const auto count = bytes < 32 - within ? bytes : 32 - within;
        if (!transfer(false, block)) return false;
        for (unsigned i = 0; i < count; ++i) output[i] = response_[within + i];
        output += count; offset += count; bytes -= count;
    }
    return release();
}
bool NativeSpiSession::write(std::uint32_t offset, const void* source, std::uint32_t bytes,
    std::uint32_t timeout_ms, std::uint32_t max_polls)
{
    if (!source) return fail(NativeSpiError::invalid_range);
    if (!begin(offset, bytes, timeout_ms, max_polls)) return false;
    const auto* input = static_cast<const unsigned char*>(source);
    while (bytes) {
        const auto block = offset & ~31U, within = offset & 31U;
        const auto count = bytes < 32 - within ? bytes : 32 - within;
        if (within || count != 32) {
            if (!transfer(false, block)) return false;
            for (unsigned i = 0; i < 32; ++i) expected_[i] = response_[i];
        }
        for (unsigned i = 0; i < count; ++i) expected_[within + i] = input[i];
        if (!transfer(true, block, expected_) || !transfer(false, block)) return false;
        for (unsigned i = 0; i < 32; ++i) {
            if (response_[i] != expected_[i]) {
                const auto released = release();
                return released ? fail(NativeSpiError::verification_failed) : false;
            }
        }
        input += count; offset += count; bytes -= count;
    }
    return release();
}
bool NativeSpiSession::drain(std::uint32_t timeout_ms, std::uint32_t max_polls)
{
    if (!held_) { error_ = NativeSpiError::none; return true; }
    if (invalid_cookie_ || !timeout_ms || !max_polls) return fail(NativeSpiError::quarantined);
    started_ = ops_.clock(ops_.context); duration_ = std::uint64_t(timeout_ms) * 10000; polls_ = max_polls;
    if (pending_ && !complete() && pending_) return false;
    if (!release()) return false;
    error_ = NativeSpiError::none; return true;
}
}
