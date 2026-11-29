#include "cx7000/gateway.hpp"
#include "cx7000/boot_map.hpp"
#include "cx7000/process_image.hpp"

#include <rapidjson/memorystream.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <thread>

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

std::uint64_t image_value(std::span<const std::uint8_t> image, unsigned bit, unsigned bits)
{
    std::uint64_t result;
    if (!read_process_bits(image, bit, bits, result)) {
        throw std::runtime_error("Channel exceeds the controller process image");
    }
    return result;
}

void image_value(std::span<std::uint8_t> image, unsigned bit, unsigned bits, std::uint64_t value)
{
    if (!write_process_bits(image, bit, bits, value)) {
        throw std::runtime_error("Channel exceeds the controller process image");
    }
}

bool signed_type(Type type)
{
    return type == Type::i8 || type == Type::i16 || type == Type::i32 || type == Type::i64;
}

std::uint64_t channel_raw(const Channel& channel, std::uint64_t raw)
{
    if (!signed_type(channel.type) || !channel.bit_length || channel.bit_length >= 64) return raw;
    const unsigned width = channel.type == Type::i8 ? 8 : register_width(channel.type) * 16;
    const auto mask = (std::uint64_t{1} << channel.bit_length) - 1;
    raw &= mask;
    if (raw & (std::uint64_t{1} << (channel.bit_length - 1))) raw |= ~mask;
    return width == 64 ? raw : raw & ((std::uint64_t{1} << width) - 1);
}

bool fits_pdo(const Channel& channel, std::uint64_t raw)
{
    if (!channel.bit_length || channel.bit_length >= 64) return true;
    if (signed_type(channel.type)) return channel_raw(channel, raw) == raw;
    if (channel.type == Type::u8 || channel.type == Type::u16 || channel.type == Type::u32 || channel.type == Type::u64) {
        return !(raw >> channel.bit_length);
    }
    return true;
}

bool outputs_zero(const ReceiverStatus& status)
{
    return status.extended ? std::all_of(status.output_image.begin(), status.output_image.end(), [](auto b) { return b == 0; })
                           : status.outputs == 0;
}

std::optional<unsigned> receiver_bit(const View& view, const Channel& channel, std::span<const ReceiverBinding> bindings)
{
    unsigned station = 0;
    Identity identity{};
    if (channel.station) {
        const auto terminal = std::find_if(view.bus.configured.begin(), view.bus.configured.end(), [&](const Terminal& t) {
            return t.position == channel.station;
        });
        if (terminal == view.bus.configured.end() || !terminal->station) return {};
        station = terminal->station;
        identity = terminal->identity;
    }
    const auto matches = [&](const ReceiverBinding& binding) {
        return binding.station == station && binding.identity == identity && binding.output == channel.output
            && binding.index == channel.index && binding.subindex == channel.subindex && binding.bit_count == channel.bit_length;
    };
    const auto match = std::find_if(bindings.begin(), bindings.end(), matches);
    if (match == bindings.end() || (channel.output && std::any_of(match + 1, bindings.end(), matches))) return {};
    return match->image_bit;
}

