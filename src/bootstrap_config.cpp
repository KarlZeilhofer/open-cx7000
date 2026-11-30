#include "cx7000/bootstrap_config.hpp"
#include "native_objects.hpp"

#include <array>

namespace cx7000 {
namespace {
using namespace native;
using NetId = std::array<std::uint8_t, 6>;

NetId net_id(std::string_view address, unsigned service)
{
    NetId id{};
    for (std::size_t i = 0; i < id.size(); ++i) {
        const auto separator = address.find('.');
        const auto field = address.substr(0, separator);
        require(!field.empty() && (separator == std::string_view::npos) == (i + 1 == id.size()),
                "expected six AMS Net ID octets");
        unsigned byte{};
        const auto end = field.data() + field.size();
        const auto parsed = std::from_chars(field.data(), end, byte);
        require(parsed.ec == std::errc{} && parsed.ptr == end && byte <= 255
                && (field.size() == 1 || field.front() != '0'), "invalid AMS Net ID octet");
        id[i] = static_cast<std::uint8_t>(byte);
        if (separator != std::string_view::npos) address.remove_prefix(separator + 1);
    }
    require(id[4] == service && id[5] == 1
            && std::any_of(id.begin(), id.begin() + 4, [](auto value) { return value != 0; }),
            "unexpected CX7000 AMS Net ID suffix or controller prefix");
    return id;
}

std::string prefix(const NetId& net)
{
    std::string result;
    for (unsigned i = 0; i < 4; ++i) result += std::to_string(net[i]) + '.';
    return result;
}

struct Rebind {
    NetId from, to;

    void address(Object& object, unsigned tag, std::size_t offset) const
    {
        const auto field = object.fields.find(tag);
        require(field != object.fields.end(), "missing AMS binding parameter");
        const auto existing = part(object.field(tag), offset, from.size());
        require(std::equal(from.begin(), from.end(), existing.begin()), "unexpected AMS Net ID in binding parameter");
        std::copy(to.begin(), to.end(), object.bytes.begin() + field->second.first + offset);
    }

