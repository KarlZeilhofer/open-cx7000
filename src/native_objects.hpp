#pragma once

#include <tinyxml2.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace cx7000::native {
using Bytes = std::vector<std::uint8_t>;
using Span = std::span<const std::uint8_t>;
inline void require(bool condition, const char* reason)
{
    if (!condition) throw std::runtime_error(std::string("Native topology: ") + reason);
}
inline Span part(Span bytes, std::size_t offset, std::size_t size)
{
    require(offset <= bytes.size() && size <= bytes.size() - offset, "truncated binary object");
    return bytes.subspan(offset, size);
}
inline std::uint32_t word(Span bytes, std::size_t offset, unsigned size = 4)
{
    std::uint32_t result = 0;
    require(size <= 4, "invalid integer width");
    const auto data = part(bytes, offset, size);
    for (unsigned i = 0; i < size; ++i) result |= std::uint32_t(data[i]) << (8 * i);
    return result;
}
inline void patch(Bytes& bytes, std::size_t offset, std::uint32_t value, unsigned size = 4)
{
    part(bytes, offset, size);
    require(size <= 4, "invalid integer width");
    for (unsigned i = 0; i < size; ++i) bytes[offset + i] = std::uint8_t(value >> (8 * i));
}
inline void append(Bytes& bytes, std::uint32_t value, unsigned size = 4)
{
    const auto offset = bytes.size();
    bytes.resize(offset + size);
    patch(bytes, offset, value, size);
}
inline std::string_view text(const tinyxml2::XMLElement* parent, const char* name)
{
    const auto* child = parent ? parent->FirstChildElement(name) : nullptr;
    return child && child->GetText() ? child->GetText() : "";
}
inline Bytes unhex(std::string_view text)
{
    require(text.size() % 2 == 0, "odd hexadecimal object size");
    Bytes result(text.size() / 2);
    for (std::size_t i = 0; i < result.size(); ++i) {
        unsigned value{};
        const auto* start = text.data() + i * 2;
        const auto parsed = std::from_chars(start, start + 2, value, 16);
        require(parsed.ec == std::errc{} && parsed.ptr == start + 2, "invalid hexadecimal object");
        result[i] = std::uint8_t(value);
    }
    return result;
}
inline std::string hex(Span data)
{
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result(data.size() * 2, '0');
    for (std::size_t i = 0; i < data.size(); ++i) {
        result[i * 2] = digits[data[i] >> 4]; result[i * 2 + 1] = digits[data[i] & 15];
    }
    return result;
}

struct Object {
    std::uint32_t id{}, type{};
    Bytes bytes;
    std::map<unsigned, std::pair<std::size_t, std::size_t>> fields;
    struct Parameter { unsigned tag, flags; std::size_t data, size; };
    std::vector<Parameter> parameters{};
    Span field(unsigned tag) const
    {
        const auto found = fields.find(tag);
        return found == fields.end() ? Span{} : part(bytes, found->second.first, found->second.second);
    }
    std::vector<Span> values(unsigned tag) const
    {
        std::vector<Span> result;
        for (const auto& parameter : parameters) if (parameter.tag == tag) result.push_back(part(bytes, parameter.data, parameter.size));
        return result;
    }

};

inline Object object(Bytes bytes)
{
    require(bytes.size() >= 180 && bytes.size() == 180ULL + word(bytes, 176), "invalid object extent");
    Object result{word(bytes, 16), word(bytes, 4) == 0 && word(bytes, 8) == 0xf0 && word(bytes, 12) == 0x64000000
                    ? word(bytes, 0) : 0, std::move(bytes), {}};
    if (result.bytes.size() == 180) return result;
    const auto count = word(result.bytes, 184);
    require(count <= (result.bytes.size() - 192) / 12, "invalid parameter count");
    std::size_t offset = 192;
    for (unsigned i = 0; i < count; ++i) {
        const auto tag = word(result.bytes, offset + 4), size = word(result.bytes, offset + 8);
        offset += 12;
        part(result.bytes, offset, size);
        const auto flags = word(result.bytes, offset - 12);
        const bool repeated_frame = result.type == 0x03020001 && tag == 0x03021003 && flags == 0;
        require(result.fields.emplace(tag, std::pair{offset, size}).second || repeated_frame, "duplicate parameter");
        result.parameters.push_back({tag, flags, offset, size});
        offset += size;
        if (i + 1 != count || offset != result.bytes.size()) offset = (offset + 3) & ~std::size_t(3);
    }
    const bool padded_native_novram = (result.type == 0x03010062 || result.type == 0x03010068)
        && offset <= result.bytes.size() && result.bytes.size() - offset == 16
        && std::all_of(result.bytes.begin() + offset, result.bytes.end(), [](auto byte) { return byte == 0; });
    require(offset == result.bytes.size() || padded_native_novram, "invalid parameter tail");
    return result;
}

