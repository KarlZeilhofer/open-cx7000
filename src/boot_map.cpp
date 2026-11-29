#include "cx7000/boot_map.hpp"
#include "cx7000/io_compiler.hpp"
#include "cx7000/process_image.hpp"
#include "cx7000/native_topology.hpp"
#include "cx7000/native_retain_config.hpp"

#include <tinyxml2.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <tuple>

namespace cx7000 {
namespace {
using tinyxml2::XMLElement;
using Bytes = std::span<const std::uint8_t>;
constexpr unsigned plc_class = 0x08500001;
constexpr unsigned link_class = 0x01020060;
constexpr unsigned onboard_class = 0x031200e0;
constexpr unsigned mailbox_class = 0x03021016;
constexpr unsigned image_class = 0x03000022;
constexpr unsigned source_image = 0x03002030;
constexpr unsigned destination_image = 0x03002031;
constexpr unsigned input_copies = 0x01020062;
constexpr unsigned output_copies = 0x01020063;
constexpr unsigned copy_names = 0x01028066;

[[noreturn]] void invalid(const char* message)
{
    throw std::runtime_error(std::string("CX7000 boot map: ") + message);
}

Bytes part(Bytes bytes, std::size_t offset, std::size_t count)
{
    if (offset > bytes.size() || count > bytes.size() - offset) invalid("truncated binary record");
    return bytes.subspan(offset, count);
}

std::uint32_t le(Bytes bytes, std::size_t offset = 0, unsigned count = 4)
{
    std::uint32_t value = 0;
    unsigned shift = 0;
    for (auto byte : part(bytes, offset, count)) {
        value |= std::uint32_t(byte) << shift;
        shift += 8;
    }
    return value;
}

std::string_view raw(Bytes bytes)
{
    return bytes.empty() ? std::string_view{} : std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::string_view text(const XMLElement* parent, const char* tag)
{
    const auto* item = parent ? parent->FirstChildElement(tag) : nullptr;
    return item && item->GetText() ? item->GetText() : "";
}

std::uint32_t number(std::string_view text)
{
    const bool hex = text.starts_with("#x") || text.starts_with("0x");
    if (hex) text.remove_prefix(2);
    std::int64_t value = 0;
    if (text.empty()) invalid("missing integer");
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value, hex ? 16 : 10);
    if (result.ec != std::errc{} || result.ptr != end || value < INT32_MIN || value > UINT32_MAX) {
        invalid("malformed integer");
    }
    return static_cast<std::uint32_t>(value);
}

std::vector<std::uint8_t> decode_hex(std::string_view text)
{
    if (text.empty() || text.size() % 2) invalid("malformed create-object payload");
    std::vector<std::uint8_t> bytes;
    bytes.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        unsigned byte = 0;
        const auto* end = text.data() + i + 2;
        const auto parsed = std::from_chars(end - 2, end, byte, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != end) invalid("malformed object byte");
        bytes.push_back(static_cast<std::uint8_t>(byte));
    }
    return bytes;
}

struct Object {
    std::uint32_t id;
    std::uint32_t type;
    std::vector<std::uint8_t> bytes;
    std::map<unsigned, std::pair<std::size_t, std::size_t>> fields;

