#include "cx7000/boot_seed_config.hpp"
#include "cx7000/native_startup_templates.hpp"
#include "native_objects.hpp"

#include <array>
#include <initializer_list>
#include <span>
#include <vector>

namespace cx7000 {
namespace {
using namespace native;

constexpr std::uint32_t rt_core = 0x02000000, io_idle_task = 0x03000011, scan_task = 0x02010020;
constexpr std::uint32_t master = 0x03010010, adapter = 0x03010011, dpram = 0x03010013;
constexpr std::uint32_t process_image = 0x03040020, info_image = 0x03040030, sync_unit = 0x03080010;
constexpr std::uint32_t dpram_class = 0x03010062, adapter_class = 0x03010023, master_class = 0x03020001;
constexpr std::uint32_t image_class = 0x03000022, task_class = 0x01020001, sync_class = 0x03020004;
constexpr std::uint32_t placeholder_slave = 0x03020002, slave_class = 0x03021010;
constexpr std::uint32_t dpram_base = 0x20010000, dpram_length = 0x4000;
constexpr std::uint32_t frame_slot = 1536, scan_period_ns = 10'000'000;
constexpr std::uint16_t master_port = 65535, io_namespace = 0x7001;
constexpr std::string_view master_name = "CX7000 E-Bus";
constexpr std::string_view placeholder_name = "E-bus input";
constexpr std::uint16_t first_station = 1001, first_diagnostic = 12, first_wkc = 0x2f90;
using Address = std::array<std::uint8_t, 6>;
constexpr Address ethercat_destination{1, 1, 5, 1, 0, 0};

struct Parameter {
    std::uint32_t id;
    Bytes data;
};

Address master_address(std::string_view ams)
{
    Address result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto separator = ams.find('.');
        const auto octet = ams.substr(0, separator);
        require(!octet.empty() && (separator == std::string_view::npos) == (i + 1 == result.size()),
                "expected a six-octet AMS Net ID");
        unsigned value{};
        const auto* end = octet.data() + octet.size();
        const auto parsed = std::from_chars(octet.data(), end, value);
        require(parsed.ec == std::errc{} && parsed.ptr == end && value <= 255,
                "invalid AMS Net ID octet");
        result[i] = static_cast<std::uint8_t>(value);
        if (separator != std::string_view::npos) ams.remove_prefix(separator + 1);
    }
    require(result[4] == 1 && result[5] == 1
            && std::any_of(result.begin(), result.begin() + 4, [](auto byte) { return byte != 0; }),
            "expected the CX7000 system AMS Net ID ending in .1.1");
    result[4] = 2;
    return result;
}

std::string address_string(const Address& address)
{
    auto result = std::to_string(address.front());
    for (auto cursor = address.begin() + 1; cursor != address.end(); ++cursor) {
        result += '.';
        result += std::to_string(*cursor);
    }
    return result;
}

Bytes words(std::initializer_list<std::uint32_t> values)
{
    Bytes result;
    for (const auto value : values) append(result, value);
    return result;
}

Bytes object_record(std::uint32_t clsid, std::uint32_t id, std::uint32_t owner, std::uint32_t state,
                    std::string_view name, std::span<const Parameter> parameters,
                    std::uint32_t parameter_extent)
{
    require(name.size() < 128, "invalid TcCOM object name");
    Bytes result(192);
    patch(result, 0, clsid);
    patch(result, 8, 0xf0);
    patch(result, 12, 0x64000000);
    patch(result, 16, id);
    patch(result, 20, owner);
    patch(result, 24, state);
    std::copy(name.begin(), name.end(), result.begin() + 48);
    patch(result, 184, parameters.size());
    for (const auto& parameter : parameters) {
        append(result, 0);
        append(result, parameter.id);
        append(result, parameter.data.size());
        result.insert(result.end(), parameter.data.begin(), parameter.data.end());
        result.resize((result.size() + 3) & ~std::size_t{3});
    }
    patch(result, 176, result.size() - 180);
    // The CCAT verifier and adapter declare a larger extent than their serialized parameters.
    patch(result, 180, parameter_extent ? parameter_extent : result.size() - 192);
    return result;
}

Bytes task_metadata(std::string_view name, unsigned properties)
{
    Bytes metadata(16);
    patch(metadata, 8, properties, 2);
    patch(metadata, 10, name.size(), 2);
    metadata.insert(metadata.end(), name.begin(), name.end());
    return metadata;
}

Bytes initial_schedule(bool placeholder)
{
    constexpr std::uint16_t al_status = 0x0130, payload_size = 2, eth_header_size = 14;
    constexpr std::uint16_t datagram_size = 12 + payload_size;
    constexpr std::uint16_t logical_read_size = 13;
    const unsigned frame_size = 16 + datagram_size + (placeholder ? logical_read_size : 0);
    const unsigned count = placeholder ? 2 : 1;
    Bytes frame(52 + 46 * count);
    std::copy(ethercat_destination.begin(), ethercat_destination.end(), frame.begin());
    patch(frame, 12, 0xa488, 2);
    patch(frame, 14, 0x1000 | (frame_size - 16), 2);
    patch(frame, 16, eth_header_size, 2);
    patch(frame, 18, frame_size, 2);
    patch(frame, 20, scan_period_ns / 100);
    patch(frame, 28, 1, 2);
    patch(frame, 30, frame_slot, 2);
    patch(frame, 34, count, 2);
    patch(frame, 38, 7, 2); // Minimum Ethernet frame, preamble and gap timing.
    patch(frame, 48, process_image);

    if (placeholder) {
        constexpr auto logical = 52;
        patch(frame, logical, 3);
        patch(frame, logical + 4, 10, 1); // EtherCAT LRD.
        patch(frame, logical + 6, 0x01000800);
        patch(frame, logical + 10, 0x8001, 2);
        patch(frame, logical + 16, 1, 2);
        patch(frame, logical + 18, logical_read_size, 2);
        patch(frame, logical + 20, 16, 2);
        patch(frame, logical + 22, 0x0c, 2);
        patch(frame, logical + 24, 1, 2);
    }

    // The configuration installed for scanning only carries this AL status read.
    const auto datagram = 52 + (placeholder ? 46 : 0);
    patch(frame, datagram, 20); // AL status descriptor ID.
    patch(frame, datagram + 4, 7, 1); // EtherCAT BRD.
    patch(frame, datagram + 8, al_status, 2);
    patch(frame, datagram + 10, payload_size, 2);
    patch(frame, datagram + 16, placeholder, 2);
    patch(frame, datagram + 18, datagram_size, 2);
    patch(frame, datagram + 20, 16 + (placeholder ? logical_read_size : 0), 2);
    patch(frame, datagram + 22, 0x0e, 2);
    patch(frame, datagram + 24, placeholder, 2);
    patch(frame, datagram + 26, 0xffff, 2);
    return frame;
}

void add_master_command(Bytes& records, unsigned transitions, unsigned reg, std::size_t length,
                        std::uint32_t command, unsigned retries, unsigned value, std::string_view comment)
{
    append(records, transitions, 2);
    append(records, 0, 2); // Broadcast station field.
    append(records, reg, 2);
    append(records, length, 2);
    append(records, 0, 2); // IRQ.
    append(records, command, 2);
    append(records, 0xffff, 2);
    append(records, comment.size(), 2);
    append(records, 1, 2); // Master command.
    append(records, 0, 2); // Timeout.
    append(records, retries, 2);
    append(records, 0, 2);
    const auto data = records.size();
    records.resize(data + length);
    patch(records, data, value, length == 1 ? 1 : 2);
    records.insert(records.end(), comment.begin(), comment.end());
    records.push_back(0);
}

Bytes master_settings(const Address& address, bool placeholder)
{
    Bytes settings(86);
    std::copy(address.begin(), address.end(), settings.begin());
    patch(settings, 6, master_port, 2);
    std::copy(ethercat_destination.begin(), ethercat_destination.end(), settings.begin() + 8);
    patch(settings, 14, placeholder, 2);
    std::copy(master_name.begin(), master_name.end(), settings.begin() + 16);
    patch(settings, 50, 0x1984, 2); // Native internal E-bus master flags.
    patch(settings, 54, 0x09000000); // Logical mailbox-state address.
    patch(settings, 66, scan_period_ns);
    patch(settings, 70, 3'001'300 + (placeholder ? 300 : 0));
    patch(settings, 84, 4, 2); // Native internal master mode.

    if (placeholder) {
        // A projected bus uses the normal controller initialization sequence.
        // This is generated as ESC register operations so a firmware-compatible
        // master descriptor can be assembled without a reference XML file.
        Bytes commands;
        add_master_command(commands, 7, 0x0130, 2, 0x8001, 0, 0, "read slave count");
        add_master_command(commands, 7, 0x0130, 2, 0x8001, 0, 0, "read slave count");
        add_master_command(commands, 8, 0x0200, 2, 0x8001, 3, 4, "enable ECAT IRQ");
        add_master_command(commands, 8, 0x0010, 2, 0x8001, 3, 0, "clear configured addresses");
        add_master_command(commands, 8, 0x0300, 8, 0x8001, 3, 0, "clear CRC registers");
        add_master_command(commands, 8, 0x0600, 256, 0x8525, 3, 0, "clear FMMUs");
        add_master_command(commands, 8, 0x0800, 256, 0x8001, 3, 0, "clear SyncManagers");
        add_master_command(commands, 8, 0x0910, 32, 0x8001, 3, 0, "clear DC system time");
        add_master_command(commands, 8, 0x0981, 1, 0x8001, 3, 0, "clear DC cycle configuration");
        add_master_command(commands, 8, 0x0930, 2, 0x8001, 3, 0x1000, "reset DC speed");
        add_master_command(commands, 8, 0x0934, 2, 0x8001, 3, 0x0c00, "configure DC filter");
        add_master_command(commands, 8, 0x0103, 1, 0x8001, 3, 0, "disable second physical address");
        patch(settings, 62, 12, 2);
        patch(settings, 64, commands.size(), 2);
        settings.insert(settings.end(), commands.begin(), commands.end());
    }

    // Scan-only startup has no slave agent or ESC register writes.
    // Discovery uses explicit acyclic reads after boot in that configuration.
    append(settings, 18);
    append(settings, 2);
    append(settings, 1, 2);
    append(settings, 1, 2);
    settings.resize(settings.size() + 6);
    return settings;
}

Bytes device_registry(const Address& address, bool placeholder)
{
    constexpr std::string_view coupler = "EK1200";
    constexpr std::uint16_t coupler_row_size = 22 + coupler.size();
    Bytes registry;
    append(registry, 26 + master_name.size() + coupler_row_size + (placeholder ? 22 + placeholder_name.size() : 0));
    for (const auto value : {1U, 111U, 1U, placeholder ? 2U : 1U}) append(registry, value, 2);
    registry.insert(registry.end(), address.begin(), address.end());
    append(registry, io_namespace, 2);
    append(registry, master_name.size());
    registry.insert(registry.end(), master_name.begin(), master_name.end());
    append(registry, 0, 2);

    for (const auto value : {unsigned(coupler_row_size), 1U, 0x238bU, 0xffffU}) append(registry, value, 2);
    registry.insert(registry.end(), address.begin(), address.end());
    append(registry, 0, 2);
    append(registry, coupler.size());
    registry.insert(registry.end(), coupler.begin(), coupler.end());
    append(registry, 0, 2);
    if (placeholder) {
        for (const auto value : {unsigned(22 + placeholder_name.size()), 2U, 0x238bU, unsigned(first_station)}) append(registry, value, 2);
        registry.insert(registry.end(), address.begin(), address.end());
        append(registry, first_station, 2);
        append(registry, placeholder_name.size());
        registry.insert(registry.end(), placeholder_name.begin(), placeholder_name.end());
        append(registry, 0, 2);
    }
    return registry;
}

class SeedProject {
public:
    SeedProject()
    {
        document_.InsertEndChild(document_.NewDeclaration());
        auto* root = document_.NewElement("TcBootProject");
        root->SetAttribute("Platform", "TwinCAT OS (ARMV7-M)");
        document_.InsertEndChild(root);
        auto* system = root->InsertNewChildElement("System");
        element(*system, "LockedMemSize", 33554432);
        element(*system, "AffinityMask", "#x1");
        element(*system, "TComSrvAffinity", "#x1");
        auto* runtime = system->InsertNewChildElement("RtParam");
        element(*runtime, "P1", 64);
        element(*runtime, "P2", 1);
        element(*runtime, "P0", 4);
        auto* drivers = root->InsertNewChildElement("Drivers");
        for (const auto* service : {"TcIo", "TcIoECat", "TcIoEth", "TcRTime", "TcRtsObjects"}) {
            auto* driver = drivers->InsertNewChildElement("Driver");
            element(*driver, "Type", 1);
            element(*driver, "ServiceName", service);
        }
        init_ = root->InsertNewChildElement("InitCmds");
        post_ = root->InsertNewChildElement("PostCmds");
    }