ReceiverStatus clear_receiver(OutputReceiver& receiver, std::chrono::milliseconds timeout)
{
    using namespace std::chrono_literals;
    const auto initial = receiver.status();
    const auto before = initial.extended
        ? receiver.send(timeout, std::vector<std::uint8_t>(initial.output_image.size(), 0)).acknowledged
        : receiver.send(timeout, 0).acknowledged;
    const auto deadline = Gateway::Clock::now() + 500ms;
    do {
        const auto status = receiver.status();
        if (status.acknowledged != before && outputs_zero(status)) return status;
        std::this_thread::sleep_for(5ms);
    } while (Gateway::Clock::now() < deadline);
    throw std::runtime_error("The controller did not acknowledge clearing the outputs");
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
    rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
    writer.SetIndent(' ', 2);
    auto string = [&](std::string_view value) { writer.String(value.data(), value.size()); };
    writer.StartObject();
    writer.Key("schema_version"); writer.Uint(1);
    writer.Key("mode"); writer.String(state.simulated ? "simulation" : "hardware");
    writer.Key("active"); writer.Bool(state.active);
    writer.Key("standalone"); writer.Bool(state.standalone);
    writer.Key("program_running"); writer.Bool(state.program_running);
    writer.Key("watchdog_ms"); writer.Int64(state.timeout.count());
    writer.Key("output_image_period_ms"); writer.Uint(output_image_period.count());
    writer.Key("controller"); writer.StartObject();
    writer.Key("ipv4"); string(state.bus.controller.address);
    writer.Key("ams_net_id"); string(state.bus.controller.net_id);
    writer.Key("name"); string(state.bus.controller.name);
    writer.Key("ebus_ams_net_id"); string(state.bus.master_net_id);
    writer.Key("local_ams_net_id"); string(state.bus.local_net_id);
    writer.Key("observed_terminal_count");
    if (state.bus.physical_count) writer.Uint(*state.bus.physical_count); else writer.Null();
    writer.Key("terminals"); writer.StartArray();
    for (const auto& device : state.bus.configured) {
        writer.StartObject();
        writer.Key("position"); writer.Uint(device.position);
        writer.Key("station"); writer.Uint(device.station);
        writer.Key("model"); string(device.model);
        writer.Key("vendor"); writer.Uint(device.identity.vendor);
        writer.Key("product"); writer.Uint(device.identity.product);
        writer.Key("revision"); writer.Uint(device.identity.revision);
        writer.Key("serial"); writer.Uint(device.serial);
        writer.Key("dc_mode"); string(device.dc_mode);
        writer.Key("pdo_assignment"); writer.StartArray();
        for (const auto& [manager, pdos] : device.pdo_assignment) {
            writer.StartObject(); writer.Key("sm"); writer.Uint(manager);
            writer.Key("pdos"); writer.StartArray();
            for (auto pdo : pdos) writer.Uint(pdo);
            writer.EndArray(); writer.EndObject();
        }
        writer.EndArray();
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
        writer.Key("raw_range"); string(raw_range(channel));
        writer.Key("physical_signal"); string(physical_signal(channel));
        writer.Key("terminal_position"); writer.Uint(channel.station);
        writer.Key("pdo_index"); writer.Uint(channel.pdo);
        writer.Key("object_index"); writer.Uint(channel.index);
        writer.Key("subindex"); writer.Uint(channel.subindex);
        writer.Key("sync_manager_bit_offset"); writer.Uint(channel.bit_offset);
        writer.Key("bit_length"); writer.Uint(channel.bit_length);
        if (channel.receiver_bit) {
            writer.Key("receiver_image_bit"); writer.Uint(*channel.receiver_bit);
        }
        writer.Key("available"); writer.Bool(channel_available(state, channel));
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
    return std::string(buffer.GetString(), buffer.GetSize()) + '\n';
}

std::string live_json(const View& state)
{
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("active");
    writer.Bool(state.active);
    writer.Key("standalone");
    writer.Bool(state.standalone);
    writer.Key("program_running");
    writer.Bool(state.program_running);
    writer.Key("program_extended"); writer.Bool(state.program_extended);
    writer.Key("program_fault"); writer.Uint(state.program_fault);
    writer.Key("last_cycle_us"); writer.Uint(state.last_cycle_us);
    writer.Key("max_cycle_us"); writer.Uint(state.max_cycle_us);
    writer.Key("link");
    writer.Bool(state.simulated_link);
    writer.Key("hardware_error");
    writer.String(state.hardware_error.data(), state.hardware_error.size());
    writer.Key("values");
    writer.StartObject();
    for (std::size_t i = 0; i < state.channels.size(); ++i) {
        const auto& channel = state.channels[i];
        const bool available = channel_available(state, channel);
        const auto formatted = available ? format_value(channel.type, state.values[i]) : (state.active ? "Unmapped" : "—");
        writer.Key(channel.id.data(), channel.id.size());
        writer.StartObject();
        writer.Key("value");
        writer.String(formatted.data(), formatted.size());
        writer.Key("available");
        writer.Bool(available);
        if (channel.output) {
            const auto manual = format_value(channel.type, state.manual_values[i].value_or(state.values[i]));
            writer.Key("override");
            writer.Bool(state.overridden[i]);
            writer.Key("manual");
            writer.String(manual.data(), manual.size());
        }
        writer.EndObject();
    }
    writer.EndObject();
    writer.EndObject();
    return buffer.GetString();
}

Gateway::Gateway(bool simulated)
{
    if (simulated) select_simulator();
}

void Gateway::select_simulator()
{
    Bus bus{{"127.0.0.1", "0.0.0.0.0.0", "CX7000 Simulator"}, "", 0, {}, ""};
    preview(std::move(bus), onboard_channels(), true);
}

void Gateway::preview(Bus bus, std::vector<Channel> channels, bool simulated)
{
    std::scoped_lock runtime(runtime_mutex_);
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
        entry.receiver_bit.reset();
        next += width(entry);
        if (next > 65536) throw std::invalid_argument("Modbus address space exceeded");
    }
    state_.bus = std::move(bus);
    state_.simulated = simulated;
    state_.standalone = false;
    state_.program_running = false;
    state_.program_extended = false;
    state_.program_fault = state_.last_cycle_us = state_.max_cycle_us = 0;
    state_.simulated_link = true;
    state_.hardware_error.clear();
    state_.channels = std::move(channels);
    state_.values.assign(state_.channels.size(), 0);
    state_.overridden.assign(state_.channels.size(), false);
    state_.manual_values.assign(state_.channels.size(), std::nullopt);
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
}