    Bytes field(unsigned tag) const
    {
        const auto it = fields.find(tag);
        if (it == fields.end()) return {};
        const auto [start, size] = it->second;
        return part(bytes, start, size);
    }
};

Object decode_object(std::vector<std::uint8_t> bytes)
{
    constexpr unsigned header_size = 180;
    constexpr unsigned parameter_header = 12;
    const auto length = le(bytes, header_size - 4);
    if (bytes.size() != header_size + std::size_t(length)) invalid("incorrect create-object length");
    const bool known_namespace = le(bytes, 4) == 0 && le(bytes, 8) == 0xf0 && le(bytes, 12) == 0x64000000;
    Object object{le(bytes, 16), known_namespace ? le(bytes) : 0, std::move(bytes), {}};
    if (!length) return object;
    const auto count = le(object.bytes, header_size + 4);
    std::size_t offset = header_size + parameter_header;
    for (unsigned i = 0; i < count; ++i) {
        const auto tag = le(object.bytes, offset + 4);
        const auto size = le(object.bytes, offset + 8);
        offset += parameter_header;
        part(object.bytes, offset, size);
        const bool repeated_frame = object.type == 0x03020001 && tag == 0x03021003 && le(object.bytes, offset - 12) == 0;
        if (!object.fields.emplace(tag, std::pair{offset, size}).second && !repeated_frame) invalid("duplicate object parameter");
        offset += size;
        if (i + 1 != count || offset != object.bytes.size()) offset = (offset + 3) & ~std::size_t(3);
    }
    const bool padded_native_novram = (object.type == 0x03010062 || object.type == 0x03010068)
        && offset <= object.bytes.size() && object.bytes.size() - offset == 16
        && std::all_of(object.bytes.begin() + offset, object.bytes.end(), [](auto byte) { return byte == 0; });
    if (offset != object.bytes.size() && !padded_native_novram) invalid("incorrect parameter extent");
    return object;
}

const Object& find_object(const std::vector<Object>& objects, unsigned type, unsigned id = 0)
{
    const auto matches = [&](const Object& object) { return object.type == type && (!id || object.id == id); };
    const auto first = std::find_if(objects.begin(), objects.end(), matches);
    if (first == objects.end() || std::any_of(first + 1, objects.end(), matches)) {
        invalid("required object is absent or ambiguous");
    }
    return *first;
}

using Pdos = std::map<std::tuple<unsigned, bool, unsigned>, ReceiverBinding>;

void add_pdo(Pdos& pdos, unsigned image, unsigned offset, ReceiverBinding pdo)
{
    if (!pdo.bit_count || offset > UINT32_MAX - pdo.bit_count) invalid("invalid PDO span");
    const auto key = std::tuple{image, pdo.output, offset};
    const auto next = pdos.lower_bound(key);
    const auto same_area = [&](const auto& entry) {
        return std::get<0>(entry.first) == image && entry.second.output == pdo.output;
    };
    if (next != pdos.end() && same_area(*next) && std::get<2>(next->first) < offset + pdo.bit_count) {
        invalid("overlapping PDO spans");
    }
    if (next != pdos.begin()) {
        const auto previous = std::prev(next);
        if (same_area(*previous) && std::get<2>(previous->first) + previous->second.bit_count > offset) {
            invalid("overlapping PDO spans");
        }
    }
    pdos.emplace_hint(next, key, pdo);
}

void add_ethercat_pdos(const std::vector<Object>& objects, Pdos& pdos)
{
    for (const auto& object : objects) {
        const auto payload = object.field(0x03022002);
        if (payload.empty()) continue;
        const auto bytes = raw(payload);
        constexpr std::string_view end_tag = "</ProcessData>";
        const auto start = bytes.find("<ProcessData>");
        if (start == std::string_view::npos) continue;
        const auto end = bytes.find(end_tag, start);
        if (end == std::string_view::npos) invalid("incomplete EtherCAT process description");
        const auto station = le(payload, 0x3a, 2);
        if (!station) invalid("unassigned EtherCAT station in boot project");
        const Identity identity{le(payload, 0x28), le(payload, 0x2c), le(payload, 0x30)};
        tinyxml2::XMLDocument doc;
        if (doc.Parse(bytes.data() + start, end + end_tag.size() - start) != tinyxml2::XML_SUCCESS) {
            invalid("malformed EtherCAT process description");
        }
        for (bool output : {false, true}) {
            const auto* direction = doc.RootElement()->FirstChildElement(output ? "Outputs" : "Inputs");
            if (!direction) continue;
            for (auto* sm = direction->FirstChildElement("SyncMan"); sm; sm = sm->NextSiblingElement("SyncMan")) {
                for (auto* pdo = sm->FirstChildElement("Pdo"); pdo; pdo = pdo->NextSiblingElement("Pdo")) {
                    for (auto* entry = pdo->FirstChildElement("Entry"); entry; entry = entry->NextSiblingElement("Entry")) {
                        const auto* ads = entry->FirstChildElement("AdsInfo");
                        if (!ads) continue;
                        if (number(text(ads->FirstChildElement("AmsAddress"), "AmsPort")) != 11) continue;
                        const auto address = number(text(ads, "IndexOffset"));
                        const auto area = address >> 24;
                        if (area != (output ? 0x81 : 0x80) && area != (output ? 0xc1 : 0xc0)) continue;
                        const auto offset = (address & 0xffffff) * (area >= 0xc0 ? 1 : 8);
                        const auto index = number(text(entry, "Index"));
                        if (!index) continue;
                        add_pdo(pdos, number(text(ads, "IndexGroup")), offset,
                                {station, identity, index, number(text(entry, "SubIndex")),
                                 number(text(entry, "BitLen")), 0, output});
                    }
                }
            }
        }
    }
}

void validate_digital_assignments(Bytes startup)
{
    const auto count = le(startup), length = le(startup, 4, 2);
    if (startup.size() != 8 + length || le(startup, 6, 2)) invalid("invalid CX7028 CoE table");
    std::map<unsigned, Bytes> assignments;
    std::size_t offset = 8;
    for (unsigned i = 0; i < count; ++i) {
        const auto protocol = le(startup, offset + 2, 2);
        const auto size = le(startup, offset + 4);
        const auto comment_size = le(startup, offset + 8);
        offset += 32;
        const auto request = part(startup, offset, size);
        offset += size;
        const auto comment = part(startup, offset, std::size_t(comment_size) + 1);
        if (comment.back() != 0) invalid("unterminated CX7028 CoE comment");
        offset += comment.size();
        if (protocol != 3 || size < 8 || request[0] != 0x30 || request[3] != 0) continue;
        const auto index = le(request, 1, 2);
        if (index != 0x1c12 && index != 0x1c13 && index != 0xf030) continue;
        if (le(request, 4) != size - 8 || !assignments.emplace(index, request.subspan(8)).second) {
            invalid("ambiguous CX7028 PDO assignment");
        }
    }
    const auto match = [&](unsigned index, std::initializer_list<unsigned> values, unsigned width) {
        const auto data = assignments[index];
        if (data.size() != 2 + (values.size() - 1) * width) return false;
        std::size_t cursor = 0;
        for (auto value : values) {
            const auto size = cursor == 0 ? 2 : width;
            if (le(data, cursor, size) != value) return false;
            cursor += size;
        }
        return true;
    };
    if (offset != startup.size() || !match(0x1c12, {4, 0x1600, 0x1610, 0x1620, 0x1630}, 2)
        || !match(0x1c13, {9, 0x1a80, 0x1a00, 0x1a10, 0x1a20, 0x1a30, 0x1a40, 0x1a50, 0x1a60, 0x1a70}, 2)
        || !match(0xf030, {8, 0x301b74, 0, 0x1b74, 0, 0x101b74, 0, 0x201b74, 0}, 4)) {
        invalid("unsupported CX7028 digital I/O assignment");
    }
}

void add_onboard_pdos(const std::vector<Object>& objects, Pdos& pdos)
{
    if (std::none_of(objects.begin(), objects.end(), [](const Object& object) { return object.type == onboard_class; })) return;
    const auto& onboard = find_object(objects, onboard_class);
    const auto layout = onboard.field(0x03002030);
    const auto mailbox = le(onboard.field(0x03120102));
    if (!mailbox || layout.size() != 28) invalid("unsupported CX7028 layout");
    validate_digital_assignments(find_object(objects, mailbox_class, mailbox).field(0x03022005));
    const auto image = le(layout), out = le(layout, 4), in = le(layout, 8);
    if (!image || out > 0xffff || in > 0xffff || le(layout, 12, 2) != 4 || le(layout, 14, 2) != 10) {
        invalid("unsupported CX7028 image lengths");
    }
    const auto sizes = find_object(objects, image_class, image).field(0x03000026);
    if (le(sizes) != in + 10 || le(sizes, 4) != out + 4) invalid("inconsistent CX7028 image lengths");
    for (bool output : {false, true}) {
        const auto base = output ? out : in + 2;
        const auto first_index = output ? 0x7000U : 0x6000U;
        for (unsigned channel = 0; channel < (output ? 4U : 8U); ++channel) {
            add_pdo(pdos, image, (base + channel) * 8, {0, {}, first_index + 0x10 * channel, 0, 1, 0, output});
        }
    }
}

std::vector<ReceiverBinding> bind(const std::vector<Object>& objects, const Pdos& pdos)
{
    using namespace std::string_view_literals;
    const auto& plc = find_object(objects, plc_class);
    if (raw(plc.field(0x08500003)) != "Port_851\0"sv || raw(plc.field(0x0850000c)) != "WatchdogPLC\0"sv) {
        invalid("unsupported PLC receiver instance");
    }
    const auto registration = plc.field(0x08500006);
    std::set<unsigned> links;
    for (std::size_t i = 0; i < registration.size(); i += 4) {
        if (!links.insert(le(registration, i)).second) invalid("duplicate PLC link registration");
    }
    std::set<unsigned> images;
    std::array<std::vector<std::pair<unsigned, unsigned>>, 2> used;
    std::optional<IoImageMode> image_mode;
    std::set<std::pair<unsigned, unsigned>> output_pdos;
    std::vector<ReceiverBinding> result;
    for (const auto& link : objects) {
        if (link.type != link_class || link.field(source_image).empty() || le(link.field(source_image)) != plc.id) continue;
        const auto destination = le(link.field(destination_image));
        if (!links.erase(link.id) || !images.insert(destination).second) invalid("ambiguous PLC process link");
        for (const auto& other : objects) {
            if (other.id != link.id && other.type == link_class && !other.field(output_copies).empty()
                && !other.field(destination_image).empty() && le(other.field(destination_image)) == destination) {
                invalid("a process image has additional output writers");
            }
        }
        const auto names = raw(link.field(copy_names));
        for (bool output : {false, true}) {
            const auto copies = link.field(output ? output_copies : input_copies);
            const auto symbol = output ? "MAIN.nPhysicalOutputs\0"sv : "MAIN.nPhysicalInputs\0"sv;
            for (std::size_t cursor = 0; cursor < copies.size(); cursor += 32) {
                const auto copy = part(copies, cursor, 32);
                auto plc_bit = le(copy, output ? 8 : 12);
                const auto bus_bit = le(copy, output ? 12 : 8);
                const auto count = le(copy, 16);
                const auto ref = le(copy, output ? 20 : 24);
                const auto name_offset = ref & 0x7fffffff;
                IoImageMode mode = IoImageMode::legacy;
                unsigned capacity = 32;
                if (ref & 0x80000000U) {
                    if (name_offset >= names.size() || !names.substr(name_offset).starts_with(symbol)) {
                        invalid("unsupported receiver copy instruction");
                    }
                } else {
                    if (ref) invalid("unsupported receiver copy instruction");
                    const auto legacy_base = (output ? 0x5e6b0U : 0x5e6acU) * 8;
                    const auto extended_base = (output ? process_image_output_address : process_image_input_address) * 8;
                    if (plc_bit >= extended_base && plc_bit - extended_base < process_image_capacity * 8) {
                        plc_bit -= extended_base;
                        capacity = process_image_capacity * 8;
                        mode = IoImageMode::extended;
                    } else if (plc_bit >= legacy_base && plc_bit - legacy_base < 32) {
                        plc_bit -= legacy_base;
                    } else invalid("unsupported absolute receiver image address");
                }
                if (le(copy) != output || le(copy, 4) != output || !count || plc_bit >= capacity || count > capacity - plc_bit
                    || bus_bit > UINT32_MAX - count || le(copy, output ? 24 : 20) || le(copy, 28) != 3) {
                    invalid("unsupported receiver copy instruction");
                }
                if (image_mode && *image_mode != mode) invalid("mixed legacy and extended receiver images");
                image_mode = mode;
                for (const auto& [start, end] : used[output]) {
                    if (plc_bit < end && start < plc_bit + count) invalid("receiver image contains overlapping copies");
                }
                used[output].emplace_back(plc_bit, plc_bit + count);
                for (unsigned copied = 0; copied < count;) {
                    const auto offset = bus_bit + copied;
                    auto found = pdos.find({destination, output, offset});
                    if (found == pdos.end() || found->second.bit_count > count - copied
                        || (output && !output_pdos.emplace(destination, offset).second)) {
                        invalid("receiver copy does not bind uniquely to complete PDOs");
                    }
                    auto pdo = found->second;
                    pdo.image_bit = plc_bit + copied;
                    pdo.extended = mode == IoImageMode::extended;
                    result.push_back(pdo);
                    copied += pdo.bit_count;
                }
            }
        }
    }
    if (!links.empty() || result.empty()) invalid("missing registered process mappings");
    return result;
}

std::vector<Object> read_objects(tinyxml2::XMLDocument& doc, std::string_view boot_xml,
                                std::map<unsigned, XMLElement*>* data_nodes = nullptr)
{
    if (doc.Parse(boot_xml.data(), boot_xml.size()) != tinyxml2::XML_SUCCESS) invalid("invalid XML");
    auto* root = doc.FirstChildElement("TcBootProject");
    if (!root || !root->Attribute("Platform", "TwinCAT OS (ARMV7-M)")) invalid("unexpected boot platform");
    auto* commands = root->FirstChildElement("InitCmds");
    if (!commands) invalid("missing boot commands");
    std::vector<Object> objects;
    std::set<unsigned> ids;
    for (auto* command = commands->FirstChildElement("InitCmd"); command; command = command->NextSiblingElement("InitCmd")) {
        const auto offset = text(command, "iOffs");
        if (text(command, "port") != "10" || text(command, "iGrp") != "3" || (!offset.empty() && offset != "0")) continue;
        auto object = decode_object(decode_hex(text(command, "data")));
        if (!ids.insert(object.id).second) invalid("duplicate boot object ID");
        if (data_nodes) data_nodes->emplace(object.id, command->FirstChildElement("data"));
        objects.push_back(std::move(object));
    }
    return objects;
}

Pdos project_pdos(const std::vector<Object>& objects)
{
    Pdos pdos;
    add_ethercat_pdos(objects, pdos);
    add_onboard_pdos(objects, pdos);
    return pdos;
}

void put(std::vector<std::uint8_t>& bytes, std::uint32_t value, unsigned count = 4)
{
    for (unsigned i = 0; i < count; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

void patch(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
    part(bytes, offset, 4);
    for (unsigned i = 0; i < 4; ++i) bytes[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

Object replace_fields(const Object& object, const std::map<unsigned, std::vector<std::uint8_t>>& replacement)
{
    std::vector<std::pair<std::size_t, unsigned>> order;
    for (const auto& [tag, extent] : object.fields) order.emplace_back(extent.first, tag);
    std::sort(order.begin(), order.end());
    std::set<unsigned> written;
    std::vector<std::uint8_t> fields;
    const auto append = [&](unsigned tag, unsigned flags, Bytes bytes) {
        put(fields, flags);
        put(fields, tag);
        put(fields, bytes.size());
        fields.insert(fields.end(), bytes.begin(), bytes.end());
        fields.resize((fields.size() + 3) & ~std::size_t(3), 0);
    };
    for (const auto& [offset, tag] : order) {
        const auto found = replacement.find(tag);
        append(tag, le(object.bytes, offset - 12), found == replacement.end() ? object.field(tag) : Bytes(found->second));
        written.insert(tag);
    }
    for (const auto& [tag, bytes] : replacement) {
        if (!written.contains(tag)) append(tag, 0, bytes);
    }
    std::vector<std::uint8_t> bytes(object.bytes.begin(), object.bytes.begin() + 180);
    put(bytes, fields.size());
    put(bytes, written.size() + std::count_if(replacement.begin(), replacement.end(),
        [&](const auto& entry) { return !written.contains(entry.first); }));
    put(bytes, object.bytes.size() >= 192 ? le(object.bytes, 188) : 0);
    bytes.insert(bytes.end(), fields.begin(), fields.end());
    patch(bytes, 176, bytes.size() - 180);
    return decode_object(std::move(bytes));
}

std::string encode_hex(Bytes bytes)
{
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        result += digits[byte >> 4];
        result += digits[byte & 15];
    }
    return result;
}

bool blank(const tinyxml2::XMLNode* node)
{
    const auto* text = node->ToText();
    return text && std::string_view(text->Value()).find_first_not_of(" \t\r\n") == std::string_view::npos;
}

// Compare XML meaning independently of indentation and attribute order.
bool same_xml(const tinyxml2::XMLNode* first, const tinyxml2::XMLNode* second)
{
    const auto* a = first ? first->ToElement() : nullptr;
    const auto* b = second ? second->ToElement() : nullptr;
    if (!first || !second) return first == second;
    if (bool(a) != bool(b) || std::string_view(first->Value()) != second->Value()) return false;
    if (a) {
        std::map<std::string, std::string> first_attributes, second_attributes;
        for (auto* attr = a->FirstAttribute(); attr; attr = attr->Next()) first_attributes.emplace(attr->Name(), attr->Value());
        for (auto* attr = b->FirstAttribute(); attr; attr = attr->Next()) second_attributes.emplace(attr->Name(), attr->Value());
        if (first_attributes != second_attributes) return false;
    } else if (bool(first->ToText()) != bool(second->ToText()) || bool(first->ToComment()) != bool(second->ToComment())
               || bool(first->ToDeclaration()) != bool(second->ToDeclaration())) return false;
    auto* child_a = first->FirstChild();
    auto* child_b = second->FirstChild();
    while (child_a || child_b) {
        while (child_a && blank(child_a)) child_a = child_a->NextSibling();
        while (child_b && blank(child_b)) child_b = child_b->NextSibling();
        if (!same_xml(child_a, child_b)) return false;
        if (child_a) child_a = child_a->NextSibling();
        if (child_b) child_b = child_b->NextSibling();
    }
    return true;
}

bool copy_field(unsigned tag) { return tag == input_copies || tag == output_copies || tag == copy_names; }

void require_same_object(const Object& before, const Object& after, unsigned plc)
{
    if (!std::equal(before.bytes.begin(), before.bytes.begin() + 176, after.bytes.begin(), after.bytes.begin() + 176)) {
        invalid("I/O compilation changed a native object header");
    }
    const bool allowed = before.type == link_class && !before.field(source_image).empty()
        && le(before.field(source_image)) == plc;
    if (!allowed) {
        if (before.bytes != after.bytes) invalid("I/O compilation changed an unrelated native object");
        return;
    }
    if (before.bytes.size() < 192 || after.bytes.size() < 192 || le(before.bytes, 188) != le(after.bytes, 188)
        || le(before.bytes, 180) != before.bytes.size() - 192 || le(after.bytes, 180) != after.bytes.size() - 192) {
        invalid("I/O compilation changed process link metadata");
    }
    std::set<unsigned> fields;
    for (const auto& [tag, extent] : before.fields) fields.insert(tag);
    for (const auto& [tag, extent] : after.fields) fields.insert(tag);
    for (const auto tag : fields) {
        const auto a = before.fields.find(tag), b = after.fields.find(tag);
        if (copy_field(tag)) {
            if (a != before.fields.end() && b != after.fields.end()
                && le(before.bytes, a->second.first - 12) != le(after.bytes, b->second.first - 12)) {
                invalid("I/O compilation changed copy parameter flags");
            }
            if (a == before.fields.end() && b != after.fields.end() && le(after.bytes, b->second.first - 12)) {
                invalid("I/O compilation added unsupported copy parameter flags");
            }
        } else if (a == before.fields.end() || b == after.fields.end()
            || le(before.bytes, a->second.first - 12) != le(after.bytes, b->second.first - 12)
            || !std::equal(before.field(tag).begin(), before.field(tag).end(), after.field(tag).begin(), after.field(tag).end())) {
            invalid("I/O compilation changed a parameter outside the copy tables");
        }
    }
}
}

ProcessImageLayout process_image_layout(std::span<const Channel> channels)
{
    ProcessImageLayout layout;
    layout.channel_bits.reserve(channels.size());
    layout.channels.reserve(channels.size());
    std::array<std::uint32_t, 2> bits{};
    for (const auto& channel : channels) {
        unsigned width = 0;
        ProcessImageScalar scalar{};
        switch (channel.type) {
        case Type::boolean: width = 1; scalar = ProcessImageScalar::boolean; break;
        case Type::i8: width = 8; scalar = ProcessImageScalar::i8; break;
        case Type::u8: width = 8; scalar = ProcessImageScalar::u8; break;
        case Type::i16: width = 16; scalar = ProcessImageScalar::i16; break;
        case Type::u16: width = 16; scalar = ProcessImageScalar::u16; break;
        case Type::i32: width = 32; scalar = ProcessImageScalar::i32; break;
        case Type::u32: width = 32; scalar = ProcessImageScalar::u32; break;
        case Type::i64: width = 64; scalar = ProcessImageScalar::i64; break;
        case Type::u64: width = 64; scalar = ProcessImageScalar::u64; break;
        case Type::f32: width = 32; scalar = ProcessImageScalar::f32; break;
        case Type::f64: width = 64; scalar = ProcessImageScalar::f64; break;
        default: invalid("unsupported process image scalar type");
        }
        const bool partial_integer = channel.type == Type::u8 || channel.type == Type::u16
            || channel.type == Type::u32 || channel.type == Type::u64 || channel.type == Type::i8
            || channel.type == Type::i16 || channel.type == Type::i32 || channel.type == Type::i64;
        if (!channel.bit_length || channel.bit_length > width || (!partial_integer && channel.bit_length != width)) {
            invalid("channel type and PDO bit width differ");
        }
        auto& bit = bits[channel.output];
        if (width > 1) bit = (bit + width - 1) & ~(width - 1);
        if (bit > process_image_capacity * 8 - channel.bit_length) invalid("process image exceeds 64 KiB per direction");
        layout.channel_bits.push_back(bit);
        layout.channels.push_back({bit, static_cast<std::uint16_t>(channel.bit_length), scalar, static_cast<std::uint8_t>(channel.output)});
        bit += channel.bit_length;
        ++(channel.output ? layout.output_count : layout.input_count);
    }
    layout.input_bytes = (bits[0] + 7) / 8;
    layout.output_bytes = (bits[1] + 7) / 8;
    return layout;
}

std::vector<ReceiverBinding> receiver_bindings(std::string_view boot_xml)
{
    tinyxml2::XMLDocument doc;
    const auto objects = read_objects(doc, boot_xml);
    return bind(objects, project_pdos(objects));
}

void verify_io_configuration_replacement(std::string_view current_xml, std::string_view candidate_xml)
{
    const auto normalized_current = normalize_native_retain_config(current_xml);
    const auto normalized_candidate = normalize_native_retain_config(candidate_xml);
    current_xml = normalized_current;
    candidate_xml = normalized_candidate;
    tinyxml2::XMLDocument current, candidate;
    std::map<unsigned, XMLElement*> before_nodes, after_nodes;
    const auto before = read_objects(current, current_xml, &before_nodes);
    const auto after = read_objects(candidate, candidate_xml, &after_nodes);
    bind(before, project_pdos(before));
    bind(after, project_pdos(after));
    bool topology_changed = before.size() != after.size();
    for (std::size_t i = 0; !topology_changed && i < before.size(); ++i) {
        const auto& a = before[i];
        const auto& b = after[i];
        const bool native_topology = a.fields.contains(0x03022002) || a.fields.contains(0x03021003)
            || a.fields.contains(0x03023203);
        topology_changed = a.id != b.id || a.type != b.type || (native_topology && a.bytes != b.bytes);
    }
    if (topology_changed) {
        verify_native_topology_replacement(current_xml, candidate_xml);
        return;
    }
    if (before.size() != after.size()) invalid("I/O compilation changed the native object inventory");
    const auto plc = find_object(before, plc_class).id;
    for (std::size_t i = 0; i < before.size(); ++i) {
        if (before[i].id != after[i].id || before[i].type != after[i].type) invalid("I/O compilation reordered native objects");
        require_same_object(before[i], after[i], plc);
        const auto marker = "native-object-" + std::to_string(before[i].id);
        before_nodes.at(before[i].id)->SetText(marker.c_str());
        after_nodes.at(after[i].id)->SetText(marker.c_str());
    }
    if (!same_xml(current.RootElement(), candidate.RootElement())) invalid("I/O compilation changed boot commands or system metadata");
}

std::string compile_io_configuration(std::string_view reference_xml, const Bus& bus, const std::vector<Channel>& channels, IoImageMode mode)
{
    if (!bus.physical_count || *bus.physical_count != bus.configured.size()) {
        invalid("I/O compilation requires a physically confirmed complete E-bus scan");
    }
    tinyxml2::XMLDocument doc;
    std::map<unsigned, XMLElement*> nodes;
    auto objects = read_objects(doc, reference_xml, &nodes);
    const auto pdos = project_pdos(objects);
    bind(objects, pdos);
    if (pdos.size() != channels.size()) invalid("ESI channels do not cover the complete native digital I/O profile");
    const auto layout = mode == IoImageMode::extended ? process_image_layout(channels) : ProcessImageLayout{};

    std::map<unsigned, std::pair<unsigned, Identity>> native;
    for (const auto& object : objects) {
        const auto payload = object.field(0x03022002);
        if (payload.empty()) continue;
        const auto position = (1U - le(payload, 0x38, 2)) & 0xffff;
        if (!position || !native.emplace(position, std::pair{le(payload, 0x3a, 2),
                Identity{le(payload, 0x28), le(payload, 0x2c), le(payload, 0x30)}}).second) {
            invalid("ambiguous native EtherCAT terminal profile");
        }
    }
    if (native.size() != bus.configured.size()) invalid("scanned lineup requires different native EtherCAT startup profiles");
    std::map<unsigned, const Terminal*> terminals;
    for (std::size_t i = 0; i < bus.configured.size(); ++i) {
        const auto& terminal = bus.configured[i];
        const auto found = native.find(i + 1);
        if (terminal.position != i + 1 || found == native.end() || found->second.first != terminal.station
            || found->second.second != terminal.identity || !terminals.emplace(terminal.position, &terminal).second) {
            invalid("scanned terminal order, identity, revision or station differs from the native startup profile");
        }
    }

    const auto plc = find_object(objects, plc_class).id;
    std::map<unsigned, unsigned> links;
    for (const auto& object : objects) {
        if (object.type == link_class && !object.field(source_image).empty() && le(object.field(source_image)) == plc) {
            if (!links.emplace(le(object.field(destination_image)), object.id).second) invalid("ambiguous PLC process link");
        }
    }
    struct Copies { std::vector<std::uint8_t> input, output, names; };
    std::map<unsigned, Copies> compiled;
    for (const auto& [image, id] : links) compiled.emplace(id, Copies{});
    std::array<unsigned, 2> bit{};
    std::set<std::tuple<unsigned, bool, unsigned, unsigned>> used;
    for (std::size_t channel_number = 0; channel_number < channels.size(); ++channel_number) {
        const auto& channel = channels[channel_number];
        if (mode == IoImageMode::legacy && (channel.type != Type::boolean || channel.bit_length != 1)) invalid("the I/O receiver compiler supports digital one-bit channels only");
        if (!used.emplace(channel.station, channel.output, channel.index, channel.subindex).second) invalid("duplicate channel in I/O compilation");
        const auto terminal = terminals.find(channel.station);
        if (channel.station && terminal == terminals.end()) invalid("channel does not belong to the scanned bus");
        const auto station = channel.station ? terminal->second->station : 0;
        const auto identity = channel.station ? terminal->second->identity : Identity{};
        auto found = pdos.end();
        for (auto it = pdos.begin(); it != pdos.end(); ++it) {
            const auto& pdo = it->second;
            if (pdo.station == station && pdo.identity == identity && pdo.output == channel.output
                && pdo.index == channel.index && pdo.subindex == channel.subindex && pdo.bit_count == channel.bit_length) {
                if (found != pdos.end()) invalid("channel matches several native PDOs");
                found = it;
            }
        }
        if (found == pdos.end()) invalid("ESI channel does not match a native one-bit PDO");
        const auto image = std::get<0>(found->first), bus_bit = std::get<2>(found->first);
        if (!links.contains(image)) invalid("native PLC link is missing for a scanned channel image");
        auto& copies = compiled.at(links.at(image));
        auto& destination = channel.output ? copies.output : copies.input;
        auto& slot = bit[channel.output];
        if (mode == IoImageMode::legacy && slot == 32) invalid("the receiver supports at most 32 inputs and 32 outputs");
        unsigned reference = 0;
        unsigned plc_bit = 0;
        if (mode == IoImageMode::legacy) {
            reference = 0x80000000U | static_cast<unsigned>(copies.names.size());
            const std::string_view symbol = channel.output ? "MAIN.nPhysicalOutputs" : "MAIN.nPhysicalInputs";
            copies.names.insert(copies.names.end(), symbol.begin(), symbol.end());
            copies.names.push_back(0);
            plc_bit = slot++;
        } else {
            const auto base = channel.output ? process_image_output_address : process_image_input_address;
            plc_bit = base * 8 + layout.channel_bits[channel_number];
        }
        for (const auto value : {unsigned(channel.output), unsigned(channel.output), channel.output ? plc_bit : bus_bit,
                channel.output ? bus_bit : plc_bit, channel.bit_length, channel.output ? reference : 0U,
                channel.output ? 0U : reference, 3U}) {
            put(destination, value);
        }
    }
    if (channels.empty()) invalid("I/O compilation has no channels");
    for (auto& object : objects) {
        const auto found = compiled.find(object.id);
        if (found == compiled.end()) continue;
        auto& copies = found->second;
        copies.names.push_back(0);
        object = replace_fields(object, {{input_copies, std::move(copies.input)}, {output_copies, std::move(copies.output)},
                                         {copy_names, std::move(copies.names)}});
        const auto encoded = encode_hex(object.bytes);
        nodes.at(object.id)->SetText(encoded.c_str());
    }
    tinyxml2::XMLPrinter printer;
    doc.Print(&printer);
    std::string result(printer.CStr(), printer.CStrSize() - 1);
    verify_io_configuration_replacement(reference_xml, result);
    if (receiver_bindings(result).size() != channels.size()) invalid("compiled channel map does not cover the requested I/O");
    return result;
}

std::uint32_t boot_configuration_tag(std::string_view boot_xml)
{
    std::uint32_t crc = 0xffffffffU;
    for (const unsigned char byte : boot_xml) {
        crc ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit) {
            const auto polynomial = (crc & 1U) ? 0xedb88320U : 0U;
            crc = (crc >> 1) ^ polynomial;
        }
    }
    const auto tag = crc ^ 0xffffffffU;
    return tag ? tag : 1;
}
}
