#include "cx7000/gateway.hpp"

#include <rapidjson/memorystream.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace cx7000 {
namespace {
template<class T> T read_number(std::string_view text)
{
    T value{};
    auto* end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end) throw std::invalid_argument("Invalid value for channel type");
    return value;
}

template<class T> std::string print_number(T value)
{
    std::array<char, 80> buffer{};
    auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    if (result.ec != std::errc{}) throw std::runtime_error("Could not format value");
    return {buffer.data(), result.ptr};
}

bool valid_name(const std::string& name)
{
    using Encoding = rapidjson::UTF8<>;
    if (name.empty() || name.find('\0') != std::string::npos || name.size() > 1024) return false;
    rapidjson::MemoryStream stream(name.data(), name.size());
    unsigned count = 0;
    while (stream.Tell() < name.size()) {
        unsigned point = 0;
        if (!Encoding::Decode(stream, &point) || point < 0x20 || point == 0x7f || ++count > 256) {
            return false;
        }
    }
    return true;
}

auto area_index(Area area) { return static_cast<unsigned>(area); }

unsigned width(const Channel& channel)
{
    return channel.type == Type::boolean ? 1 : register_width(channel.type);
}
}

std::string_view type_name(Type type)
{
    constexpr std::array<std::string_view, 11> names{
        "BOOL", "SINT", "USINT", "INT", "UINT", "DINT", "UDINT", "LINT", "ULINT", "REAL", "LREAL"
    };
    return names.at(static_cast<unsigned>(type));
}

std::string_view area_name(Area area)
{
    constexpr std::array<std::string_view, 4> names{"coil", "discrete_input", "holding_register", "input_register"};
    return names.at(area_index(area));
}

unsigned register_width(Type type)
{
    switch (type) {
    case Type::i32: case Type::u32: case Type::f32: return 2;
    case Type::i64: case Type::u64: case Type::f64: return 4;
    default: return 1;
    }
}

std::string format_value(Type type, std::uint64_t raw)
{
    switch (type) {
    case Type::boolean: return raw ? "ON" : "OFF";
    case Type::i8: return print_number(std::bit_cast<std::int8_t>(std::uint8_t(raw)));
    case Type::u8: return print_number(std::uint8_t(raw));
    case Type::i16: return print_number(std::bit_cast<std::int16_t>(std::uint16_t(raw)));
    case Type::u16: return print_number(std::uint16_t(raw));
    case Type::i32: return print_number(std::bit_cast<std::int32_t>(std::uint32_t(raw)));
    case Type::u32: return print_number(std::uint32_t(raw));
    case Type::i64: return print_number(std::bit_cast<std::int64_t>(raw));
    case Type::u64: return print_number(raw);
    case Type::f32: return print_number(std::bit_cast<float>(std::uint32_t(raw)));
    case Type::f64: return print_number(std::bit_cast<double>(raw));
    }
    throw std::invalid_argument("Unsupported value type");
}

std::uint64_t parse_value(Type type, std::string_view text)
{
    switch (type) {
    case Type::boolean:
        if (text == "1" || text == "ON") return 1;
        if (text == "0" || text == "OFF") return 0;
        break;
    case Type::i8: return std::uint8_t(read_number<std::int8_t>(text));
    case Type::u8: return read_number<std::uint8_t>(text);
    case Type::i16: return std::uint16_t(read_number<std::int16_t>(text));
    case Type::u16: return read_number<std::uint16_t>(text);
    case Type::i32: return std::uint32_t(read_number<std::int32_t>(text));
    case Type::u32: return read_number<std::uint32_t>(text);
    case Type::i64: return std::uint64_t(read_number<std::int64_t>(text));
    case Type::u64: return read_number<std::uint64_t>(text);
    case Type::f32: {
        auto value = read_number<float>(text);
        if (std::isfinite(value)) return std::bit_cast<std::uint32_t>(value);
        break;
    }
    case Type::f64: {
        auto value = read_number<double>(text);
        if (std::isfinite(value)) return std::bit_cast<std::uint64_t>(value);
        break;
    }
    }
    throw std::invalid_argument("Invalid value for channel type");
}

std::vector<Channel> onboard_channels()
{
    std::vector<Channel> result;
    for (bool output : {false, true}) {
        for (unsigned i = 0; i < (output ? 4U : 8U); ++i) {
            Channel channel;
            channel.id = (output ? "onboard.do." : "onboard.di.") + std::to_string(i + 1);
            channel.name = (output ? "O" : "I") + std::to_string(i + 1);
            channel.terminal = "CX7028";
            channel.type = Type::boolean;
            channel.output = output;
            channel.index = (output ? 0x7000 : 0x6000) + 16 * i;
            channel.bit_length = 1;
            result.push_back(std::move(channel));
        }
    }
    return result;
}