void Gateway::activate(std::optional<ProgramKind> expected)
{
    std::scoped_lock runtime(runtime_mutex_);
    std::unique_lock lock(mutex_);
    const auto require_kind = [expected](ProgramKind actual) {
        if (expected && actual != *expected) {
            throw std::runtime_error(*expected == ProgramKind::sketch
                ? "Die Betriebsart Sketch benötigt einen Sketch. Zuerst das passende Programm kompilieren und hochladen."
                : "Die Betriebsart I/O benötigt eine I/O-SPS. Zuerst das passende Programm kompilieren und hochladen.");
        }
    };
    if (state_.active) {
        require_kind(state_.standalone ? ProgramKind::sketch : ProgramKind::io);
        return;
    }
    if (state_.channels.empty()) throw std::runtime_error("Scan or load a configuration first");
    if (state_.simulated) {
        require_kind(state_.standalone ? ProgramKind::sketch : ProgramKind::io);
        state_.active = true;
        return;
    }
    const auto view = state_;
    lock.unlock();
    const auto& bus = view.bus;
    const auto xml = read_boot_configuration(bus.controller, bus.local_net_id);
    const auto bindings = receiver_bindings(xml);
    std::vector<std::optional<unsigned>> image_bits;
    image_bits.reserve(view.channels.size());
    for (const auto& channel : view.channels) image_bits.push_back(receiver_bit(view, channel, bindings));
    std::set<unsigned> output_bits;
    for (std::size_t i = 0; i < image_bits.size(); ++i) {
        if (view.channels[i].output && image_bits[i] && !output_bits.insert(*image_bits[i]).second) {
            throw std::runtime_error("Two configured outputs refer to the same controller channel");
        }
    }
    if (std::none_of(image_bits.begin(), image_bits.end(), [](auto bit) { return bit.has_value(); })) {
        throw std::runtime_error("The running controller has no links to the scanned channels");
    }
    auto receiver = std::make_unique<OutputReceiver>(bus.controller, bus.local_net_id, boot_configuration_tag(xml), true);
    auto status = receiver->status();
    require_kind(status.kind);
    for (std::size_t i = 0; i < image_bits.size(); ++i) {
        if (!image_bits[i]) continue;
        const auto& channel = view.channels[i];
        const auto extent = status.extended ? (channel.output ? status.output_image.size() : status.input_image.size()) * 8 : 32;
        if (std::uint64_t(*image_bits[i]) + channel.bit_length > extent) {
            throw std::runtime_error("Configured channel exceeds the running controller image");
        }
    }
    if (status.kind == ProgramKind::io) status = clear_receiver(*receiver, view.timeout);
    lock.lock();
    for (std::size_t i = 0; i < image_bits.size(); ++i) state_.channels[i].receiver_bit = image_bits[i];
    receiver_ = std::move(receiver);
    extended_receiver_ = status.extended;
    output_image_bytes_ = status.extended ? status.output_image.size() : 4;
    last_acknowledged_ = status.acknowledged;
    last_acknowledgment_ = Clock::now();
    state_.hardware_error.clear();
    state_.active = true;
    apply_receiver_status(status);
}

