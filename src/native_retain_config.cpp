#include "cx7000/native_retain_config.hpp"
#include "native_objects.hpp"

#include <array>
#include <set>

namespace cx7000 {
namespace {
using namespace native;
constexpr std::string_view nov_name = "Open CX7000 NOVRAM", spi_name = "Open CX7000 NOVRAM SPI";
constexpr std::string_view create_key = "Init10\\IO: Create TComObj PREOP";
constexpr std::string_view own_batch_key = "Init15\\Open CX7000 NOVRAM PREOP OP";

void check(bool ok, const char* reason)
{
    if (!ok) throw std::runtime_error(std::string("Native retain configuration: ") + reason);
}
Bytes scalar(std::uint32_t value, unsigned size = 4)
{
    Bytes result;
    append(result, value, size);
    return result;
}
Bytes make_object(unsigned type, unsigned id, unsigned parent, std::string_view name,
                  const std::vector<std::pair<unsigned, Bytes>>& fields, bool tail)
{
    Bytes bytes(180, 0);
    patch(bytes, 0, type); patch(bytes, 8, 0xf0); patch(bytes, 12, 0x64000000);
    patch(bytes, 16, id); patch(bytes, 20, parent); patch(bytes, 24, 2);
    check(name.size() < 128, "object name is too long");
    std::copy(name.begin(), name.end(), bytes.begin() + 48);
    append(bytes, 0); append(bytes, fields.size()); append(bytes, 0);
    for (const auto& [tag, value] : fields) {
        append(bytes, 0); append(bytes, tag); append(bytes, value.size());
        bytes.insert(bytes.end(), value.begin(), value.end());
        bytes.resize((bytes.size() + 3) & ~std::size_t(3), 0);
    }
    if (tail) bytes.resize(bytes.size() + 16, 0);
    patch(bytes, 176, bytes.size() - 180);
    patch(bytes, 180, bytes.size() - 192);
    return bytes;
}
Bytes device_info(unsigned ordinal)
{
    Bytes info;
    append(info, 26 + nov_name.size()); append(info, 1, 2); append(info, 10, 2);
    append(info, ordinal); append(info, 0); append(info, 0); append(info, nov_name.size());
    info.insert(info.end(), nov_name.begin(), nov_name.end());
    info.resize(info.size() + 2, 0);
    return info;
}
Bytes nov_object(unsigned id)
{
    auto window = scalar(0); append(window, 8192);
    return make_object(0x03010062, id, 0, nov_name, {
        {0x03010062, window}, {0x03000004, scalar((id & 0xffff) / 16, 2)},
        {0x03008005, device_info((id & 0xffff) / 16)}, {0x03000006, scalar(10)},
        {0x03008007, scalar(11, 2)}, {0x0300a040, scalar(id + 1)}}, true);
}
Bytes spi_object(unsigned id)
{
    return make_object(0x03010068, id + 1, id, spi_name, {
        {0x03002030, scalar(id)}, {0x03010052, scalar(0x10002000)},
        {0x03018065, scalar(0x000a0402)}, {0x03018064, scalar(0, 2)}}, false);
}
void child(tinyxml2::XMLDocument& doc, tinyxml2::XMLElement* parent, const char* name, std::string_view value)
{
    auto* node = doc.NewElement(name);
    node->SetText(std::string(value).c_str()); parent->InsertEndChild(node);
}
tinyxml2::XMLElement* command(tinyxml2::XMLDocument& doc, std::string_view key, unsigned group, Span bytes)
{
    auto* node = doc.NewElement("InitCmd");
    child(doc, node, "key", key); child(doc, node, "port", "10");
    child(doc, node, "iGrp", std::to_string(group)); child(doc, node, "iOffs", "0");
    child(doc, node, "data", hex(bytes));
    return node;
}
bool route(const tinyxml2::XMLElement* node, std::string_view group)
{
    return text(node, "port") == "10" && text(node, "iGrp") == group
        && (text(node, "iOffs").empty() || text(node, "iOffs") == "0");
}
struct Create {
    tinyxml2::XMLElement* node;
    Bytes bytes;
    unsigned id, type;
    std::string name;
};
struct Xml {
    tinyxml2::XMLDocument doc;
    tinyxml2::XMLElement* commands{};
    std::vector<Create> objects;
    explicit Xml(std::string_view xml)
    {
        check(doc.Parse(xml.data(), xml.size()) == tinyxml2::XML_SUCCESS, "invalid boot XML");
        auto* root = doc.FirstChildElement("TcBootProject");
        check(root && root->Attribute("Platform", "TwinCAT OS (ARMV7-M)"), "unsupported boot platform");
        commands = root->FirstChildElement("InitCmds");
        check(commands, "missing initialization commands");
        std::set<unsigned> ids;
        for (auto* node = commands->FirstChildElement("InitCmd"); node; node = node->NextSiblingElement("InitCmd")) {
            if (!route(node, "3")) continue;
            auto bytes = unhex(text(node, "data"));
            check(bytes.size() >= 180 && word(bytes, 176) == bytes.size() - 180, "invalid native object extent");
            const auto id = word(bytes, 16);
            check(ids.insert(id).second, "duplicate native object identity");
            const auto name = part(bytes, 48, 128);
            const auto end = std::find(name.begin(), name.end(), 0);
            check(end != name.end(), "unterminated native object name");
            const auto type = word(bytes, 4) == 0 && word(bytes, 8) == 0xf0 && word(bytes, 12) == 0x64000000
                ? word(bytes, 0) : 0;
            objects.push_back({node, std::move(bytes), id, type, std::string(name.begin(), end)});
        }
    }
    std::string str()
    {
        tinyxml2::XMLPrinter printer; doc.Print(&printer);
        return {printer.CStr(), static_cast<std::size_t>(printer.CStrSize() - 1)};
    }
};

bool foreign_novram(const Create& object)
{
    if (object.type == 0x03010065 || object.type == 0x03010068) return true;
    if (object.type != 0x03010062 || object.bytes.size() < 192) return false;
    auto offset = std::size_t(192);
    const auto count = word(object.bytes, 184);
    check(count <= (object.bytes.size() - 192) / 12, "invalid DPRAM parameter count");
    for (unsigned i = 0; i < count; ++i) {
        const auto tag = word(object.bytes, offset + 4), size = word(object.bytes, offset + 8);
        const auto value = part(object.bytes, offset + 12, size);
        if ((tag == 0x03000006 && size == 4 && word(value, 0) == 10)
            || (tag == 0x03008007 && size == 2 && word(value, 0, 2) == 11)) return true;
        offset = (offset + 12 + size + 3) & ~std::size_t(3);
    }
    return false;
}
struct Owned {
    Create* nov{};
    Create* spi{};
    tinyxml2::XMLElement* batch{};
    Bytes batch_prefix;
    std::string batch_prefix_text;
    bool own_batch{};
};
void exact_command(const tinyxml2::XMLElement* node)
{
    check(!node->FirstAttribute(), "owned command attributes were changed");
    std::vector<std::string_view> names;
    for (auto* field = node->FirstChildElement(); field; field = field->NextSiblingElement()) {
        check(!field->FirstAttribute() && !field->FirstChildElement(), "owned command metadata was changed");
        names.emplace_back(field->Name());
    }
    check(names == std::vector<std::string_view>{"key", "port", "iGrp", "iOffs", "data"}, "owned command fields were changed");
}
Owned owned(Xml& xml)
{
    Owned result;
    for (auto& object : xml.objects) {
        if (object.name == nov_name) { check(!result.nov, "duplicate owned NOVRAM device"); result.nov = &object; }
        if (object.name == spi_name) { check(!result.spi, "duplicate owned NOVRAM SPI adapter"); result.spi = &object; }
    }
    if (!result.nov && !result.spi) return result;
    check(result.nov && result.spi, "incomplete owned NOVRAM pair");
    const auto id = result.nov->id;
    check((id & 0xffff000fU) == 0x03010000U && (id & 0xffff) && result.spi->id == id + 1,
          "invalid owned NOVRAM identities");
    check(result.nov->bytes == nov_object(id) && result.spi->bytes == spi_object(id), "owned NOVRAM object was modified");
    exact_command(result.nov->node); exact_command(result.spi->node);
    check(text(result.nov->node, "key") == create_key && text(result.spi->node, "key") == create_key,
          "owned NOVRAM initialization phase was changed");
    bool saw_spi = false, saw_nov = false;
    for (auto* node = xml.commands->FirstChildElement("InitCmd"); node; node = node->NextSiblingElement("InitCmd")) {
        if (node == result.spi->node) { check(!saw_nov, "NOVRAM must be created after its SPI adapter"); saw_spi = true; continue; }
        if (node == result.nov->node) { check(saw_spi, "NOVRAM was created before its SPI adapter"); saw_nov = true; continue; }
        const auto data = unhex(text(node, "data"));
        std::vector<std::size_t> references;
        // Include unaligned references; native parameter records may be packed.
        for (std::size_t at = 0; at + 4 <= data.size(); ++at) {
            const auto value = word(data, at);
            if (value == id || value == id + 1) references.push_back(at);
        }
        if (references.empty()) continue;
        check(saw_nov && route(node, "259") && !result.batch && data.size() >= 8 && data.size() % 4 == 0
            && references == std::vector<std::size_t>{data.size() - 8, data.size() - 4}
            && word(data, data.size() - 8) == id + 1 && word(data, data.size() - 4) == id,
              "unexpected external reference to owned NOVRAM");
        result.batch = node;
        result.batch_prefix.assign(data.begin(), data.end() - 8);
        result.batch_prefix_text = std::string(text(node, "data").substr(0, (data.size() - 8) * 2));
        result.own_batch = text(node, "key") == own_batch_key;
        if (result.own_batch) {
            exact_command(node);
            check(result.batch_prefix.empty(), "owned activation batch contains foreign objects");
        } else {
            check(!result.batch_prefix.empty() && text(node, "key").starts_with("Init15\\"),
                  "owned NOVRAM activation phase was changed");
        }
    }
    check(result.batch, "owned NOVRAM activation is missing");
    for (const auto& object : xml.objects) {
        if (&object != result.nov && &object != result.spi) check(!foreign_novram(object), "another NOVRAM/retain owner is present");
    }
    return result;
}
void strip(Xml& xml, const Owned& pair)
{
    if (!pair.nov) return;
    if (pair.own_batch) xml.commands->DeleteChild(pair.batch);
    else pair.batch->FirstChildElement("data")->SetText(pair.batch_prefix_text.c_str());
    xml.commands->DeleteChild(pair.spi->node); xml.commands->DeleteChild(pair.nov->node);
}
}

NativeRetainConfigResult compile_native_retain_config(std::string_view input)
{
    Xml xml(input);
    if (const auto pair = owned(xml); pair.nov) return {xml.str(), pair.nov->id};
    for (const auto& object : xml.objects) check(!foreign_novram(object), "foreign NOVRAM/retain owner cannot be adopted automatically");
    std::set<unsigned> occupied;
    for (auto* node = xml.commands->FirstChildElement("InitCmd"); node; node = node->NextSiblingElement("InitCmd")) {
        const auto bytes = unhex(text(node, "data"));
        for (std::size_t at = 0; at + 4 <= bytes.size(); ++at) {
            const auto value = word(bytes, at);
            if ((value & 0xffff0000U) == 0x03010000U) occupied.insert(value & 0xfffffff0U);
        }
    }
    unsigned id = 0;
    for (unsigned ordinal = 1; ordinal < 0x1000; ++ordinal) {
        const auto candidate = 0x03010000U + ordinal * 16;
        if (!occupied.contains(candidate)) { id = candidate; break; }
    }
    check(id, "no free native NOVRAM object identities");
    tinyxml2::XMLElement* batch = nullptr;
    tinyxml2::XMLNode* insertion = nullptr;
    for (auto* node = xml.commands->FirstChildElement("InitCmd"); node; node = node->NextSiblingElement("InitCmd")) {
        if (route(node, "3")) insertion = node;
        if (route(node, "259") && text(node, "key").starts_with("Init15\\")) {
            check(!batch, "ambiguous native activation batches"); batch = node;
        }
    }
    auto* spi = command(xml.doc, create_key, 3, spi_object(id));
    auto* nov = command(xml.doc, create_key, 3, nov_object(id));
    if (insertion) xml.commands->InsertAfterChild(insertion, spi);
    else xml.commands->InsertFirstChild(spi);
    xml.commands->InsertAfterChild(spi, nov);
    Bytes activation;
    if (batch) {
        activation = unhex(text(batch, "data"));
        check(!activation.empty() && activation.size() % 4 == 0, "invalid native activation batch");
    }
    append(activation, id + 1); append(activation, id);
    if (batch) {
        const auto preserved = std::string(text(batch, "data"));
        batch->FirstChildElement("data")->SetText((preserved + hex(Span(activation).last(8))).c_str());
    }
    else xml.commands->InsertAfterChild(nov, command(xml.doc, own_batch_key, 259, activation));
    // Validate ordering and ownership before returning generated configuration.
    const auto output = xml.str();
    Xml verified(output); const auto pair = owned(verified);
    check(pair.nov && pair.nov->id == id, "generated NOVRAM ownership could not be verified");
    return {output, id};
}

std::string normalize_native_retain_config(std::string_view input)
{
    Xml xml(input); const auto pair = owned(xml); strip(xml, pair); return xml.str();
}

void verify_native_retain_config_replacement(std::string_view current, std::string_view candidate)
{
    check(normalize_native_retain_config(current) == normalize_native_retain_config(candidate),
          "replacement changed unrelated native configuration");
}
}