    void command(const char* key, unsigned port, std::uint32_t group, std::uint32_t offset,
                 const Bytes& data = {}, const std::string& net_id = {}, int timeout = 0, bool post = false)
    {
        auto* node = (post ? post_ : init_)->InsertNewChildElement("InitCmd");
        element(*node, "key", key);
        element(*node, "port", port);
        if (!net_id.empty()) element(*node, "netId", net_id.c_str());
        element(*node, "iGrp", group);
        element(*node, "iOffs", offset);
        if (!data.empty()) element(*node, "data", hex(data).c_str());
        if (timeout) element(*node, "timeout", timeout);
    }

    void create(std::uint32_t clsid, std::uint32_t id, std::uint32_t owner, unsigned state,
                std::string_view name, const std::vector<Parameter>& parameters,
                std::uint32_t parameter_extent = 0)
    {
        // The SyncUnit is created during PREOP with SAFEOP as its object state.
        const auto* key = id == 0 ? R"(Init1\IO: Create TComObj PREOP)"
            : (state == 2 || clsid == sync_class) ? R"(Init10\IO: Create TComObj PREOP)"
            : state == 4 ? R"(Init11\IO: Create TComObj SAFEOP)" : R"(Init14\IO: Create TComObj OP)";
        command(key, 10, 3, 0, object_record(clsid, id, owner, state, name, parameters, parameter_extent));
    }