    void registry(Object& object, unsigned count) const
    {
        constexpr unsigned tag = 0x03008005;
        const auto data = object.field(tag);
        require(data.size() >= 26 && word(data, 0) == data.size() && word(data, 10, 2) == count,
                "unsupported AMS device registry header");
        const auto name = word(data, 20);
        require(name <= data.size() - 26, "invalid AMS device registry name");
        std::size_t cursor = 26 + name;
        address(object, tag, 12);
        for (unsigned row = 1; row <= count; ++row) {
            const auto length = word(data, cursor, 2);
            const auto line = part(data, cursor, length);
            require(length >= 22 && word(line, 2, 2) == row && word(line, 16) == length - 22,
                    "unsupported AMS device registry entry");
            address(object, tag, cursor + 8);
            cursor += length;
        }
        require(cursor == data.size(), "unrecognized end of AMS device registry");
    }
};

Object& object_named(Project& project, unsigned type, std::string_view name)
{
    Object* match = nullptr;
    for (auto& object : project.objects) if (object.type == type) {
        const auto field = part(object.bytes, 48, 128);
        const auto end = std::find(field.begin(), field.end(), 0);
        require(end != field.end() && std::string_view(reinterpret_cast<const char*>(field.data()), end - field.begin()) == name
                && !match, "unexpected or duplicate CX7000 binding object");
        match = &object;
    }
    require(match, "missing CX7000 binding object");
    return *match;
}

void require_no_donor_bindings(const tinyxml2::XMLElement* node, const tinyxml2::XMLElement* master_net,
                               const NetId& source, std::string_view source_prefix)
{
    if (std::string_view(node->Name()) == "netId") require(node == master_net, "unrecognized boot AMS destination");
    if (!source_prefix.empty() && std::string_view(node->Name()) == "data" && node->GetText()) {
        const auto data = unhex(node->GetText());
        require(std::search(data.begin(), data.end(), source.begin(), source.begin() + 4) == data.end()
                && std::search(data.begin(), data.end(), source_prefix.begin(), source_prefix.end()) == data.end(),
                "additional donor AMS prefix in boot payload");
    }
    for (auto* child = node->FirstChildElement(); child; child = child->NextSiblingElement()) {
        require_no_donor_bindings(child, master_net, source, source_prefix);
    }
}
}

bool is_factory_boot_configuration(std::string_view xml)
{
    tinyxml2::XMLDocument document;
    if (xml.empty() || xml.find('\0') != std::string_view::npos
        || document.Parse(xml.data(), xml.size()) != tinyxml2::XML_SUCCESS) return false;
    const auto* root = document.RootElement();
    if (!root || std::string_view(root->Name()) != "TcBootProject" || root->FirstAttribute()
        || root->NextSiblingElement()) return false;
    const auto* drivers = root->FirstChildElement();
    const auto* commands = drivers ? drivers->NextSiblingElement() : nullptr;
    if (!drivers || std::string_view(drivers->Name()) != "Drivers" || drivers->FirstAttribute()
        || !commands || std::string_view(commands->Name()) != "InitCmds" || commands->FirstAttribute()
        || commands->FirstChild() || commands->NextSiblingElement()
        || root->FirstChild() != drivers || drivers->NextSibling() != commands || commands->NextSibling()) return false;

    constexpr std::array<std::string_view, 5> services{"TCIO", "TCIOETH", "TCRTSOBJECTS", "TCRTIME", "TCIODRIVERS"};
    auto* driver = drivers->FirstChild();
    for (const auto service : services) {
        const auto* element = driver ? driver->ToElement() : nullptr;
        if (!element || std::string_view(element->Name()) != "Driver" || element->FirstAttribute()) return false;
        const auto* type = element->FirstChildElement("Type");
        const auto* name = element->FirstChildElement("ServiceName");
        if (!type || !name || type->FirstAttribute() || name->FirstAttribute()
            || element->FirstChild() != type || type->NextSibling() != name || name->NextSibling()
            || text(element, "Type") != "1" || text(element, "ServiceName") != service
            || !type->FirstChild()->ToText() || type->FirstChild()->NextSibling()
            || !name->FirstChild()->ToText() || name->FirstChild()->NextSibling()) return false;
        driver = driver->NextSibling();
    }
    return !driver;
}

std::string rebind_boot_configuration(std::string_view reference_xml, std::string_view target_ams)
{
    require(reference_xml.find('\0') == std::string_view::npos, "unexpected null in boot XML");
    auto target = net_id(target_ams, 1);
    Project project(reference_xml);
    tinyxml2::XMLElement* master_net = nullptr;
    for (auto* command = project.commands->FirstChildElement("InitCmd"); command;
         command = command->NextSiblingElement("InitCmd")) {
        if (text(command, "port") != "65535" || text(command, "iGrp") != "3" || text(command, "iOffs") != "8") continue;
        auto* element = command->FirstChildElement("netId");
        require(element && element->GetText() && !element->FirstAttribute() && !element->FirstChildElement() && !master_net,
                "expected exactly one EtherCAT startup AMS binding");
        master_net = element;
    }
    require(master_net, "missing EtherCAT startup AMS binding");
    auto donor = net_id(master_net->GetText(), 2);
    target[4] = 2;
    const auto old_prefix = prefix(donor), new_prefix = prefix(target);
    const Rebind ebus{donor, target};
    donor[4] = target[4] = 3;
    const Rebind onboard{donor, target};

    auto& master = object_named(project, 0x03020001, "CX7000 E-Bus");
    auto& mailbox = object_named(project, 0x03021016, "CX7028 Mailbox");
    auto& device = object_named(project, 0x031200e0, "CX7028");
    constexpr unsigned startup_tag = 0x03021002, units_tag = 0x03021004, slave_tag = 0x03022002;
    const auto startup = master.field(startup_tag);
    const auto units = master.field(units_tag);
    const auto count = word(startup, 14, 2);
    require(word(startup, 6, 2) == 65535 && count > 0 && word(units, 10, 2) == count,
            "unsupported EtherCAT master initialization or SyncUnit count");
    ebus.address(master, startup_tag, 0);
    ebus.address(master, units_tag, 4);
    std::size_t cursor = 12;
    unsigned seen = 0;
    for (const auto& slave : project.objects) {
        const auto boot = slave.field(slave_tag);
        if (boot.empty()) continue;
        const bool has_mailbox = slave.type == 0x03021011;
        require((has_mailbox || slave.type == 0x03021010) && word(slave.bytes, 20) == master.id
                && word(units, cursor, 2) == 1, "unsupported EtherCAT terminal SyncUnit entry");
        cursor += 2;
        if (has_mailbox) {
            require(word(boot, 0x3a, 2) == word(units, cursor + 6, 2), "EtherCAT mailbox station differs from its SyncUnit");
            ebus.address(master, units_tag, cursor);
            cursor += 8;
        }
        ++seen;
    }
    require(seen == count && units.size() >= cursor + 8, "incomplete EtherCAT SyncUnit addresses");
    ebus.registry(master, count + 1);

    require(mailbox.field(0x03021015).size() == 8 && word(mailbox.field(0x03021015), 6, 2) == 1000
            && device.field(0x03000028).size() == 6, "unsupported CX7028 address parameters");
    onboard.address(mailbox, 0x03021015, 0);
    onboard.address(device, 0x03000028, 0);
    onboard.registry(device, 1);
    for (const auto* object : {&master, &mailbox, &device}) project.update(*object);
    master_net->SetText((new_prefix + "2.1").c_str());

    const bool moved = old_prefix != new_prefix;
    require_no_donor_bindings(project.document.RootElement(), master_net, ebus.from,
                              moved ? std::string_view(old_prefix) : std::string_view{});
    auto rebound = project.xml();
    require(!moved || rebound.find(old_prefix) == std::string::npos, "additional donor AMS prefix in boot XML");
    return rebound;
}
}