void Gateway::deactivate()
{
    std::scoped_lock runtime(runtime_mutex_);
    std::unique_lock lock(mutex_);
    state_.hardware_error.clear();
    const auto timeout = state_.timeout;
    const auto standalone = state_.standalone;
    auto receiver = std::move(receiver_);
    reset_outputs();
    lock.unlock();
    if (receiver && !standalone) clear_receiver(*receiver, timeout);
}

void Gateway::set_program_running(bool running)
{
    std::scoped_lock runtime(runtime_mutex_);
    std::unique_lock lock(mutex_);
    if (state_.simulated || state_.bus.controller.net_id.empty()) {
        throw std::invalid_argument("Select a hardware controller before controlling a standalone program");
    }
    const auto view = state_;
    if (state_.active && !state_.standalone) throw std::invalid_argument("The selected program is an I/O receiver, not a standalone sketch");
    lock.unlock();
    ReceiverStatus status;
    if (receiver_) status = receiver_->set_sketch_running(running);
    else {
        const auto xml = read_boot_configuration(view.bus.controller, view.bus.local_net_id);
        OutputReceiver receiver(view.bus.controller, view.bus.local_net_id, boot_configuration_tag(xml), true);
        status = receiver.set_sketch_running(running);
    }
    lock.lock();
    apply_receiver_status(status);
    last_acknowledged_ = status.acknowledged;
    last_acknowledgment_ = Clock::now();
    state_.hardware_error.clear();
}

ProgramDiagnostics Gateway::program_diagnostics()
{
    std::scoped_lock runtime(runtime_mutex_);
    const auto current = view();
    if (current.simulated || current.bus.controller.net_id.empty()) throw std::invalid_argument("Select a hardware controller first");
    if (receiver_) return receiver_->diagnostics();
    const auto xml = read_boot_configuration(current.bus.controller, current.bus.local_net_id);
    return OutputReceiver(current.bus.controller, current.bus.local_net_id, boot_configuration_tag(xml), true).diagnostics();
}

void Gateway::set_program_variable(unsigned index, unsigned scalar, std::string_view value)
{
    std::scoped_lock runtime(runtime_mutex_);
    const auto current = view();
    if (current.simulated || current.bus.controller.net_id.empty()) throw std::invalid_argument("Select a hardware controller first");
    std::unique_ptr<OutputReceiver> temporary;
    auto* receiver = receiver_.get();
    if (!receiver) {
        const auto xml = read_boot_configuration(current.bus.controller, current.bus.local_net_id);
        temporary = std::make_unique<OutputReceiver>(current.bus.controller, current.bus.local_net_id, boot_configuration_tag(xml), true);
        receiver = temporary.get();
    }
    const auto snapshot = receiver->diagnostics();
    if (index >= snapshot.variables.size() || scalar > unsigned(ProcessImageScalar::f64)
        || unsigned(snapshot.variables[index].scalar) != scalar || snapshot.variables[index].readonly) {
        throw std::invalid_argument("Select a writable program variable with its declared type");
    }
    receiver->command(ProcessCommandKind::write_variable, index, scalar, parse_value(Type(scalar), value));
}

void Gateway::set_program_budget(std::chrono::milliseconds budget, bool hard)
{
    if (budget.count() < 0 || budget.count() > 60000) throw std::invalid_argument("Program budget range is 0 to 60000 ms");
    std::scoped_lock runtime(runtime_mutex_);
    const auto current = view();
    if (current.simulated || current.bus.controller.net_id.empty()) throw std::invalid_argument("Select a hardware controller first");
    std::unique_ptr<OutputReceiver> temporary;
    auto* receiver = receiver_.get();
    if (!receiver) {
        const auto xml = read_boot_configuration(current.bus.controller, current.bus.local_net_id);
        temporary = std::make_unique<OutputReceiver>(current.bus.controller, current.bus.local_net_id, boot_configuration_tag(xml), true);
        receiver = temporary.get();
    }
    receiver->command(hard ? ProcessCommandKind(4) : ProcessCommandKind::cycle_budget, 0, 0, budget.count());
}

