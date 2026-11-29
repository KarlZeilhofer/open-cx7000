#include "cx7000/gateway.hpp"
#include "cx7000/process_image.hpp"

#include <array>
#include <algorithm>
#include <set>

namespace cx7000 {
namespace {
std::string identifier(std::string_view name)
{
    std::string result = "io_";
    for (unsigned char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            result += char(c);
        } else if (!result.ends_with('_')) result += '_';
    }
    if (result.ends_with('_')) result.pop_back();
    return result == "io" ? "io_channel" : result;
}

std::string_view cpp_type(Type type)
{
    constexpr std::array<std::string_view, 11> types{
        "bool", "std::int8_t", "std::uint8_t", "std::int16_t", "std::uint16_t", "std::int32_t",
        "std::uint32_t", "std::int64_t", "std::uint64_t", "float", "double"
    };
    return types.at(static_cast<unsigned>(type));
}

std::string markdown_text(std::string_view value)
{
    std::string result;
    for (char c : value) {
        switch (c) {
        case '&': result += "&amp;"; break;
        case '<': result += "&lt;"; break;
        case '>': result += "&gt;"; break;
        case '|': result += "&#124;"; break;
        case '\n': case '\r': result += ' '; break;
        default:
            if (std::string_view("\\`*_[]").find(c) != std::string_view::npos) result += '\\';
            result += c;
        }
    }
    return result;
}
}

std::vector<std::string> cpp_pin_names(const View& state)
{
    std::vector<std::string> result;
    std::set<std::string> names;
    for (const auto& channel : state.channels) {
        const auto candidate = identifier(channel.name);
        auto name = candidate;
        for (unsigned n = 2; !names.insert(name).second; ++n) name = candidate + '_' + std::to_string(n);
        result.push_back(std::move(name));
    }
    return result;
}

std::string_view raw_range(Type type)
{
    constexpr std::array<std::string_view, 11> ranges{
        "0 or 1", "-128 to 127", "0 to 255", "-32768 to 32767", "0 to 65535",
        "-2147483648 to 2147483647", "0 to 4294967295",
        "-9223372036854775808 to 9223372036854775807", "0 to 18446744073709551615",
        "finite IEEE 754 binary32", "finite IEEE 754 binary64"
    };
    return ranges.at(static_cast<unsigned>(type));
}

std::string raw_range(const Channel& channel)
{
    const unsigned width = channel.type == Type::boolean ? 1 : (channel.type == Type::i8 || channel.type == Type::u8) ? 8 : register_width(channel.type) * 16;
    if (!channel.bit_length || channel.bit_length >= width || channel.type == Type::f32 || channel.type == Type::f64) return std::string(raw_range(channel.type));
    const bool signed_integer = channel.type == Type::i8 || channel.type == Type::i16 || channel.type == Type::i32 || channel.type == Type::i64;
    if (signed_integer) {
        const auto half = std::int64_t{1} << (channel.bit_length - 1);
        return std::to_string(-half) + " to " + std::to_string(half - 1);
    }
    return "0 to " + std::to_string((std::uint64_t{1} << channel.bit_length) - 1);
}

std::string_view physical_signal(const Channel& channel)
{
    if (channel.terminal == "CX7028" && channel.type == Type::boolean) {
        return channel.output ? "24 V DC switched output" : "24 V DC type 3 input (LOW -3 to +5 V, HIGH 11 to 30 V)";
    }
    if (channel.terminal == "EL3208-0010" && channel.type == Type::i16 && channel.subindex == 17
        && channel.index >= 0x6000 && channel.index <= 0x6070 && channel.index % 16 == 0) {
        return "Default Pt1000 RTD: °C = PDO × 0.01, typically -50 to +150 °C. Verify the CoE mode.";
    }
    if (channel.terminal == "EL3443" && channel.type == Type::f32) {
        if ((channel.index & 0xffcf) == 0x6001) {
            return channel.subindex == 17 ? "RMS voltage (V), check transformer ratio" :
                                            "RMS current (A), check transformer ratio";
        }
        if ((channel.index & 0xffcf) == 0x6002) {
            if (channel.subindex == 17) return "Active power (W), check transformer ratio";
            if (channel.subindex == 18) return "Apparent power (VA), check transformer ratio";
            if (channel.subindex == 19) return "Reactive power (var), check transformer ratio";
            if (channel.subindex == 20) return "Power factor (dimensionless)";
        }
        if (channel.index == 0xf601 && channel.subindex == 17) return "Frequency (Hz)";
        if (channel.index == 0xf601 && channel.subindex == 18) return "Power factor (dimensionless)";
        if (channel.index == 0xf601 && channel.subindex == 19) return "Neutral line current (A), check transformer ratio";
        if (channel.index == 0xf603 && channel.subindex == 17) return "Total active power (W), check transformer ratio";
        if (channel.index == 0xf609) return "Line-to-line voltage (V), check transformer ratio";
    }
    return "See the terminal data sheet and the selected PDO/CoE mode";
}