    std::string xml()
    {
        tinyxml2::XMLPrinter printer;
        document_.Print(&printer);
        return printer.CStr();
    }

private:
    template<typename T>
    static void element(tinyxml2::XMLElement& parent, const char* name, T value)
    {
        parent.InsertNewChildElement(name)->SetText(value);
    }
    tinyxml2::XMLDocument document_;
    tinyxml2::XMLElement* init_{};
    tinyxml2::XMLElement* post_{};
};
std::string build_seed(std::string_view target_ams, bool placeholder)
{
    const auto address = master_address(target_ams);
    SeedProject project;
    project.command(R"(Init1\IO: Download Config Id)", 300, 0xf100, 4, words({0}));
    project.create(dpram_class, 0, 0, 2, "CX7000 E-Bus verifier", {
        {0x03010062, words({0x20000008, 8})},
        {0x03018063, words({8, 0, dpram_base, 2, 0x88a4, 0x54414343})},
    }, 0x5c);
    project.command(R"(Init4\RTime: Start Interrupt)", 200, 1, 37,
                    words({0, 80, 10'000, 0, 0, 1, 0, 0}));
    project.create(dpram_class, dpram, master, 2, "CX7000 E-Bus DPRAM",
                   {{0x03010062, words({dpram_base, dpram_length})}});
    Bytes adapter_settings(184);
    constexpr std::string_view adapter_name = "CCAT Adapter Port";
    patch(adapter_settings, 0, 1);
    std::copy(adapter_name.begin(), adapter_name.end(), adapter_settings.begin() + 4);
    patch(adapter_settings, 0x48, 0x10000);
    patch(adapter_settings, 0x4c, 0x60);
    patch(adapter_settings, 0x50, 4);
    patch(adapter_settings, 0x54, rt_core);
    patch(adapter_settings, 0x58, io_idle_task);
    patch(adapter_settings, 0x5c, 0xffffffffU);
    project.create(adapter_class, adapter, master, 2, "CX7000 E-Bus adapter", {
        {0x03010050, words({dpram})}, {0x03010051, words({dpram_length})}, {0x03010034, adapter_settings},
    }, 0x1b8);

    Bytes links(84), diagnostics(20);
    patch(links, 0, adapter);
    patch(links, 8, io_idle_task);
    patch(links, 12, info_image);
    patch(links, 16, scan_task);
    patch(links, 48, process_image);
    patch(links, 80, rt_core);
    patch(diagnostics, 0, 1);
    patch(diagnostics, 4, 16);
    patch(diagnostics, 12, 1, 2);
    patch(diagnostics, 14, placeholder, 2);
    std::vector<Parameter> master_parameters{
        {0x03021001, links}, {0x03021002, master_settings(address, placeholder)}, {0x03000004, {1, 0}},
        {0x03021003, initial_schedule(placeholder)},
    };
    if (placeholder) {
        Bytes units(12);
        patch(units, 2, 1, 2);
        std::copy(address.begin(), address.end(), units.begin() + 4);
        patch(units, 10, 1, 2);
        append(units, 1, 2);
        append(units, sync_unit);
        append(units, 0, 2);
        append(units, 1, 2);
        master_parameters.push_back({0x03021004, std::move(units)});
    }
    master_parameters.push_back({0x03021006, std::move(diagnostics)});
    master_parameters.push_back({0x03008005, device_registry(address, placeholder)});
    project.create(master_class, master, 0, 2, master_name, master_parameters);
    const unsigned diagnostic_size = first_diagnostic + (placeholder ? 2U : 0U);
    // The CX7000 runtime rejects a SyncUnit with zero members on entry to SAFEOP.
    // The scan only needs acyclic master requests and does not create a SyncUnit.
    if (placeholder) {
        project.create(sync_class, sync_unit, master, 4, "Open CX7000 SyncUnit", {
            {0x03022001, words({master})}, {0x03023201, words({process_image})}, {0x0302b20e, words({scan_task})},
            {0x03023202, words({info_image})}, {0x03023203, words({placeholder_slave, 0})},
            {0x03023204, words({first_wkc})}, {0x03023205, words({first_diagnostic})},
            {0x03023206, words({0x2fb0})}, {0x03023207, words({diagnostic_size})}, {0x0302b209, words({0})},
            {0x0302b20f, {'<','d','e','f','a','u','l','t','>',0}},
        });
    }
    project.create(task_class, io_idle_task, rt_core, 2, "I/O Idle Task", {
        {0x01000001, task_metadata("I/O Idle Task", 0x154)}, {0x02001001, words({1000000})},
        {0x02001002, words({11})}, {0x02001007, words({1})},
    });
    project.create(task_class, scan_task, rt_core, 2, "EtherCAT scan", {
        {0x01000001, task_metadata("EtherCAT scan", 0x12d)}, {0x02001001, words({scan_period_ns})},
        {0x02001002, words({1})}, {0x02001007, words({1})},
    });
    project.create(image_class, process_image, master, 4, "EtherCAT frame buffer", {
        {0x03000026, words({frame_slot, frame_slot, 9, 0, 0x03000000, 0, 0, 0})},
        {0x03000002, words({0x02000000})}, {0x03000022, words({master})}, {0x02001001, words({scan_period_ns})},
    });
    project.create(image_class, info_image, master, 4, "EtherCAT diagnostics", {
        {0x03000026, words({diagnostic_size + 8, 0, 10, 0, 0x03000000, frame_slot, frame_slot, 0})},
        {0x03000002, words({0x02000000})}, {0x03000022, words({master})},
    });
    if (placeholder) project.command(R"(Init12\IO: Set State TComObj SAFEOP)", 10, 256, 0, words({sync_unit, 4, 0}));
    project.command(R"(Init12\IO: Set State TComObj SAFEOP)", 10, 260, 1, words({master, io_idle_task, scan_task}), {}, 10000);
    if (placeholder) {
        project.create(slave_class, placeholder_slave, master, 8, placeholder_name, {
            {0x03022001, words({master})}, {0x03022002, standard_native_input_startup()},
        });
    }
    project.command(R"(Init15\IO: Set State TComObj PREOP OP)", 10, 259, 0, words({dpram, adapter}));
    for (auto object : {process_image, info_image}) {
        project.command(R"(Init16\IO: Set State TComObj SAFEOP OP)", 10, 256, 0, words({object, 8, 0}));
    }
    if (placeholder) project.command(R"(Init16\IO: Set State TComObj SAFEOP OP)", 10, 256, 0, words({sync_unit, 8, 0}));
    project.command(R"(Init16\IO: Set State TComObj SAFEOP OP)", 10, 259, 0, words({master}), {}, 10000);
    project.command(R"(Init41\IO: Send EtherCAT Init Commands)", master_port, 3, 8, {}, address_string(address), -2147473628);
    project.command(R"(Init16\IO: Set State TComObj SAFEOP OP)", 10, 512, 0, {}, {}, 0, true);
    return project.xml();
}
}

std::string build_master_seed_config(std::string_view target_ams)
{
    return build_seed(target_ams, false);
}

std::string build_master_compile_seed(std::string_view target_ams)
{
    return build_seed(target_ams, true);
}

}