inline Object replace(const Object& original, const std::map<unsigned, Bytes>& changed,
                      const std::map<unsigned, std::vector<Bytes>>& repeated = {})
{
    if (changed.empty() && repeated.empty()) return original;
    Bytes result(original.bytes.begin(), original.bytes.begin() + 180);
    append(result, 0); append(result, 0); append(result, original.bytes.size() >= 192 ? word(original.bytes, 188) : 0);
    auto pending = changed;
    auto pending_repeated = repeated;
    for (const auto& [tag, values] : repeated) {
        require(!changed.contains(tag) && original.type == 0x03020001 && tag == 0x03021003,
                "unsupported repeated parameter replacement");
    }
    unsigned count = 0;
    const auto add = [&](unsigned tag, unsigned flags, Span data) {
        append(result, flags); append(result, tag); append(result, data.size());
        result.insert(result.end(), data.begin(), data.end());
        result.resize((result.size() + 3) & ~std::size_t(3), 0);
        ++count;
    };
    std::set<unsigned> replaced;
    for (const auto& parameter : original.parameters) {
        const auto tag = parameter.tag;
        if (replaced.contains(tag)) continue;
        if (const auto frames = pending_repeated.find(tag); frames != pending_repeated.end()) {
            require(parameter.flags == 0, "unsupported native frame parameter flags");
            for (const auto& data : frames->second) add(tag, 0, data);
            pending_repeated.erase(frames); replaced.insert(tag);
        } else if (const auto found = pending.find(tag); found != pending.end()) {
            add(tag, parameter.flags, found->second);
            pending.erase(found); replaced.insert(tag);
        } else add(tag, parameter.flags, part(original.bytes, parameter.data, parameter.size));
    }
    for (const auto& [tag, data] : pending) add(tag, 0, data);
    for (const auto& [tag, frames] : pending_repeated) for (const auto& data : frames) add(tag, 0, data);
    // Preserve the known opaque padding on native NOVRAM backend records.
    if (!original.parameters.empty()) {
        const auto& last = original.parameters.back();
        const auto end = (last.data + last.size + 3) & ~std::size_t(3);
        if ((original.type == 0x03010062 || original.type == 0x03010068) && end <= original.bytes.size()
            && original.bytes.size() - end == 16) result.insert(result.end(), original.bytes.begin() + end, original.bytes.end());
    }
    patch(result, 176, result.size() - 180); patch(result, 180, result.size() - 192);
    patch(result, 184, count);
    return object(std::move(result));
}

struct Project {
    tinyxml2::XMLDocument document;
    tinyxml2::XMLElement* commands{};
    std::vector<Object> objects;
    std::map<unsigned, tinyxml2::XMLElement*> nodes;

    explicit Project(std::string_view xml)
    {
        require(document.Parse(xml.data(), xml.size()) == tinyxml2::XML_SUCCESS, "invalid boot XML");
        auto* root = document.FirstChildElement("TcBootProject");
        require(root && root->Attribute("Platform", "TwinCAT OS (ARMV7-M)"), "unsupported platform");
        commands = root->FirstChildElement("InitCmds");
        require(commands, "missing initialization commands");
        for (auto* node = commands->FirstChildElement("InitCmd"); node; node = node->NextSiblingElement("InitCmd")) {
            if (text(node, "port") != "10" || text(node, "iGrp") != "3") continue;
            auto parsed = object(unhex(text(node, "data")));
            require(nodes.emplace(parsed.id, node).second, "duplicate object identity");
            objects.push_back(std::move(parsed));
        }
    }
    void update(const Object& item)
    {
        const auto found = nodes.find(item.id);
        require(found != nodes.end(), "unknown object update");
        auto* data = found->second->FirstChildElement("data");
        require(data, "missing object payload");
        data->SetText(hex(item.bytes).c_str());
    }
    std::string xml()
    {
        tinyxml2::XMLPrinter printer;
        document.Print(&printer);
        return {printer.CStr(), static_cast<std::size_t>(printer.CStrSize() - 1)};
    }
};
}
