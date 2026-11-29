#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#if __STDC_HOSTED__
#include <vector>
#endif

namespace cx7000 {
struct Channel;

inline constexpr std::uint32_t process_image_input_address = 0x80000;
inline constexpr std::uint32_t process_image_output_address = 0x90000;
inline constexpr std::uint32_t process_image_control_address = 0xa0000;
inline constexpr std::uint32_t process_image_capacity = 0x10000;

enum class ProcessImageScalar : std::uint8_t {
    boolean, i8, u8, i16, u16, i32, u32, i64, u64, f32, f64
};

// The binary descriptor is also consumed by freestanding controller programs.
// Slots are counted independently in each direction, in scan/channel order.
struct ProcessImageChannel {
    std::uint32_t bit_offset;
    std::uint16_t bit_count;
    ProcessImageScalar scalar;
    std::uint8_t flags; // Bit zero selects the output image. Other bits are zero.
};
static_assert(sizeof(ProcessImageChannel) == 8);

#if __STDC_HOSTED__
struct ProcessImageLayout {
    std::vector<std::uint32_t> channel_bits; // One entry per original Channel.
    std::vector<ProcessImageChannel> channels; // Same order as channel_bits.
    std::uint32_t input_bytes{}, output_bytes{}, input_count{}, output_count{};
};

// Boolean PDOs are bit-packed; numeric PDOs use their natural scalar alignment.
// Both images use little-endian bytes and least-significant-bit-first bit offsets.
ProcessImageLayout process_image_layout(std::span<const Channel> channels);
#endif

inline bool read_process_bits(std::span<const std::uint8_t> image, std::uint32_t bit_offset,
                              unsigned bit_count, std::uint64_t& value) noexcept
{
    value = 0;
    if (!bit_count || bit_count > 64 || bit_offset / 8 > image.size()) return false;
    const auto start = std::size_t(bit_offset / 8);
    const auto bytes = (unsigned(bit_offset % 8) + bit_count + 7) / 8;
    if (bytes > image.size() - start) return false;
    for (unsigned bit = 0; bit < bit_count; ++bit) {
        const auto position = std::uint64_t(bit_offset) + bit;
        value |= std::uint64_t((image[std::size_t(position / 8)] >> (position % 8)) & 1U) << bit;
    }
    return true;
}

inline bool write_process_bits(std::span<std::uint8_t> image, std::uint32_t bit_offset,
                               unsigned bit_count, std::uint64_t value) noexcept
{
    if (!bit_count || bit_count > 64 || bit_offset / 8 > image.size()) return false;
    const auto start = std::size_t(bit_offset / 8);
    const auto bytes = (unsigned(bit_offset % 8) + bit_count + 7) / 8;
    if (bytes > image.size() - start) return false;
    for (unsigned bit = 0; bit < bit_count; ++bit) {
        const auto position = std::uint64_t(bit_offset) + bit;
        auto& byte = image[std::size_t(position / 8)];
        const auto mask = static_cast<std::uint8_t>(1U << (position % 8));
        byte = static_cast<std::uint8_t>((byte & ~mask) | (((value >> bit) & 1U) ? mask : 0));
    }
    return true;
}
}
