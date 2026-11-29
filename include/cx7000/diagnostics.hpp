#pragma once

#include "cx7000/sketch_runtime.hpp"

#include <bit>
#include <type_traits>

namespace cx7000::detail {
template<class T> constexpr ProcessImageScalar scalar_type()
{
    using V = std::remove_cv_t<T>;
    static_assert(std::is_arithmetic_v<V> && sizeof(V) <= 8, "Export a bool, integer, float or double scalar");
    if constexpr (std::is_same_v<V, bool>) return ProcessImageScalar::boolean;
    else if constexpr (std::is_floating_point_v<V>) return sizeof(V) == 4 ? ProcessImageScalar::f32 : ProcessImageScalar::f64;
    else if constexpr (sizeof(V) == 1) return std::is_signed_v<V> ? ProcessImageScalar::i8 : ProcessImageScalar::u8;
    else if constexpr (sizeof(V) == 2) return std::is_signed_v<V> ? ProcessImageScalar::i16 : ProcessImageScalar::u16;
    else if constexpr (sizeof(V) == 4) return std::is_signed_v<V> ? ProcessImageScalar::i32 : ProcessImageScalar::u32;
    else return std::is_signed_v<V> ? ProcessImageScalar::i64 : ProcessImageScalar::u64;
}
template<class T> constexpr std::uint64_t scalar_bits(T value)
{
    using V = std::remove_cv_t<T>;
    if constexpr (std::is_same_v<V, bool>) return value;
    else if constexpr (std::is_integral_v<V>) return std::bit_cast<std::make_unsigned_t<V>>(value);
    else if constexpr (sizeof(V) == 4) return std::bit_cast<std::uint32_t>(value);
    else return std::bit_cast<std::uint64_t>(value);
}
void sketch_log(const char* message, ProcessImageScalar scalar, std::uint64_t value, bool has_value);
ProcessRuntimeStatus sketch_diagnostics();
}

inline cx7000::ProcessRuntimeStatus diagnostics() { return cx7000::detail::sketch_diagnostics(); }
inline void logMessage(const char* message)
{
    cx7000::detail::sketch_log(message, cx7000::ProcessImageScalar::boolean, 0, false);
}
template<class T> void logValue(const char* message, T value)
{
    cx7000::detail::sketch_log(message, cx7000::detail::scalar_type<T>(), cx7000::detail::scalar_bits(value), true);
}

#define CX7000_EXPORT_JOIN_(a, b) a##b
#define CX7000_EXPORT_JOIN(a, b) CX7000_EXPORT_JOIN_(a, b)
#define CX7000_EXPORT_IMPL(label, variable, extra_flags) \
    static const ::cx7000::SketchExportDescriptor CX7000_EXPORT_JOIN(cx7000_export_, __COUNTER__) \
    __attribute__((used, section(".cx_exports"))) = {label, &(variable), \
        static_cast<std::uint32_t>(::cx7000::detail::scalar_type<decltype(variable)>()), \
        (std::is_const_v<std::remove_reference_t<decltype(variable)>> ? ::cx7000::process_variable_readonly : 0U) | (extra_flags)}
#define CX_EXPORT(variable) CX7000_EXPORT_IMPL(#variable, variable, 0U)
#define CX_EXPORT_READONLY(variable) CX7000_EXPORT_IMPL(#variable, variable, ::cx7000::process_variable_readonly)
#define CX_EXPORT_NAMED(label, variable) CX7000_EXPORT_IMPL(label, variable, 0U)
