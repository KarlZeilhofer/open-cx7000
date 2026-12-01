#include "cx7000/boot_seed_config.hpp"
#include "cx7000/native_topology.hpp"
#include "../src/boot_seed_plc_config.hpp"
#include "../src/native_objects.hpp"

#include <iostream>

namespace {
using namespace cx7000;
using namespace cx7000::native;

const Object& with_type(const Project& project, unsigned type)
{
    const auto found = std::find_if(project.objects.begin(), project.objects.end(),
                                    [&](const auto& object) { return object.type == type; });
    require(found != project.objects.end(), "missing generated object");
    return *found;
}

void test_scan_config()
{
    const auto xml = build_master_seed_config("192.0.2.7.1.1");
    require(xml == build_master_seed_config("192.0.2.7.1.1"), "scan project is not deterministic");
    Project project(xml);
    const auto& master = with_type(project, 0x03020001);
    const auto startup = master.field(0x03021002);
    const auto schedule = master.field(0x03021003);
    const auto links = master.field(0x03021001);
    require(hex(startup.first(6)) == "c00002070201" && word(startup, 6, 2) == 65535
            && word(startup, 14, 2) == 0 && word(startup, 62, 2) == 0,
            "scan master address or startup command count is invalid");
    require(word(schedule, 34, 2) == 1 && word(schedule, 56, 1) == 7
            && word(schedule, 58) == 0x01300000, "scan project must only schedule an AL-status broadcast read");
    require(word(schedule, 26, 2) == 0 && word(schedule, 28, 2) == 1
            && word(schedule, 30, 2) == 1536, "incorrect scan frame buffer metadata");
    require(word(links, 40) == 0 && word(links, 48) == 0x03040020
            && word(links, 80) == 0x02000000, "incorrect master process-image and runtime bindings");
    require(word(master.field(0x03008005), 10, 2) == 1, "scan registry must only have the virtual coupler");
    const auto& verifier = with_type(project, 0x03010062);
    const auto& adapter = with_type(project, 0x03010023);
    require(verifier.id == 0 && word(verifier.bytes, 180) == 0x5c && word(adapter.bytes, 180) == 0x1b8,
            "incorrect CCAT parameter extents");
    require(!master.fields.contains(0x03021004), "scan master must not reference a SyncUnit");
    bool has_start = false;
    for (auto* command = project.commands->FirstChildElement("InitCmd"); command;
         command = command->NextSiblingElement("InitCmd")) {
        require(text(command, "port") != "851", "scan project created a PLC command");
        if (text(command, "port") != "65535") continue;
        require(text(command, "netId") == "192.0.2.7.2.1" && text(command, "iGrp") == "3"
                && text(command, "iOffs") == "8", "incorrect scan master initialization destination");
        has_start = true;
    }
    require(has_start, "missing scan master initialization command");
    for (const auto& object : project.objects) {
        require(object.type != 0x08500001 && object.type != 0x01020060 && object.type != 0x03020004
                && object.field(0x03022002).empty(), "unexpected PLC, link or slave in scan project");
    }
}

void test_compile_seed()
{
    const auto xml = build_master_compile_seed("192.0.2.7.1.1");
    Project seed(xml);
    const auto& sync_unit = with_type(seed, 0x03020004);
    require(word(sync_unit.bytes, 24) == 4
            && text(seed.nodes.at(sync_unit.id), "key") == R"(Init10\IO: Create TComObj PREOP)",
            "SyncUnit must be created during PREOP with SAFEOP state");
    require(word(with_type(seed, 0x03020001).field(0x03021002), 14, 2) == 1,
            "compilation scaffold requires a placeholder terminal");

    constexpr Identity identity{2, 0x03ec3052, 0x00110000};
    Bus bus;
    bus.physical_count = 1;
    Terminal terminal;
    terminal.position = 1;
    terminal.identity = identity;
    bus.configured.push_back(terminal);
    const auto profile = parse_native_profile(R"xml(
        <EtherCATInfo>
          <Vendor><Id>#x2</Id></Vendor>
          <Descriptions><Devices>
            <Device Physics="KK">
              <Type ProductCode="#x03ec3052" RevisionNo="#x00110000">EL1004</Type>
              <Name>Digital input</Name>
              <Fmmu>Inputs</Fmmu>
              <Sm StartAddress="#x1000" ControlByte="#x0" DefaultSize="1" Enable="1">Inputs</Sm>
              <TxPdo Sm="0" Fixed="1" Mandatory="1">
                <Index>#x1a00</Index><Name>Input</Name>
                <Entry><Index>#x6000</Index><SubIndex>1</SubIndex><BitLen>1</BitLen><Name>Input</Name><DataType>BOOL</DataType></Entry>
              </TxPdo>
            </Device>
          </Devices></Descriptions>
        </EtherCATInfo>
    )xml", identity);
    const auto generated = compile_native_topology(xml, bus, std::array{profile});
    verify_native_topology_replacement(xml, generated.xml);
    Project configured(generated.xml);
    const auto payload = with_type(configured, 0x03021010).field(0x03022002);
    require(word(payload, 0x2c) == identity.product && word(payload, 0x3a, 2) == 1001,
            "generated EtherCAT terminal does not match the scan");
}

void test_plc_symbols()
{
    constexpr auto target = "192.0.2.7.1.1";
    Project project(add_seed_plc_configuration(build_master_compile_seed(target), target));
    const tinyxml2::XMLElement* download = nullptr;
    bool initialization_started = false;
    for (auto* command = project.commands->FirstChildElement("InitCmd"); command;
         command = command->NextSiblingElement("InitCmd")) {
        if (text(command, "key").starts_with("Init41")) initialization_started = true;
        if (text(command, "port") != "851" || text(command, "iGrp") != "61468") continue;
        require(!download && !initialization_started && text(command, "key") == R"(Init28\IO: Download Symbols)"
                && text(command, "iOffs") == "0", "incorrect PLC symbol download order or destination");
        download = command;
    }
    require(download, "missing generated PLC symbols");
    const auto data = unhex(text(download, "data"));
    require(word(data, 0, 2) == 4 && word(data, 2, 2) == 64 && word(data, 4) == 1
            && word(data, 8) == data.size() - 64 && word(data, 12) == 0 && word(data, 16) == 0
            && word(data, 20) == 0 && word(data, 24) == 65001 && word(data, 32) == 0 && word(data, 36) == 0,
            "incorrect generated PLC symbol table header");
    require(hex(part(data, 48, 16)) == "7660080d10ad55a2702ccd5b3ee865b6",
            "incorrect generated PLC symbol table checksum");
    const auto symbol = part(data, 64, data.size() - 64);
    require(word(symbol, 0) == symbol.size() && word(symbol, 4) == 0x4040 && word(symbol, 8) == 0xa0004
            && word(symbol, 12) == 4 && word(symbol, 16) == 19 && word(symbol, 20) == 0x20,
            "incorrect status version symbol type or address");
    const std::string labels(symbol.begin() + 30, symbol.end());
    require(word(symbol, 24, 2) == 24 && word(symbol, 26, 2) == 5 && word(symbol, 28, 2) == 0
            && labels.starts_with(std::string_view("OpenCX7000.StatusVersion\0UDINT\0\0", 32)),
            "incorrect status version symbol name or type");
}

}

int main()
{
    try {
        test_scan_config();
        test_compile_seed();
        test_plc_symbols();
        for (const auto* invalid : {"", "0.0.0.0.1.1", "192.0.2.7.2.1", "192.0.2.256.1.1", "192.0.2.7.1.1."}) {
            bool rejected = false;
            try { build_master_seed_config(invalid); }
            catch (const std::runtime_error&) { rejected = true; }
            require(rejected, "incorrect AMS Net ID accepted");
        }
        std::cout << "Generated scan project and native topology scaffold verified\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
