#pragma once

#include <bit>
#include <cstdint>
#include <type_traits>

namespace cx7000 {
template<class T, bool Writable>
struct IoChannel {
    std::uint32_t slot;
    std::uint16_t modbus_address;
    std::uint32_t bit_offset{UINT32_MAX};
    std::uint16_t bit_count{std::is_same_v<T, bool> ? 1 : sizeof(T) * 8};
};

struct SketchImage {
    const std::uint64_t* inputs;
    std::uint64_t* outputs;
    std::uint32_t now_ms;
};

inline constexpr bool LOW = false;
inline constexpr bool HIGH = true;

class Sketch {
public:
    explicit Sketch(SketchImage& image) : image_(image) {}
    std::uint32_t millis() const { return image_.now_ms; }

    template<class T, bool Writable>
    T read(IoChannel<T, Writable> channel) const
    {
        const auto raw = Writable ? image_.outputs[channel.slot] : image_.inputs[channel.slot];
        if constexpr (std::is_same_v<T, bool>) return raw != 0;
        else if constexpr (std::is_integral_v<T>) return std::bit_cast<T>(static_cast<std::make_unsigned_t<T>>(raw));
        else if constexpr (sizeof(T) == 4) return std::bit_cast<T>(std::uint32_t(raw));
        else return std::bit_cast<T>(raw);
    }

    template<class T>
    void write(IoChannel<T, true> channel, std::type_identity_t<T> value)
    {
        if constexpr (std::is_same_v<T, bool>) image_.outputs[channel.slot] = value;
        else if constexpr (std::is_integral_v<T>) image_.outputs[channel.slot] = std::bit_cast<std::make_unsigned_t<T>>(value);
        else if constexpr (sizeof(T) == 4) image_.outputs[channel.slot] = std::bit_cast<std::uint32_t>(value);
        else image_.outputs[channel.slot] = std::bit_cast<std::uint64_t>(value);
    }

    template<bool Writable>
    bool digitalRead(IoChannel<bool, Writable> channel) const { return read(channel); }
    void digitalWrite(IoChannel<bool, true> channel, bool value) { write(channel, value); }

    template<class T, bool Writable> requires (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>)
    T analogRead(IoChannel<T, Writable> channel) const { return read(channel); }

    template<class T> requires (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>)
    void analogWrite(IoChannel<T, true> channel, std::type_identity_t<T> value) { write(channel, value); }

private:
    SketchImage& image_;
};
}
