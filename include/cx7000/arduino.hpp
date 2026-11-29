#pragma once

#include "cx7000/sketch.hpp"
#include "cx7000/diagnostics.hpp"
#include "cx7000/retain.hpp"

namespace cx7000::detail {
std::uint32_t sketch_millis();
bool sketch_read(std::uint32_t slot, bool output);
void sketch_write(std::uint32_t slot, bool value);
void sketch_direction(bool output, bool requested_output);
void sketch_invalid_value();
std::uint64_t sketch_load(std::uint32_t bit_offset, unsigned bit_count, bool output);
void sketch_store(std::uint32_t bit_offset, unsigned bit_count, std::uint64_t value);
}

inline constexpr bool LOW = false;
inline constexpr bool HIGH = true;
inline constexpr bool INPUT = false;
inline constexpr bool OUTPUT = true;

inline std::uint32_t millis() { return cx7000::detail::sketch_millis(); }

template<bool Writable>
bool digitalRead(cx7000::IoChannel<bool, Writable> channel)
{
    return channel.bit_offset == UINT32_MAX ? cx7000::detail::sketch_read(channel.slot, Writable)
        : cx7000::detail::sketch_load(channel.bit_offset, channel.bit_count, Writable) != 0;
}

inline void digitalWrite(cx7000::IoChannel<bool, true> channel, bool value)
{
    if (channel.bit_offset == UINT32_MAX) cx7000::detail::sketch_write(channel.slot, value);
    else cx7000::detail::sketch_store(channel.bit_offset, channel.bit_count, value);
}

// Pin direction comes from the compiled I/O configuration. This verifies the
// Arduino spelling without changing the controller's physical multiplexers.
template<class T, bool Writable>
void pinMode(cx7000::IoChannel<T, Writable>, bool output)
{
    cx7000::detail::sketch_direction(Writable, output);
}

template<class T, bool Writable> requires (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>)
T analogRead(cx7000::IoChannel<T, Writable> channel)
{
    if (!channel.bit_count || channel.bit_count > sizeof(T) * 8
        || (std::is_floating_point_v<T> && channel.bit_count != sizeof(T) * 8)) {
        cx7000::detail::sketch_invalid_value();
        return T{};
    }
    auto raw = cx7000::detail::sketch_load(channel.bit_offset, channel.bit_count, Writable);
    if constexpr (std::is_integral_v<T>) {
        if constexpr (std::is_signed_v<T>) {
            if (channel.bit_count && channel.bit_count < sizeof(T) * 8 && (raw & (std::uint64_t{1} << (channel.bit_count - 1)))) {
                raw |= ~((std::uint64_t{1} << channel.bit_count) - 1);
            }
        }
        return std::bit_cast<T>(static_cast<std::make_unsigned_t<T>>(raw));
    } else if constexpr (sizeof(T) == 4) return std::bit_cast<T>(static_cast<std::uint32_t>(raw));
    else return std::bit_cast<T>(raw);
}
template<class T> requires (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>)
void analogWrite(cx7000::IoChannel<T, true> channel, std::type_identity_t<T> value)
{
    if (!channel.bit_count || channel.bit_count > sizeof(T) * 8
        || (std::is_floating_point_v<T> && channel.bit_count != sizeof(T) * 8)) {
        cx7000::detail::sketch_invalid_value();
        return;
    }
    if constexpr (std::is_integral_v<T>) {
        if (channel.bit_count < sizeof(T) * 8) {
            bool valid;
            if constexpr (std::is_unsigned_v<T>) valid = (std::uint64_t(value) >> channel.bit_count) == 0;
            else {
                const auto limit = std::int64_t{1} << (channel.bit_count - 1);
                valid = std::int64_t(value) >= -limit && std::int64_t(value) < limit;
            }
            if (!valid) { cx7000::detail::sketch_invalid_value(); return; }
        }
    }
    cx7000::detail::sketch_store(channel.bit_offset, channel.bit_count, cx7000::detail::scalar_bits(value));
}

template<class T> constexpr T constrain(T value, T minimum, T maximum)
{
    return value < minimum ? minimum : value > maximum ? maximum : value;
}

inline long map(long value, long in_min, long in_max, long out_min, long out_max)
{
    return in_max == in_min ? out_min : (value - in_min) * (out_max - out_min) / (in_max - in_min) + out_min;
}

// Applications provide these ordinary C++ functions. Their globals, static
// locals, arrays and constructors are initialized by the module bootstrap.
void setup();
void loop();