void Gateway::clear_program_log()
{
    std::scoped_lock runtime(runtime_mutex_);
    const auto current = view();
    if (current.simulated || current.bus.controller.net_id.empty()) throw std::invalid_argument("Select a hardware controller first");
    if (receiver_) receiver_->command(ProcessCommandKind::clear_log);
    else {
        const auto xml = read_boot_configuration(current.bus.controller, current.bus.local_net_id);
        OutputReceiver(current.bus.controller, current.bus.local_net_id, boot_configuration_tag(xml), true).command(ProcessCommandKind::clear_log);
    }
}

void Gateway::reset_outputs()
{
    state_.active = false;
    simulated_watchdog_ = {};
    sequence_ = 0;
    for (auto& output : outputs_) output = {};
    std::fill(state_.overridden.begin(), state_.overridden.end(), false);
    std::fill(state_.manual_values.begin(), state_.manual_values.end(), std::nullopt);
    std::fill(state_.values.begin(), state_.values.end(), 0);
}

void Gateway::set_simulated_link(bool connected)
{
    std::scoped_lock lock(mutex_);
    if (!state_.simulated) throw std::invalid_argument("Link interruption is available in the simulator");
    state_.simulated_link = connected;
}

void Gateway::require_active() const
{
    if (!state_.active) throw ModbusError(0x0b, "No active I/O configuration");
}

void Gateway::cycle(Clock::time_point now)
{
    std::scoped_lock runtime(runtime_mutex_);
    std::unique_lock lock(mutex_);
    if (!state_.active) return;
    if (receiver_) {
        lock.unlock();
        cycle_receiver(now);
        return;
    }

    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch());
    const auto now_ms = static_cast<std::uint32_t>(millis.count());
    bool received = false;
    if (state_.simulated_link) {
        if (++sequence_ == 0) ++sequence_;
        received = simulated_watchdog_.accept(sequence_, state_.timeout.count(), now_ms);
    }
    const bool live = simulated_watchdog_.live(now_ms);
    std::uint64_t loopback = 0;
    for (std::size_t i = 0; i < state_.channels.size(); ++i) {
        const auto& channel = state_.channels[i];
        if (!channel.output) continue;
        const auto desired = desired_value(i, now);
        if (received) state_.values[i] = desired;
        if (!live) state_.values[i] = 0;
        if (channel.id == "onboard.do.1") loopback = state_.values[i];
    }
    for (std::size_t i = 0; i < state_.channels.size(); ++i) {
        if (state_.channels[i].id == "onboard.di.1") state_.values[i] = loopback;
    }
}

std::uint64_t Gateway::desired_value(std::size_t i, Clock::time_point now)
{
    auto& output = outputs_[i];
    if (output.written && now - *output.written >= state_.timeout) output.written.reset();
    if (state_.overridden[i]) return *state_.manual_values[i];
    return output.written ? output.desired : 0;
}

void Gateway::apply_receiver_status(const ReceiverStatus& status)
{
    state_.standalone = status.kind == ProgramKind::sketch;
    state_.program_running = state_.standalone && status.running;
    state_.program_extended = status.extended;
    state_.program_fault = status.fault;
    state_.last_cycle_us = status.last_cycle_us;
    state_.max_cycle_us = status.max_cycle_us;
    for (std::size_t i = 0; i < state_.channels.size(); ++i) {
        const auto& channel = state_.channels[i];
        if (!channel.receiver_bit) continue;
        if (status.extended) {
            state_.values[i] = image_value(channel.output ? status.output_image : status.input_image,
                                          *channel.receiver_bit, channel.bit_length);
            state_.values[i] = channel_raw(channel, state_.values[i]);
        } else {
            const auto bits = channel.output ? status.outputs : status.inputs;
            const auto mask = channel.bit_length == 64 ? UINT64_MAX : (std::uint64_t{1} << channel.bit_length) - 1;
            state_.values[i] = (std::uint64_t(bits) >> *channel.receiver_bit) & mask;
        }
    }
}

