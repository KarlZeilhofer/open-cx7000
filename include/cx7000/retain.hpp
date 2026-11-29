#pragma once
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace cx7000
{
inline constexpr std::uint32_t retain_request_magic = 0x43585232U;
inline constexpr std::uint32_t retain_max_payload = 4064;
struct SketchRetainRequest
{
    std::uint32_t magic, payload_bytes, owner_id, flags;
    char identity[64];
};
static_assert(sizeof(SketchRetainRequest) == 80);
namespace detail
{
template <std::size_t N>
consteval SketchRetainRequest make_retain_request(std::uint32_t bytes, const char (&identity)[N])
{
    static_assert(N > 1 && N <= 64, "Retain identity must contain 1..63 characters");
    SketchRetainRequest result{retain_request_magic, bytes, 2166136261U, 0, {}};
    for (unsigned i = 0; i < N - 1; ++i)
    {
        const auto value = static_cast<unsigned char>(identity[i]);
        if (value < 0x20 || value == 0x7f)
        {
            result.owner_id = 0;
            return result;
        }
        result.identity[i] = identity[i];
        result.owner_id = (result.owner_id ^ value) * 16777619U;
    }
    return result;
}
bool sketch_retain_load(void *, std::uint32_t bytes, std::uint32_t offset);
bool sketch_retain_store(const void *, std::uint32_t bytes, std::uint32_t offset);
std::uint32_t sketch_retain_capacity();
std::uint32_t sketch_retain_error();
} // namespace detail
} // namespace cx7000
inline std::uint32_t retainCapacity() { return cx7000::detail::sketch_retain_capacity(); }
inline std::uint32_t retainError() { return cx7000::detail::sketch_retain_error(); }
inline bool retainLoad(void *destination, std::uint32_t bytes, std::uint32_t offset = 0)
{
    return cx7000::detail::sketch_retain_load(destination, bytes, offset);
}
inline bool retainStore(const void *source, std::uint32_t bytes, std::uint32_t offset = 0)
{
    return cx7000::detail::sketch_retain_store(source, bytes, offset);
}
template <class T>
    requires std::is_trivially_copyable_v<T>
bool retainLoad(T &value, std::uint32_t offset = 0)
{
    return retainLoad(&value, sizeof(T), offset);
}
template <class T>
    requires std::is_trivially_copyable_v<T>
bool retainStore(const T &value, std::uint32_t offset = 0)
{
    return retainStore(&value, sizeof(T), offset);
}

// One reservation per complete program. A stable identity permits a new boot
// image to load the same data; change its version when changing the data format.
#define CX_RETAIN_RESERVE(requested_bytes, stable_identity)                                                            \
    static constexpr ::cx7000::SketchRetainRequest cx7000_retain_request                                               \
        __attribute__((used, section(".cx_retain_request"))) =                                                         \
            ::cx7000::detail::make_retain_request((requested_bytes), (stable_identity));                               \
    static_assert(cx7000_retain_request.payload_bytes > 0 &&                                                           \
                      cx7000_retain_request.payload_bytes <= ::cx7000::retain_max_payload &&                           \
                      cx7000_retain_request.owner_id != 0,                                                             \
                  "Invalid native retain reservation")
