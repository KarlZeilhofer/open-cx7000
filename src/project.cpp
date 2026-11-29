#include "cx7000/project.hpp"
#include "cx7000/process_image.hpp"

#include <rapidjson/document.h>

#include <algorithm>
#include <array>
#include <stdexcept>

namespace cx7000 {
namespace {
using Value = rapidjson::Value;
const Value& member(const Value& parent, const char* key)
{
    if (!parent.IsObject() || !parent.HasMember(key)) throw std::invalid_argument(std::string("Configuration is missing ") + key);
    return parent[key];
}
unsigned number(const Value& parent, const char* key)
{
    const auto& value = member(parent, key);
    if (!value.IsUint()) throw std::invalid_argument(std::string("Configuration requires an unsigned integer: ") + key);
    return value.GetUint();
}
std::string string(const Value& parent, const char* key)
{
    const auto& value = member(parent, key);
    if (!value.IsString()) throw std::invalid_argument(std::string("Configuration requires text: ") + key);
    std::string result(value.GetString(), value.GetStringLength());
    if (result.find('\0') != std::string::npos) throw std::invalid_argument("Configuration text contains null bytes");
    return result;
}
}

View import_configuration(std::string_view json)
{
    rapidjson::Document document;
    document.Parse(json.data(), json.size());
    if (document.HasParseError() || !document.IsObject() || number(document, "schema_version") != 1
        || string(document, "mode") != "hardware") throw std::invalid_argument("Expected a hardware configuration export, schema version 1");
    const auto& controller = member(document, "controller");
    Bus bus;
    bus.controller = {string(controller, "ipv4"), string(controller, "ams_net_id"), string(controller, "name")};
    bus.master_net_id = string(controller, "ebus_ams_net_id");
    bus.local_net_id = controller.HasMember("local_ams_net_id") ? string(controller, "local_ams_net_id") : "127.0.0.1.1.1";
    const auto& terminals = member(controller, "terminals");
    if (!terminals.IsArray() || terminals.Size() > 4096) throw std::invalid_argument("Invalid terminal inventory");
    for (const auto& value : terminals.GetArray()) {
        Terminal terminal;
        terminal.position = number(value, "position");
        terminal.station = value.HasMember("station") ? number(value, "station") : 1000 + terminal.position;
        terminal.identity = {number(value, "vendor"), number(value, "product"), number(value, "revision")};
        terminal.serial = number(value, "serial");
        terminal.model = string(value, "model");
        if (value.HasMember("dc_mode")) terminal.dc_mode = string(value, "dc_mode");
        if (value.HasMember("pdo_assignment")) {
            const auto& assignment = member(value, "pdo_assignment");
            if (!assignment.IsArray() || assignment.Size() > 16) throw std::invalid_argument("Invalid PDO assignment table");
            for (const auto& entry : assignment.GetArray()) {
                const auto manager = number(entry, "sm");
                if (manager > 15 || !terminal.pdo_assignment.emplace(manager, std::vector<unsigned>{}).second) throw std::invalid_argument("Invalid or duplicate SyncManager");
                const auto& pdos = member(entry, "pdos");
                if (!pdos.IsArray() || pdos.Size() > 1024) throw std::invalid_argument("Invalid PDO selection");
                for (const auto& pdo : pdos.GetArray()) {
                    if (!pdo.IsUint() || pdo.GetUint() > 65535) throw std::invalid_argument("Invalid PDO index");
                    terminal.pdo_assignment.at(manager).push_back(pdo.GetUint());
                }
            }
        }
        if (terminal.position != bus.configured.size() + 1 || terminal.station > 65535) throw std::invalid_argument("Invalid terminal position or station");
        bus.configured.push_back(std::move(terminal));
    }
    // This field is an expected count in the offline plan, never a live scan.
    bus.physical_count = bus.configured.size();
    const auto& values = member(document, "channels");
    if (!values.IsArray() || values.Size() > 65536) throw std::invalid_argument("Invalid I/O channel directory");
    std::vector<Channel> channels;
    for (const auto& value : values.GetArray()) {
        Channel channel;
        channel.id = string(value, "id"); channel.name = string(value, "name"); channel.terminal = string(value, "terminal");
        const auto direction = string(value, "direction");
        if (direction != "input" && direction != "output") throw std::invalid_argument("Invalid channel direction");
        channel.output = direction == "output";
        const auto type = string(value, "type");
        bool matched = false;
        for (unsigned i = 0; i <= unsigned(Type::f64); ++i) {
            if (type_name(Type(i)) == type) { channel.type = Type(i); matched = true; break; }
        }
        if (!matched) throw std::invalid_argument("Unsupported channel scalar type");
        channel.station = number(value, "terminal_position"); channel.pdo = number(value, "pdo_index");
        channel.index = number(value, "object_index"); channel.subindex = number(value, "subindex");
        channel.bit_offset = number(value, "sync_manager_bit_offset"); channel.bit_length = number(value, "bit_length");
        if (channel.station > bus.configured.size() || channel.index > 65535 || channel.subindex > 255
            || channel.pdo > 65535 || !channel.bit_length || channel.bit_length > 64) throw std::invalid_argument("Invalid channel PDO address or size");
        channels.push_back(std::move(channel));
    }
    Gateway gateway(false);
    (void)process_image_layout(channels);
    gateway.preview(std::move(bus), std::move(channels));
    if (document.HasMember("watchdog_ms")) gateway.timeout(std::chrono::milliseconds(number(document, "watchdog_ms")));
    return gateway.view();
}
}
