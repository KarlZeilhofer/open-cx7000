#include "boot_seed_plc_config.hpp"
#include "cx7000/boot_seed_app.hpp"
#include "cx7000/process_wire.hpp"
#include "native_objects.hpp"

#include <openssl/evp.h>

#include <array>
#include <initializer_list>

namespace cx7000 {
namespace {
using namespace native;
using Element = tinyxml2::XMLElement;

constexpr std::uint32_t plc_class = 0x08500001, plc_service = 0x08500000;
constexpr std::uint32_t plc_instance = 0x08502000, plc_task_context = 0x08502001, auxiliary_task = 0x08500010;
constexpr std::uint32_t bus_link = 0x02030010, onboard_link = 0x02030020;
constexpr std::uint32_t onboard = 0x03020006, onboard_mailbox = 0x03180006, onboard_image = 0x03040040;
constexpr std::uint32_t onboard_device = 0x03010020, idle_task = 0x03000011;
constexpr std::uint32_t sync_class = 0x03020004, cycle_task_class = 0x01020001;
constexpr unsigned plc_port = 851, target_station = 1000, cycle_priority = 20;
constexpr unsigned onboard_output = 2, onboard_input = 10, onboard_output_bytes = 4, onboard_input_bytes = 10;
constexpr unsigned op = 8, safeop = 4, preop = 2;
constexpr std::string_view task_name = "PlcTask", plc_name = "WatchdogPLC";

using Parameter = std::pair<std::uint32_t, Bytes>;

Bytes words(std::initializer_list<std::uint32_t> values, unsigned size = 4)
{
    Bytes result;
    for (const auto value : values) append(result, value, size);
    return result;
}

void append_string(Bytes& bytes, std::string_view text, unsigned trailing_nulls = 0)
{
    bytes.insert(bytes.end(), text.begin(), text.end());
    bytes.insert(bytes.end(), trailing_nulls, 0);
}

Bytes string_bytes(std::string_view text, unsigned trailing_nulls = 0)
{
    Bytes result;
    append_string(result, text, trailing_nulls);
    return result;
}

Bytes plc_symbols()
{
    constexpr std::string_view name = "OpenCX7000.StatusVersion", type = "UDINT";
    constexpr unsigned plc_memory_group = 0x4040, ads_uint32 = 19, ads_readonly = 0x20;
    constexpr auto address = process_image_control_address + offsetof(ProcessRuntimeStatus, version);
    auto symbol = words({0, plc_memory_group, address, sizeof(std::uint32_t), ads_uint32, ads_readonly});
    for (auto length : {name.size(), type.size(), std::size_t{0}}) append(symbol, length, 2);
    append_string(symbol, name, 1);
    append_string(symbol, type, 2); // Type and empty comment terminators.
    symbol.resize((symbol.size() + 7) & ~std::size_t{7}, 0);
    patch(symbol, 0, symbol.size());

    // The version-4 ADS download has a 64-byte header. The table contains one
    // uncompressed symbol, with neither a datatype table nor dynamic slots.
    auto download = words({0x00400004, 1, static_cast<unsigned>(symbol.size()), 0, 0, 0, 65001, 0x94, 0, 0, 0, 0});
    std::array<unsigned char, 16> checksum{};
    unsigned checksum_size{};
    require(EVP_Digest(symbol.data(), symbol.size(), checksum.data(), &checksum_size, EVP_md5(), nullptr) == 1
            && checksum_size == checksum.size(), "could not calculate the PLC symbol table checksum");
    download.insert(download.end(), checksum.begin(), checksum.end());
    download.insert(download.end(), symbol.begin(), symbol.end());
    return download;
}

void set_object_name(Bytes& bytes, std::string_view name)
{
    require(name.size() < 128, "invalid TcCOM object name");
    std::fill_n(bytes.begin() + 48, 128, 0);
    std::copy(name.begin(), name.end(), bytes.begin() + 48);
}

Bytes object_record(std::uint32_t clsid, std::uint32_t id, std::uint32_t owner, std::uint32_t state,
                    std::string_view name, std::initializer_list<Parameter> parameters,
                    unsigned native_parameter_extent = 0)
{
    Bytes result(192);
    patch(result, 0, clsid);
    patch(result, 8, 0xf0);
    patch(result, 12, 0x64000000);
    patch(result, 16, id);
    patch(result, 20, owner);
    patch(result, 24, state);
    set_object_name(result, name);
    patch(result, 184, parameters.size());
    auto remaining = parameters.size();
    for (const auto& [parameter, data] : parameters) {
        append(result, 0);
        append(result, parameter);
        append(result, data.size());
        result.insert(result.end(), data.begin(), data.end());
        if (--remaining || !native_parameter_extent) {
            result.resize((result.size() + 3) & ~std::size_t{3});
        }
    }
    patch(result, 176, result.size() - 180);
    patch(result, 180, native_parameter_extent ? native_parameter_extent : result.size() - 192);
    return result;
}

unsigned phase(std::string_view key)
{
    require(key.starts_with("Init"), "unexpected generated boot command");
    unsigned result{};
    const auto parsed = std::from_chars(key.data() + 4, key.data() + key.size(), result);
    require(parsed.ec == std::errc{}, "unexpected generated boot command phase");
    return result;
}

template<typename T>
void element(Element& parent, const char* name, T value)
{
    parent.InsertNewChildElement(name)->SetText(value);
}

void command(Project& project, const char* key, unsigned port, std::uint32_t group, std::uint32_t offset,
             const Bytes& payload, unsigned timeout = 0)
{
    const auto wanted = phase(key);
    auto* node = project.document.NewElement("InitCmd");
    element(*node, "key", key);
    element(*node, "port", port);
    element(*node, "iGrp", group);
    element(*node, "iOffs", offset);
    if (!payload.empty()) element(*node, "data", hex(payload).c_str());
    if (timeout) element(*node, "timeout", timeout);

    auto* after = project.commands->LastChildElement("InitCmd");
    while (after && phase(text(after, "key")) > wanted) after = after->PreviousSiblingElement("InitCmd");
    if (after) project.commands->InsertAfterChild(after, node);
    else project.commands->InsertFirstChild(node);
}

Bytes onboard_ams(std::string_view address)
{
    Bytes net_id;
    for (unsigned i = 0; i < 6; ++i) {
        const auto separator = address.find('.');
        const auto octet = address.substr(0, separator);
        require(!octet.empty() && (separator == std::string_view::npos) == (i == 5), "invalid target AMS Net ID");
        unsigned value{};
        const auto* end = octet.data() + octet.size();
        const auto parsed = std::from_chars(octet.data(), end, value);
        require(parsed.ec == std::errc{} && parsed.ptr == end && value <= 255, "invalid target AMS Net ID octet");
        append(net_id, value, 1);
        if (separator != std::string_view::npos) address.remove_prefix(separator + 1);
    }
    require(net_id[4] == 1 && net_id[5] == 1, "expected the CX7000 system AMS Net ID");
    net_id[4] = 3;
    return net_id;
}

Bytes task_metadata(std::string_view name, unsigned properties, unsigned size)
{
    Bytes metadata(16);
    patch(metadata, 8, properties, 2);
    patch(metadata, 10, size - metadata.size(), 2);
    append_string(metadata, name);
    metadata.resize(size, 0);
    return metadata;
}

Bytes digital_assignments()
{
    Bytes table(8);
    const auto sdo = [&](unsigned state, unsigned index, const Bytes& data, std::string_view name) {
        const auto record = table.size();
        table.resize(record + 32, 0);
        patch(table, record, state, 2);
        patch(table, record + 2, 3, 2); // CoE.
        patch(table, record + 4, data.size() + 8);
        patch(table, record + 8, name.size());
        patch(table, record + 12, 3);
        append(table, 0x30, 1); // Complete-access SDO download.
        append(table, index, 2);
        append(table, 0, 1);
        append(table, data.size());
        table.insert(table.end(), data.begin(), data.end());
        append_string(table, name, 1);
    };
    sdo(2, 0x1c12, words({4, 0x1600, 0x1610, 0x1620, 0x1630}, 2), "download pdo 0x1C12 index");
    sdo(2, 0x1c13, words({9, 0x1a80, 0x1a00, 0x1a10, 0x1a20, 0x1a30, 0x1a40, 0x1a50, 0x1a60, 0x1a70}, 2),
        "download pdo 0x1C13 index");
    auto slots = words({8}, 2);
    for (auto channel : {0x301b74U, 0U, 0x1b74U, 0U, 0x101b74U, 0U, 0x201b74U, 0U}) append(slots, channel);
    sdo(0x4000, 0xf030, slots, "download slot cfg");
    patch(table, 0, 3);
    patch(table, 4, table.size() - 8, 2);
    return table;
}

Bytes onboard_registry(const Bytes& ams)
{
    constexpr std::string_view device_name = "CX7000 Onboard", module = "CX7028";
    const auto row_size = 22 + module.size();
    auto registry = words({static_cast<unsigned>(26 + device_name.size() + row_size)});
    for (auto value : {1U, 161U, 2U, 1U}) append(registry, value, 2);
    registry.insert(registry.end(), ams.begin(), ams.end());
    append(registry, 0, 2);
    append(registry, device_name.size());
    append_string(registry, device_name, 2);
    for (auto value : {static_cast<unsigned>(row_size), 1U, 0x2578U, 0U}) append(registry, value, 2);
    registry.insert(registry.end(), ams.begin(), ams.end());
    append(registry, target_station, 2);
    append(registry, module.size());
    append_string(registry, module, 2);
    return registry;
}

const Object& find_unique(const Project& project, unsigned value, bool by_type)
{
    const Object* found = nullptr;
    for (const auto& object : project.objects) {
        if ((by_type ? object.type : object.id) != value) continue;
        require(!found, "ambiguous generated PLC scaffold object");
        found = &object;
    }
    require(found, "missing generated PLC scaffold object");
    return *found;
}

void add_plc_objects(Project& project, unsigned cycle_task)
{
    // The configuration ID and the PLC application ID are independent. The
    // runtime's 16-byte application field starts with the identifier also
    // encoded in the generated Port_851.app header.
    command(project, R"(Init1\IO: Create TComObj PREOP)", 10, 3, 0,
            object_record(0x02000002, auxiliary_task, plc_service, preop, "AuxTask", {
                {0x01000001, task_metadata("AuxTask", 0x010e, 24)},
                {0x02001002, words({50})}, {0x02001007, words({1})},
            }));
    command(project, R"(Init3\IO: Set State TComObj SAFEOP)", 10, 256, 0, words({auxiliary_task, safeop, 0}));
    command(project, R"(Init10\IO: Create TComObj PREOP)", 10, 3, 0,
            object_record(plc_class, plc_instance, plc_service, preop, "WatchdogPLC Instance", {
                {0x08508045, words({0})}, {0x08500003, string_bytes("Port_851", 1)},
                {0x0850000c, string_bytes(plc_name, 1)}, {0x08500004, words({plc_port}, 2)},
                {0x0850000b, words({auxiliary_task})}, {0x0850000d, words({seed_application_id})},
                {0x0850801b, {1}}, {0x08508047, words({seed_application_id, 0, 0, 0})},
                {0x08500005, words({plc_task_context})}, {0x0850800f, words({0})},
                {0x08508019, string_bytes(task_name, 2)}, {0x0850801a, words({cycle_task})},
                {0x0850801c, words({0x10000})}, {0x08500006, words({bus_link, onboard_link})},
            }));
    command(project, R"(Init28\IO: Download Symbols)", plc_port, 0xf01c, 0, plc_symbols());
    command(project, R"(Init43\IO: Set State TComObj SAFEOP)", 10, plc_instance, 0x08500009, words({safeop}), 50000);
    command(project, R"(Init45\IO: Set State TComObj SAFEOP OP)", 10, plc_instance, 0x08500009, {}, 50000);
}

void add_onboard_io(Project& project, const Bytes& ams, unsigned cycle_task, unsigned cycle_ns)
{
    auto mailbox_address = ams;
    append(mailbox_address, target_station, 2);
    command(project, R"(Init10\IO: Create TComObj PREOP)", 10, 3, 0,
            object_record(0x03021016, onboard_mailbox, onboard, preop, "CX7028 Mailbox", {
                {0x03021014, words({0x1000, 0x1000, 64, 244, 0x1080, 0x10f4, 64, 244, 0x0c0c, 0, 0, 100, 5000}, 2)},
                {0x03021016, words({idle_task})}, {0x03021015, mailbox_address},
                {0x03022005, digital_assignments()},
            }, 406));
    auto io_layout = words({onboard_image, onboard_output, onboard_input});
    append(io_layout, onboard_output_bytes, 2);
    append(io_layout, onboard_input_bytes, 2);
    const auto interface = words({0, 0, 4});
    io_layout.insert(io_layout.end(), interface.begin(), interface.end());
    command(project, R"(Init10\IO: Create TComObj PREOP)", 10, 3, 0,
            object_record(0x031200e0, onboard, onboard, preop, "CX7028", {
                {0x03120103, words({8}, 2)}, {0x03002060, words({cycle_task})}, {0x03000028, ams},
                {0x0300002f, words({target_station}, 2)}, {0x03000004, words({2}, 2)},
                {0x03008005, onboard_registry(ams)}, {0x03002103, words({2})},
                {0x03120700, words({64})}, {0x03120701, words({244})}, {0x03120102, words({onboard_mailbox})},
                {0x03002030, io_layout},
            }, 440));
    command(project, R"(Init11\IO: Create TComObj SAFEOP)", 10, 3, 0,
            object_record(0x03000022, onboard_image, onboard_device, safeop, "CX7028 process image", {
                {0x03000026, words({onboard_input + onboard_input_bytes, onboard_output + onboard_output_bytes,
                                   1, 0, 0x03000000, 0, 0, 0})},
                {0x03000002, words({0x02000000})}, {0x03000022, words({onboard_device})},
                {0x02001001, words({cycle_ns})},
            }));
    command(project, R"(Init12\IO: Set State TComObj SAFEOP)", 10, 256, 0, words({onboard_mailbox, safeop, 0}), 10000);
    command(project, R"(Init15\IO: Set State TComObj PREOP OP)", 10, 256, 0, words({onboard, op, 0}), 10000);
    command(project, R"(Init16\IO: Set State TComObj SAFEOP OP)", 10, 256, 0, words({onboard_image, op, 0}));
}

void add_copy_link(Project& project, unsigned id, unsigned image, unsigned cycle_ns, const Bytes& input,
                   std::string_view name)
{
    command(project, R"(Init10\IO: Create TComObj PREOP)", 10, 3, 0,
            object_record(0x01020060, id, plc_task_context, preop, name, {
                {0x03002103, words({2})}, {0x0300a109, {0}}, {0x03002020, words({0})},
                {0x03002021, words({plc_task_context})}, {0x03002030, words({plc_instance})},
                {0x03002031, words({image})}, {0x02001001, words({cycle_ns})}, {0x02001002, words({cycle_priority})},
                {0x01020062, input}, {0x01020063, {}}, {0x01028066, {0}},
            }));
    command(project, R"(Init11\IO: Set Para TComObj PREOP)", 10, id, 0x0300a106, {1});
}
}

std::string add_seed_plc_configuration(std::string_view master_xml, std::string_view target_ams)
{
    Project project(master_xml);
    const auto ams = onboard_ams(target_ams);
    require(std::none_of(project.objects.begin(), project.objects.end(), [](const auto& object) {
        return object.type == plc_class || object.id == auxiliary_task || object.id == bus_link ||
            object.id == onboard_link || object.id == onboard || object.id == onboard_mailbox || object.id == onboard_image;
    }), "PLC seed requires the generated master scaffold without a PLC or onboard instance");
    const auto& sync = find_unique(project, sync_class, true);
    const auto cycle_id = word(sync.field(0x0302b20e), 0);
    const auto ebus_image = word(sync.field(0x03023201), 0);
    const auto& cycle = find_unique(project, cycle_id, false);
    const auto period_ns = word(cycle.field(0x02001001), 0);
    require(cycle.type == cycle_task_class && period_ns != 0, "missing generated E-bus cyclic task");

    auto* root = project.document.RootElement();
    auto* drivers = root->FirstChildElement("Drivers");
    auto* runtime = root->FirstChildElement("System");
    auto* parameters = runtime ? runtime->FirstChildElement("RtParam") : nullptr;
    auto* task_count = parameters ? parameters->FirstChildElement("P0") : nullptr;
    require(drivers && task_count, "incomplete generated E-bus system configuration");
    task_count->SetText(5);
    if (!runtime->FirstChildElement("RequiredTargetVersion")) element(*runtime, "RequiredTargetVersion", "3.1.4021");
    const auto insert_driver = [&](std::string_view after, const char* service) {
        for (auto* existing = drivers->FirstChildElement("Driver"); existing;
             existing = existing->NextSiblingElement("Driver")) {
            if (text(existing, "ServiceName") != after) continue;
            auto* driver = project.document.NewElement("Driver");
            element(*driver, "Type", 1);
            element(*driver, "ServiceName", service);
            drivers->InsertAfterChild(existing, driver);
            return;
        }
        require(false, "missing driver in generated E-bus system configuration");
    };
    insert_driver("TcIo", "TcIoDrivers");
    insert_driver("TcIoEth", "TcPlc30");

    auto task = replace(cycle, {{0x01000001, task_metadata(task_name, 0x015e, 23)},
                                {0x02001002, words({cycle_priority})}});
    set_object_name(task.bytes, task_name);
    project.update(task);
    add_onboard_io(project, ams, cycle_id, period_ns);
    add_copy_link(project, bus_link, ebus_image, period_ns, {}, "WatchdogPLC - E-bus");
    // One onboard input establishes the absolute-address copy ABI. The typed
    // I/O compiler replaces this bootstrap link with the full process map.
    const auto seed_copy = words({0, 0, (onboard_input + 2) * 8, process_image_input_address * 8, 1, 0, 0, 3});
    add_copy_link(project, onboard_link, onboard_image, period_ns, seed_copy, "WatchdogPLC - CX7028");
    add_plc_objects(project, cycle_id);
    return project.xml();
}
}