std::string export_json(const View& state, std::string_view address, unsigned port)
{
    rapidjson::StringBuffer buffer;
    rapidjson::Writer writer(buffer);
    auto string = [&](std::string_view value) { writer.String(value.data(), value.size()); };
    writer.StartObject();
    writer.Key("schema_version"); writer.Uint(1);
    writer.Key("mode"); writer.String(state.simulated ? "simulation" : "hardware");
    writer.Key("active"); writer.Bool(state.active);
    writer.Key("watchdog_ms"); writer.Int64(state.timeout.count());
    writer.Key("output_image_period_ms"); writer.Uint(50);
    writer.Key("controller"); writer.StartObject();
    writer.Key("ipv4"); string(state.bus.controller.address);
    writer.Key("ams_net_id"); string(state.bus.controller.net_id);
    writer.Key("name"); string(state.bus.controller.name);
    writer.Key("ebus_ams_net_id"); string(state.bus.master_net_id);
    writer.Key("observed_terminal_count");
    if (state.bus.physical_count) writer.Uint(*state.bus.physical_count); else writer.Null();
    writer.Key("terminals"); writer.StartArray();
    for (const auto& device : state.bus.configured) {
        writer.StartObject();
        writer.Key("position"); writer.Uint(device.position);
        writer.Key("model"); string(device.model);
        writer.Key("vendor"); writer.Uint(device.identity.vendor);
        writer.Key("product"); writer.Uint(device.identity.product);
        writer.Key("revision"); writer.Uint(device.identity.revision);
        writer.Key("serial"); writer.Uint(device.serial);
        writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();
    writer.Key("modbus_tcp"); writer.StartObject();
    writer.Key("bind_address"); string(address);
    writer.Key("port"); writer.Uint(port);
    writer.Key("unit_id"); writer.Uint(modbus_unit);
    writer.Key("address_base"); writer.Uint(0);
    writer.Key("register_word_order"); writer.String("most_significant_first");
    writer.Key("register_byte_order"); writer.String("big_endian");
    writer.Key("narrow_integer_bits"); writer.String("least_significant_octet");
    writer.EndObject();
    writer.Key("channels"); writer.StartArray();
    const auto pins = cpp_pin_names(state);
    for (std::size_t i = 0; i < state.channels.size(); ++i) {
        const auto& channel = state.channels[i];
        writer.StartObject();
        writer.Key("id"); string(channel.id);
        writer.Key("name"); string(channel.name);
        writer.Key("terminal"); string(channel.terminal);
        writer.Key("direction"); writer.String(channel.output ? "output" : "input");
        writer.Key("type"); string(type_name(channel.type));
        writer.Key("cpp_pin"); string("cx7000::io::" + pins[i]);
        writer.Key("raw_range"); string(raw_range(channel.type));
        writer.Key("physical_signal"); string(physical_signal(channel));
        writer.Key("terminal_position"); writer.Uint(channel.station);
        writer.Key("pdo_index"); writer.Uint(channel.pdo);
        writer.Key("object_index"); writer.Uint(channel.index);
        writer.Key("subindex"); writer.Uint(channel.subindex);
        writer.Key("sync_manager_bit_offset"); writer.Uint(channel.bit_offset);
        writer.Key("bit_length"); writer.Uint(channel.bit_length);
        writer.Key("modbus"); writer.StartObject();
        writer.Key("area"); string(area_name(channel.area));
        writer.Key("address"); writer.Uint(channel.address);
        writer.Key("count"); writer.Uint(width(channel));
        writer.Key("read_fc"); writer.Uint(area_index(channel.area) + 1);
        if (channel.output) {
            writer.Key("write_fc"); writer.StartArray();
            if (width(channel) == 1) writer.Uint(channel.area == Area::coil ? 5 : 6);
            writer.Uint(channel.area == Area::coil ? 15 : 16);
            writer.EndArray();
        }
        writer.EndObject(); writer.EndObject();
    }
    writer.EndArray(); writer.EndObject();
    return buffer.GetString();
}

Gateway::Gateway(bool simulated)
{
    state_.simulated = simulated;
    if (simulated) {
        Bus bus{{"127.0.0.1", "0.0.0.0.0.0", "CX7000 Simulator"}, "", 0, {}};
        preview(std::move(bus), onboard_channels());
    }
}

void Gateway::preview(Bus bus, std::vector<Channel> channels)
{
    std::scoped_lock lock(mutex_);
    if (state_.active) throw std::runtime_error("Deactivate the current configuration before replacing it");
    std::set<std::string> ids;
    std::array<unsigned, 4> addresses{};
    for (auto& entry : channels) {
        if (!ids.insert(entry.id).second) throw std::invalid_argument("Duplicate channel ID");
        entry.area = entry.type == Type::boolean ? (entry.output ? Area::coil : Area::discrete)
                                                  : (entry.output ? Area::holding : Area::input);
        auto& next = addresses[area_index(entry.area)];
        entry.address = next;
        next += width(entry);
        if (next > 65536) throw std::invalid_argument("Modbus address space exceeded");
    }
    state_.bus = std::move(bus);
    state_.channels = std::move(channels);
    state_.values.assign(state_.channels.size(), 0);
    state_.overridden.assign(state_.channels.size(), false);
    outputs_.assign(state_.channels.size(), {});
}

std::size_t Gateway::channel(std::string_view id) const
{
    auto it = std::find_if(state_.channels.begin(), state_.channels.end(), [id](auto& ch) {return ch.id == id;});
    if (it == state_.channels.end()) throw std::invalid_argument("Unknown channel");
    return std::size_t(it - state_.channels.begin());
}

void Gateway::rename(const std::string& id, const std::string& name)
{
    if (!valid_name(name)) throw std::invalid_argument("Use 1–256 UTF-8 characters without control codes");
    std::scoped_lock lock(mutex_);
    state_.channels[channel(id)].name = name;
}

void Gateway::timeout(std::chrono::milliseconds timeout)
{
    if (timeout.count() < min_watchdog_ms || timeout.count() > max_watchdog_ms) {
        throw std::invalid_argument("Watchdog range is 100 to 86400000 ms");
    }
    std::scoped_lock lock(mutex_);
    state_.timeout = timeout;
    update(Clock::now());
}

void Gateway::activate()
{
    std::scoped_lock lock(mutex_);
    if (!state_.simulated) throw std::runtime_error("The native hardware activation backend is not available yet");
    if (state_.channels.empty()) throw std::runtime_error("Scan or load a configuration first");
    state_.active = true;
}

void Gateway::deactivate()
{
    std::scoped_lock lock(mutex_);
    state_.active = false;
    for (auto& output : outputs_) output = {};
    std::fill(state_.overridden.begin(), state_.overridden.end(), false);
    std::fill(state_.values.begin(), state_.values.end(), 0);
}

void Gateway::require_active() const
{
    if (!state_.active) throw ModbusError(0x0b, "No active I/O configuration");
}

void Gateway::update(Clock::time_point now)
{
    if (!state_.active) return;
    std::uint64_t loopback = 0;
    for (std::size_t i = 0; i < state_.channels.size(); ++i) {
        const auto& channel = state_.channels[i];
        if (!channel.output) continue;
        const auto& output = outputs_[i];
        auto requested = output.written && now - *output.written < state_.timeout ? output.desired : 0;
        state_.values[i] = output.forced.value_or(requested);
        state_.overridden[i] = output.forced.has_value();
        if (channel.id == "onboard.do.1") loopback = state_.values[i];
    }
    for (std::size_t i = 0; i < state_.channels.size(); ++i) {
        if (state_.channels[i].id == "onboard.di.1") state_.values[i] = loopback;
    }
}

void Gateway::override_value(const std::string& id, const std::optional<std::string>& value)
{
    std::scoped_lock lock(mutex_);
    require_active();
    const auto i = channel(id);
    if (!state_.channels[i].output) throw std::invalid_argument("Only output channels support overrides");
    auto& output = outputs_[i];
    output.forced = value ? std::optional(parse_value(state_.channels[i].type, *value)) : std::nullopt;
    update(Clock::now());
}

View Gateway::view()
{
    std::scoped_lock lock(mutex_);
    update(Clock::now());
    return state_;
}

std::vector<std::uint16_t> Gateway::read(Area area, unsigned address, unsigned count)
{
    std::scoped_lock lock(mutex_);
    require_active();
    update(Clock::now());
    std::vector<std::uint16_t> words;
    words.reserve(count);
    for (const auto& channel : state_.channels) {
        if (channel.area != area) continue;
        const auto end = channel.address + width(channel);
        if (end <= address || channel.address >= address + count) continue;
        for (auto cursor = std::max(address, channel.address); cursor < std::min(address + count, end); ++cursor) {
            const auto i = std::size_t(&channel - state_.channels.data());
            words.push_back(std::uint16_t(state_.values[i] >> (16 * (end - 1 - cursor))));
        }
    }
    if (words.size() != count) throw ModbusError(2, "Modbus address is outside the configured map");
    return words;
}

void Gateway::write(Area area, unsigned address, std::span<const std::uint16_t> values)
{
    std::scoped_lock lock(mutex_);
    require_active();
    const auto stop = address + values.size();
    std::vector<std::pair<std::size_t, std::uint64_t>> batch;
    auto cursor = address;
    for (std::size_t i = 0; i < state_.channels.size() && cursor < stop; ++i) {
        const auto& channel = state_.channels[i];
        if (!channel.output || channel.area != area || channel.address != cursor) continue;
        const auto end = cursor + width(channel);
        if (end > stop) throw ModbusError(2, "Write all registers of a scalar together");
        std::uint64_t raw = 0;
        for (; cursor < end; ++cursor) raw = (raw << 16) | values[cursor - address];
        if ((channel.type == Type::boolean && raw > 1)
            || ((channel.type == Type::u8 || channel.type == Type::i8) && raw > 255)
            || (channel.type == Type::f32 && !std::isfinite(std::bit_cast<float>(std::uint32_t(raw))))
            || (channel.type == Type::f64 && !std::isfinite(std::bit_cast<double>(raw)))) {
            throw ModbusError(3, "Encoded value does not fit the channel");
        }
        batch.emplace_back(i, raw);
    }
    if (cursor != stop) throw ModbusError(2, "Modbus address is outside the configured map");
    const auto now = Clock::now();
    for (auto [i, value] : batch) {
        outputs_[i].desired = value;
        outputs_[i].written = now;
    }
    update(now);
}
}
