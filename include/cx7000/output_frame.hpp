#pragma once

#include <cstdint>
#include <initializer_list>

namespace cx7000 {
inline constexpr std::uint32_t output_receiver_signature = 0x43583701U;

struct OutputFrame {
    std::uint32_t sequence;
    std::uint32_t timeout_ms;
    std::uint32_t bits;
    std::uint32_t checksum;
};
static_assert(sizeof(OutputFrame) == 16);

// CRC-32/ISO-HDLC over sequence, timeout and bitmap in little-endian order.
constexpr std::uint32_t output_frame_checksum(const OutputFrame& frame)
{
    std::uint32_t crc = 0xffffffffU;
    for (auto word : {frame.sequence, frame.timeout_ms, frame.bits}) {
        crc ^= word;
        for (unsigned bit = 0; bit < 32; ++bit) {
            const auto polynomial = (crc & 1U) ? 0xedb88320U : 0U;
            crc = (crc >> 1) ^ polynomial;
        }
    }
    return crc ^ 0xffffffffU;
}

constexpr OutputFrame make_output_frame(std::uint32_t sequence, std::uint32_t timeout_ms, std::uint32_t bits)
{
    OutputFrame frame{sequence, timeout_ms, bits, 0};
    frame.checksum = output_frame_checksum(frame);
    return frame;
}
}
