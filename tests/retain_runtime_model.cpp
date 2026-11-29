// Test-only physical transport: production builds never link this source.
// NativeRetain/journal code remains real; only NativeNovram's SPI boundary is
// modeled at a separate persistent 8192-byte bank mapped by the ARM runner.
#include <cstring>
#include <cx7000/native_retain.hpp>
namespace cx7000
{
namespace
{
constexpr std::uintptr_t bank_address = 0x60000000;
volatile std::uint32_t &writes() { return *reinterpret_cast<volatile std::uint32_t *>(bank_address + 8192); }
} // namespace
bool NativeNovram::open(std::uint32_t clock, std::uint32_t object)
{
    close();
    if (!clock || object != 0x03010002)
        return fail(NativeRetainError::invalid_object);
    info_.object_id = object;
    info_.physical_bytes = 8192;
    error_ = NativeRetainError::none;
    return true;
}
void NativeNovram::close()
{
    info_ = {};
    interface_ = 0;
}
bool NativeNovram::read(std::uint32_t offset, void *destination, std::uint32_t bytes)
{
    if (*reinterpret_cast<volatile std::uint32_t *>(bank_address + 8196))
        return fail(NativeRetainError::io_failure);
    if (!info_.physical_bytes || !destination || offset > 8192 || bytes > 8192 - offset)
        return fail(NativeRetainError::invalid_range);
    std::memcpy(destination, reinterpret_cast<void *>(bank_address + offset), bytes);
    return true;
}
bool NativeNovram::write(std::uint32_t offset, const void *source, std::uint32_t bytes)
{
    if (!info_.physical_bytes || !source || offset > 8192 || bytes > 8192 - offset)
        return fail(NativeRetainError::invalid_range);
    std::memcpy(reinterpret_cast<void *>(bank_address + offset), source, bytes);
    writes() = writes() + 1;
    return true;
}
} // namespace cx7000
