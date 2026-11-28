#include "cx7000/modbus.hpp"

namespace cx7000 {
namespace {
using Packet = std::vector<std::uint8_t>;
using Input = std::span<const std::uint8_t>;

unsigned word(Input input, unsigned offset)
{
    return unsigned(input[offset]) << 8 | input[offset + 1];
}

void add_word(Packet& output, unsigned value)
{
    output.push_back(std::uint8_t(value >> 8));
    output.push_back(std::uint8_t(value));
}

Packet read(Gateway& gateway, Input input)
{
    const unsigned fc = input[0];
    if (input.size() != 5) throw ModbusError(3, "Invalid read request length");
    const unsigned address = word(input, 1);
    const unsigned count = word(input, 3);
    if (!count || count > (fc <= 2 ? 2000U : 125U)) throw ModbusError(3, "Invalid read count");
    if (address + count > 65536) throw ModbusError(2, "Read range exceeds the address space");
    auto values = gateway.read(static_cast<Area>(fc - 1), address, count);
    Packet result{std::uint8_t(fc)};
    if (fc <= 2) {
        result.push_back(std::uint8_t((count + 7) / 8));
        result.resize(2 + result[1]);
        for (unsigned i = 0; i < count; ++i) result[2 + i / 8] |= std::uint8_t(values[i] << (i % 8));
    } else {
        result.push_back(std::uint8_t(count * 2));
        for (auto value : values) add_word(result, value);
    }
    return result;
}

Packet write_single(Gateway& gateway, Input input)
{
    if (input.size() != 5) throw ModbusError(3, "Invalid write request length");
    const auto address = word(input, 1);
    auto value = std::uint16_t(word(input, 3));
    const bool coil = input[0] == 5;
    if (coil) {
        if (value != 0 && value != 0xff00) throw ModbusError(3, "Invalid coil value");
        value = value != 0;
    }
    gateway.write(coil ? Area::coil : Area::holding, address, std::span(&value, 1));
    return {input.begin(), input.end()};
}

Packet write_multiple(Gateway& gateway, Input input)
{
    if (input.size() < 6) throw ModbusError(3, "Invalid write request length");
    const bool coil = input[0] == 15;
    const auto address = word(input, 1);
    const auto count = word(input, 3);
    const auto byte_count = coil ? (count + 7) / 8 : count * 2;
    if (!count || count > (coil ? 1968U : 123U)
        || input[5] != byte_count || input.size() != 6 + byte_count) {
        throw ModbusError(3, "Invalid write count");
    }
    if (address + count > 65536) throw ModbusError(2, "Write range exceeds the address space");
    std::vector<std::uint16_t> values;
    values.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        values.push_back(coil ? (input[6 + i / 8] >> (i % 8)) & 1 : word(input, 6 + i * 2));
    }
    gateway.write(coil ? Area::coil : Area::holding, address, values);
    return {input.begin(), input.begin() + 5};
}
}

std::vector<std::uint8_t> modbus_response(Gateway& gateway, unsigned unit, std::span<const std::uint8_t> request)
{
    if (request.empty()) return {};
    const auto function = request[0];
    try {
        if (unit != modbus_unit) throw ModbusError(0x0b, "Unknown Modbus unit");
        if (function >= 1 && function <= 4) return read(gateway, request);
        if (function == 5 || function == 6) return write_single(gateway, request);
        if (function == 15 || function == 16) return write_multiple(gateway, request);
        throw ModbusError(1, "Unsupported Modbus function");
    } catch (const ModbusError& error) {
        return {std::uint8_t(function | 0x80), std::uint8_t(error.code)};
    }
}
}
