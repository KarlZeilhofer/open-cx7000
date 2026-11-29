#include <cx7000/project.hpp>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <array>
#include <functional>
#include <iostream>
#include <stdexcept>

namespace {
using namespace cx7000;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void rejects(std::string_view json, const char* message)
{
    bool rejected = false;
    try { (void)import_configuration(json); } catch (const std::exception&) { rejected = true; }
    check(rejected, message);
}
std::string edit(const std::string& input, const std::function<void(rapidjson::Document&)>& fn)
{
    rapidjson::Document document; document.Parse(input.c_str());
    check(!document.HasParseError(), "Invalid test configuration"); fn(document);
    rapidjson::StringBuffer buffer; rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    document.Accept(writer); return {buffer.GetString(), buffer.GetSize()};
}
View fixture()
{
    View view;
    view.bus.controller = {"192.0.2.70", "192.0.2.70.1.1", "CX7000 Testgerät"};
    view.bus.master_net_id = "192.0.2.70.3.1";
    view.bus.local_net_id = "198.51.100.25.1.7";
    Terminal terminal;
    terminal.position = 1; terminal.station = 1201;
    terminal.identity = {2, 0x0bf63052U, 0xffffffffU}; terminal.serial = 0xf1234567U;
    terminal.model = "EL Mixed"; terminal.dc_mode = "DC-Synchron";
    terminal.pdo_assignment = {{2, {0x1600, 0x1603}}, {3, {0x1a01, 0x1a00}}};
    view.bus.configured.push_back(terminal); view.bus.physical_count = 1;
    constexpr std::array<unsigned, 11> bits{1, 8, 8, 16, 16, 32, 32, 64, 64, 32, 64};
    unsigned input_bit = 0, output_bit = 0;
    for (unsigned i = 0; i < bits.size(); ++i) {
        Channel channel;
        channel.id = "mixed." + std::to_string(i); channel.name = "Wert " + std::to_string(i);
        channel.terminal = terminal.model; channel.output = i % 2;
        channel.type = Type(i); channel.station = 1; channel.pdo = channel.output ? 0x1600 : 0x1a00;
        channel.index = channel.output ? 0x7000 : 0x6000; channel.subindex = i + 1;
        channel.bit_length = bits[i];
        auto& offset = channel.output ? output_bit : input_bit;
        channel.bit_offset = offset; offset += bits[i];
        view.channels.push_back(channel);
    }
    // A three-bit unsigned ESI field remains a supported UINT-family scalar.
    auto partial = view.channels[2]; partial.id = "status.bits"; partial.name = "Statusbits";
    partial.subindex = 12; partial.bit_length = 3; partial.bit_offset = input_bit;
    view.channels.push_back(partial);
    view.timeout = std::chrono::milliseconds(875);
    Gateway gateway(false); gateway.preview(view.bus, view.channels); gateway.timeout(view.timeout);
    return gateway.view();
}
void test_roundtrip()
{
    const auto original = fixture();
    const auto json = export_json(original, "127.0.0.1", 1505);
    const auto imported = import_configuration(json);
    check(!imported.simulated && !imported.active && !imported.standalone && !imported.program_running,
          "Offline import enabled hardware or retained runtime state");
    check(imported.bus.controller.address == original.bus.controller.address
        && imported.bus.controller.net_id == original.bus.controller.net_id
        && imported.bus.controller.name == original.bus.controller.name
        && imported.bus.local_net_id == original.bus.local_net_id
        && imported.bus.master_net_id == original.bus.master_net_id, "Controller or AMS routes were lost");
    check(imported.timeout == original.timeout && imported.bus.physical_count == 1, "Watchdog or expected inventory changed");
    const auto& terminal = imported.bus.configured.at(0);
    const auto& before = original.bus.configured.at(0);
    check(terminal.position == before.position && terminal.station == 1201 && terminal.identity == before.identity
        && terminal.serial == before.serial && terminal.model == before.model
        && terminal.dc_mode == before.dc_mode && terminal.pdo_assignment == before.pdo_assignment,
          "Terminal identity, station, PDO selection or DC mode changed");
    check(imported.channels.size() == original.channels.size(), "Channel directory was truncated");
    for (std::size_t i = 0; i < original.channels.size(); ++i) {
        const auto& a = original.channels[i]; const auto& b = imported.channels[i];
        check(a.id == b.id && a.name == b.name && a.terminal == b.terminal && a.output == b.output
            && a.type == b.type && a.station == b.station && a.pdo == b.pdo && a.index == b.index
            && a.subindex == b.subindex && a.bit_offset == b.bit_offset && a.bit_length == b.bit_length
            && a.area == b.area && a.address == b.address, "A channel scalar or PDO mapping changed");
        check(!b.receiver_bit && imported.values.at(i) == 0 && !imported.overridden.at(i), "Import trusted runtime channel state");
    }
    check(export_json(imported, "127.0.0.1", 1505) == json, "Configuration JSON did not roundtrip exactly");
    const auto untrusted_runtime = edit(json, [](auto& doc) {
        doc["active"].SetBool(true); doc["standalone"].SetBool(true); doc["program_running"].SetBool(true);
        auto& channel = doc["channels"][0]; channel["available"].SetBool(true);
        channel.AddMember("receiver_image_bit", 123U, doc.GetAllocator());
    });
    const auto safe = import_configuration(untrusted_runtime);
    check(!safe.active && !safe.standalone && !safe.channels[0].receiver_bit, "Offline import trusted hardware attachment metadata");
    const auto legacy = edit(json, [](auto& doc) {
        doc["controller"].RemoveMember("local_ams_net_id");
        doc["controller"]["terminals"][0].RemoveMember("station");
    });
    const auto compatibility = import_configuration(legacy);
    check(compatibility.bus.local_net_id == "127.0.0.1.1.1" && compatibility.bus.configured[0].station == 1001,
          "Missing legacy optional route/station defaults changed");
}
void test_rejections()
{
    for (const auto* input : {"", " ", "{", "[]", "null", "{}"}) rejects(input, "Empty or malformed JSON was imported");
    const auto json = export_json(fixture(), "127.0.0.1", 1505);
    const auto invalid = [&](const std::function<void(rapidjson::Document&)>& fn, const char* message) {
        rejects(edit(json, fn), message);
    };
    invalid([](auto& d) { d["schema_version"].SetUint(2); }, "Unknown schema was imported");
    invalid([](auto& d) { d["mode"].SetString("simulation"); }, "Simulation export was treated as a hardware plan");
    invalid([](auto& d) { d["controller"].SetNull(); }, "Malformed controller object was imported");
    invalid([](auto& d) { d["controller"]["terminals"].SetObject(); }, "Malformed terminal inventory was imported");
    invalid([](auto& d) { d["channels"].SetObject(); }, "Malformed channel directory was imported");
    invalid([](auto& d) { d["controller"]["terminals"][0]["station"].SetUint(65536); }, "Overflowing station was imported");
    invalid([](auto& d) { d["controller"]["terminals"][0]["position"].SetUint(2); }, "Noncontiguous terminal position was imported");
    invalid([](auto& d) { d["controller"]["terminals"][0]["revision"].SetInt64(-1); }, "Negative hardware identity was imported");
    invalid([](auto& d) { d["controller"]["terminals"][0]["vendor"].SetUint64(0x100000000ULL); }, "Overflowing identity was imported");
    invalid([](auto& d) { d["controller"]["terminals"][0]["dc_mode"].SetUint(1); }, "Nontext DC mode was imported");
    invalid([](auto& d) { d["controller"]["terminals"][0]["pdo_assignment"][0]["sm"].SetUint(16); }, "Invalid SyncManager was imported");
    invalid([](auto& d) { d["controller"]["terminals"][0]["pdo_assignment"][1]["sm"].SetUint(2); }, "Duplicate SyncManager was imported");
    invalid([](auto& d) { d["controller"]["terminals"][0]["pdo_assignment"][0]["pdos"][0].SetUint(65536); }, "Overflowing PDO assignment was imported");
    invalid([](auto& d) { d["controller"]["terminals"][0]["pdo_assignment"][0]["pdos"][0].SetDouble(1.5); }, "Fractional PDO assignment was imported");
    invalid([](auto& d) { d["channels"][0]["direction"].SetString("both"); }, "Unknown channel direction was imported");
    invalid([](auto& d) { d["channels"][0]["type"].SetString("STRING"); }, "Unsupported channel scalar was imported");
    invalid([](auto& d) { d["channels"][0]["object_index"].SetUint(65536); }, "Overflowing object index was imported");
    invalid([](auto& d) { d["channels"][0]["pdo_index"].SetUint(65536); }, "Overflowing PDO index was imported");
    invalid([](auto& d) { d["channels"][0]["subindex"].SetUint(256); }, "Overflowing subindex was imported");
    invalid([](auto& d) { d["channels"][0]["terminal_position"].SetUint(2); }, "Nonexistent terminal reference was imported");
    invalid([](auto& d) { d["channels"][0]["bit_length"].SetUint(0); }, "Zero-width channel was imported");
    invalid([](auto& d) { d["channels"][0]["bit_length"].SetUint(8); }, "BOOL with invalid width was imported");
    invalid([](auto& d) { d["channels"][2]["bit_length"].SetUint(64); }, "Byte scalar with invalid width was imported");
    invalid([](auto& d) { d["channels"][9]["bit_length"].SetUint(16); }, "REAL with invalid width was imported");
    invalid([](auto& d) { d["channels"][10]["bit_length"].SetUint(32); }, "LREAL with invalid width was imported");
    invalid([](auto& d) { d["channels"][0]["sync_manager_bit_offset"].SetInt(-1); }, "Negative bit offset was imported");
    invalid([](auto& d) { d["channels"][0]["bit_length"].SetString("1"); }, "String-valued width was imported");
    invalid([](auto& d) { d["channels"][0]["name"].SetString("bad\0name", 8, d.GetAllocator()); }, "Embedded text null was imported");
    invalid([](auto& d) { d["channels"][1]["id"].SetString("mixed.0"); }, "Duplicate channel ID was imported");
}
}
int main()
{
    try { test_roundtrip(); test_rejections(); std::cout << "Hardware configuration import tests passed\n"; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
