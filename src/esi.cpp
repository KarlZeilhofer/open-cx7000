#include "cx7000/gateway.hpp"

#include <tinyxml2.h>

#include <algorithm>
#include <charconv>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>

namespace cx7000 {
namespace {
using tinyxml2::XMLElement;

std::string_view text(const XMLElement* node, const char* key)
{
    const auto* child = node ? node->FirstChildElement(key) : nullptr;
    return child && child->GetText() ? child->GetText() : "";
}

unsigned number(std::string_view input)
{
    int base = 10;
    if (input.starts_with("#x") || input.starts_with("0x")) {
        input.remove_prefix(2);
        base = 16;
    }
    unsigned value{};
    const auto* end = input.data() + input.size();
    auto result = std::from_chars(input.data(), end, value, base);
    if (input.empty() || result.ec != std::errc{} || result.ptr != end) {
        throw std::runtime_error("Invalid ESI integer: " + std::string(input));
    }
    return value;
}

std::string_view attr(const XMLElement* node, const char* name)
{
    const char* value = node->Attribute(name);
    return value ? value : "";
}

std::optional<Type> data_type(std::string_view type, unsigned bits)
{
    static const std::map<std::string_view, Type> types{
        {"BOOL", Type::boolean}, {"BIT", Type::boolean},
        {"SINT", Type::i8}, {"USINT", Type::u8}, {"BYTE", Type::u8},
        {"INT", Type::i16}, {"UINT", Type::u16}, {"WORD", Type::u16},
        {"DINT", Type::i32}, {"UDINT", Type::u32}, {"DWORD", Type::u32},
        {"LINT", Type::i64}, {"ULINT", Type::u64}, {"LWORD", Type::u64},
        {"REAL", Type::f32}, {"LREAL", Type::f64}
    };
    if (auto it = types.find(type); it != types.end()) {
        if (bits == 1 && it->second == Type::boolean) return it->second;
        if (bits == 8 && (it->second == Type::i8 || it->second == Type::u8)) return it->second;
        if (it->second != Type::boolean && bits == register_width(it->second) * 16) return it->second;
    }
    return {};
}

std::vector<Channel> parse_device(const XMLElement* device, const Terminal& terminal)
{
    std::vector<Channel> channels;
    for (bool output : {false, true}) {
        const auto* list = output ? "RxPdo" : "TxPdo";
        std::map<unsigned, unsigned> offsets;
        for (auto* pdo = device->FirstChildElement(list); pdo; pdo = pdo->NextSiblingElement(list)) {
            const auto manager = attr(pdo, "Sm");
            if (manager.empty()) continue;
            auto& bit = offsets[number(manager)];
            const auto pdo_index = number(text(pdo, "Index"));
            for (auto* entry = pdo->FirstChildElement("Entry"); entry; entry = entry->NextSiblingElement("Entry")) {
                const auto index = number(text(entry, "Index"));
                const auto bits = number(text(entry, "BitLen"));
                if (index) {
                    const auto type = data_type(text(entry, "DataType"), bits);
                    if (!type) throw std::runtime_error(terminal.model + " has a non-scalar or unsupported default PDO");
                    const auto subindex = number(text(entry, "SubIndex"));
                    Channel ch;
                    ch.id = "ebus." + std::to_string(terminal.position) + "." + (output ? "rx." : "tx.")
                        + std::to_string(pdo_index) + "." + std::to_string(index) + "." + std::to_string(subindex);
                    ch.name = std::string(text(pdo, "Name"));
                    const auto name = text(entry, "Name");
                    if (!ch.name.empty() && !name.empty()) ch.name += " / ";
                    ch.name += name;
                    if (ch.name.empty()) ch.name = ch.id;
                    ch.terminal = terminal.model;
                    ch.output = output;
                    ch.type = *type;
                    ch.station = terminal.position;
                    ch.pdo = pdo_index;
                    ch.index = index;
                    ch.subindex = subindex;
                    ch.bit_offset = bit;
                    ch.bit_length = bits;
                    channels.push_back(std::move(ch));
                }
                bit += bits;
            }
        }
    }
    return channels;
}
}

std::vector<Channel> catalog_channels(Bus& bus, const std::filesystem::path& catalog)
{
    auto channels = onboard_channels();
    if (bus.configured.empty()) return channels;
    if (catalog.empty()) throw std::runtime_error("Supply an ESI directory to resolve the detected terminals");
    std::set<Identity> unresolved;
    for (const auto& terminal : bus.configured) unresolved.insert(terminal.identity);
    std::vector<std::filesystem::path> entries;
    for (const auto& path : std::filesystem::directory_iterator(catalog)) {
        if (path.is_regular_file() && path.path().extension() == ".xml") entries.push_back(path.path());
    }
    std::sort(entries.begin(), entries.end());
    std::map<Identity, std::pair<std::string, std::vector<Channel>>> layouts;
    for (const auto& path : entries) {
        tinyxml2::XMLDocument doc;
        if (doc.LoadFile(path.c_str()) != tinyxml2::XML_SUCCESS) {
            throw std::runtime_error("Could not parse ESI " + path.filename().string());
        }
        const auto* root = doc.FirstChildElement("EtherCATInfo");
        if (!root) continue;
        const auto vendor = number(text(root->FirstChildElement("Vendor"), "Id"));
        const auto* descriptions = root->FirstChildElement("Descriptions");
        if (!descriptions || !descriptions->FirstChildElement("Devices")) continue;
        const auto* devices = descriptions->FirstChildElement("Devices");
        for (auto* node = devices->FirstChildElement("Device"); node; node = node->NextSiblingElement("Device")) {
            const auto* type = node->FirstChildElement("Type");
            if (!type || attr(type, "ProductCode").empty() || attr(type, "RevisionNo").empty()) continue;
            const Identity key{vendor, number(attr(type, "ProductCode")), number(attr(type, "RevisionNo"))};
            if (!unresolved.contains(key)) continue;
            const std::string model = type->GetText() ? type->GetText() : "";
            auto& layout = layouts[key];
            layout.first = model;
            for (auto& terminal : bus.configured) {
                if (terminal.identity != key) continue;
                terminal.model = model;
                auto parsed = parse_device(node, terminal);
                layout.second.insert(layout.second.end(), std::make_move_iterator(parsed.begin()),
                                     std::make_move_iterator(parsed.end()));
            }
            unresolved.erase(key);
        }
        if (unresolved.empty()) break;
    }
    if (!unresolved.empty()) throw std::runtime_error("At least one detected hardware revision is missing from the ESI catalog");
    for (auto& [identity, layout] : layouts) {
        channels.insert(channels.end(), std::make_move_iterator(layout.second.begin()),
                        std::make_move_iterator(layout.second.end()));
    }
    std::stable_sort(channels.begin(), channels.end(), [](const auto& a, const auto& b) {return a.station < b.station;});
    return channels;
}
}