void Gateway::cycle_receiver(Clock::time_point now)
{
    std::unique_lock lock(mutex_);
    const auto timeout = state_.timeout;
    const auto standalone = state_.standalone;
    const bool extended = extended_receiver_;
    std::vector<std::uint8_t> image(output_image_bytes_, 0);
    for (std::size_t i = 0; !standalone && i < state_.channels.size(); ++i) {
        const auto& channel = state_.channels[i];
        if (!channel.output || !channel.receiver_bit) continue;
        const auto raw = desired_value(i, now);
        const auto mask = channel.bit_length == 64 ? UINT64_MAX : (std::uint64_t{1} << channel.bit_length) - 1;
        image_value(image, *channel.receiver_bit, channel.bit_length, raw & mask);
    }
    lock.unlock();
    try {
        const auto legacy_word = [&] {
            std::uint32_t word = 0;
            for (unsigned i = 0; i < image.size() && i < 4; ++i) word |= std::uint32_t(image[i]) << (8 * i);
            return word;
        };
        const auto status = standalone ? receiver_->status() : extended ? receiver_->send(timeout, image)
                                                                               : receiver_->send(timeout, legacy_word());
        if ((status.kind == ProgramKind::sketch) != standalone) {
            throw std::runtime_error("The controller program changed while the gateway was active");
        }
        if (status.acknowledged != last_acknowledged_) {
            last_acknowledged_ = status.acknowledged;
            last_acknowledgment_ = now;
        } else if (now - last_acknowledgment_ >= (standalone ? std::max(timeout, std::chrono::milliseconds(1000)) : timeout)) {
            throw std::runtime_error(standalone ? "The standalone program heartbeat stopped"
                : "The controller did not acknowledge new images within the watchdog interval");
        }
        lock.lock();
        apply_receiver_status(status);
    } catch (const std::exception& error) {
        receiver_.reset();
        lock.lock();
        reset_outputs();
        state_.hardware_error = error.what();
    }
}

std::size_t Gateway::override_channel(std::string_view id) const
{
    require_active();
    if (state_.standalone) throw std::invalid_argument("A standalone program owns its outputs; overrides are unavailable");
    const auto i = channel(id);
    if (!state_.channels[i].output) throw std::invalid_argument("Only output channels support overrides");
    if (!channel_available(state_, state_.channels[i])) throw std::invalid_argument("This output has no confirmed link");
    return i;
}

void Gateway::set_override_enabled(const std::string& id, bool enabled)
{
    std::scoped_lock lock(mutex_);
    const auto i = override_channel(id);
    if (enabled && !state_.manual_values[i]) state_.manual_values[i] = state_.values[i];
    state_.overridden[i] = enabled;
}

void Gateway::set_override_value(const std::string& id, std::string_view value)
{
    std::scoped_lock lock(mutex_);
    const auto i = override_channel(id);
    if (!state_.overridden[i]) throw std::invalid_argument("Enable Override before setting a manual value");
    const auto& channel = state_.channels[i];
    const auto raw = parse_value(channel.type, value);
    if (!fits_pdo(channel, raw)) {
        throw std::invalid_argument("Value exceeds the PDO bit width");
    }
    state_.manual_values[i] = raw;
}

View Gateway::view()
{
    std::scoped_lock lock(mutex_);
    return state_;
}

std::vector<std::uint16_t> Gateway::read(Area area, unsigned address, unsigned count)
{
    std::scoped_lock lock(mutex_);
    require_active();
    std::vector<std::uint16_t> words;
    words.reserve(count);
    for (const auto& channel : state_.channels) {
        if (channel.area != area || !channel_available(state_, channel)) continue;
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
    if (state_.standalone) throw ModbusError(1, "A standalone program owns its outputs; Modbus access is read-only");
    const auto stop = address + values.size();
    std::vector<std::pair<std::size_t, std::uint64_t>> batch;
    auto cursor = address;
    for (std::size_t i = 0; i < state_.channels.size() && cursor < stop; ++i) {
        const auto& channel = state_.channels[i];
        if (!channel.output || channel.area != area || channel.address != cursor
            || !channel_available(state_, channel)) continue;
        const auto end = cursor + width(channel);
        if (end > stop) throw ModbusError(2, "Write all registers of a scalar together");
        std::uint64_t raw = 0;
        for (; cursor < end; ++cursor) raw = (raw << 16) | values[cursor - address];
        if ((channel.type == Type::boolean && raw > 1)
            || !fits_pdo(channel, raw)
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
}
}