std::string export_cpp(const View& state)
{
    std::string header = "#pragma once\n\n#include <cx7000/sketch.hpp>\n#include <array>\n\nnamespace cx7000::io {\n";
    unsigned inputs = 0, outputs = 0;
    const auto image = process_image_layout(state.channels);
    const auto pins = cpp_pin_names(state);
    for (std::size_t i = 0; i < state.channels.size(); ++i) {
        const auto& channel = state.channels[i];
        auto& slot = channel.output ? outputs : inputs;
        header += "inline constexpr IoChannel<" + std::string(cpp_type(channel.type))
            + (channel.output ? ", true> " : ", false> ") + pins[i] + "{" + std::to_string(slot++) + ", "
            + std::to_string(channel.address) + ", " + std::to_string(image.channel_bits[i]) + ", "
            + std::to_string(channel.bit_length) + "};\n";
    }
    header += "inline constexpr unsigned input_count = " + std::to_string(inputs) + ";\n"
        + "inline constexpr unsigned output_count = " + std::to_string(outputs) + ";\n";
    header += "inline constexpr unsigned input_bytes = " + std::to_string(image.input_bytes) + ";\n"
        + "inline constexpr unsigned output_bytes = " + std::to_string(image.output_bytes) + ";\n";
    for (bool output : {false, true}) {
        const auto count = std::count_if(state.channels.begin(), state.channels.end(), [&](const Channel& channel) {
            return channel.output == output && channel.type == Type::boolean;
        });
        header += "inline constexpr std::array<IoChannel<bool, " + std::string(output ? "true" : "false")
            + ">, " + std::to_string(count) + "> digital_" + (output ? "outputs" : "inputs") + "{{";
        for (std::size_t i = 0; i < state.channels.size(); ++i) {
            if (state.channels[i].output == output && state.channels[i].type == Type::boolean) header += pins[i] + ",";
        }
        header += "}};\n";
    }
    header += "}\n";
    return header;
}

std::string export_markdown(const View& state, std::string_view address, unsigned port)
{
    const auto pins = cpp_pin_names(state);
    std::string doc = "# CX7000 I/O assignment\n\nController **" + markdown_text(state.bus.controller.address)
        + "** · AMS Net ID **" + markdown_text(state.bus.controller.net_id)
        + "**\n\nModbus TCP bind address `" + markdown_text(address) + ":" + std::to_string(port)
        + "` · Unit 1 · zero-based addresses · most significant register first.\n\n"
          "Include `cx7000_io.hpp` and pass these pins to `digitalRead()`, `digitalWrite()`, "
          "`analogRead()` or `analogWrite()` in the standalone program. The numeric calls use the PDO's "
          "native type and value. A stated hardware signal range can be much narrower than the raw type. "
          "Conversion to engineering units follows the selected PDO and CoE settings.\n\n"
          "| Name | Device / channel | C++ pin | Direction | Modbus address | Type / raw range | Physical signal |\n"
          "| --- | --- | --- | --- | --- | --- | --- |\n";
    for (std::size_t i = 0; i < state.channels.size(); ++i) {
        const auto& ch = state.channels[i];
        doc += "| " + markdown_text(ch.name) + " | " + markdown_text(ch.terminal)
            + " / `" + markdown_text(ch.id) + "` | `cx7000::io::" + pins[i] + "` | "
            + (ch.output ? "Output" : "Input") + " | " + std::string(area_name(ch.area)) + " "
            + std::to_string(ch.address) + " | " + std::string(type_name(ch.type))
            + " / " + raw_range(ch) + " | " + std::string(physical_signal(ch)) + " |\n";
    }
    doc += "\n[CX7000 digital inputs](https://infosys.beckhoff.com/content/1033/cx7000/9813858827.html)"
           " · [CX7000 digital outputs](https://infosys.beckhoff.com/content/1033/cx7000/9813860747.html)"
           " · [EL3208-0010 technical data](https://infosys.beckhoff.com/content/1031/el32xx/10190835595.html)"
           " · [EL3443 technical data](https://infosys.beckhoff.com/content/1033/el34xx/15050338443.html)\n";
    return doc;
}
}
