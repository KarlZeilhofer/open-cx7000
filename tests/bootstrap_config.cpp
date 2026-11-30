#include "cx7000/bootstrap_config.hpp"
#include "../src/native_objects.hpp"

#include <array>
#include <iostream>

namespace {
using namespace cx7000;
using namespace cx7000::native;
using Prefix = std::array<std::uint8_t, 4>;

void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void reject(const auto& action)
{
    try { action(); }
    catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Invalid bootstrap configuration was accepted");
}

void ams(Bytes& data, std::size_t offset, const Prefix& prefix, unsigned service)
{
    std::copy(prefix.begin(), prefix.end(), data.begin() + offset);
    data[offset + 4] = service;
    data[offset + 5] = 1;
}

Bytes registry(const Prefix& prefix, unsigned service, unsigned count)
{
    // A two-byte terminated empty parent name and two-byte terminated child names.
    Bytes bytes(26 + count * 22);
    patch(bytes, 0, bytes.size());
    patch(bytes, 10, count, 2);
    ams(bytes, 12, prefix, service);
    for (unsigned row = 0; row < count; ++row) {
        const auto start = 26 + row * 22;
        patch(bytes, start, 22, 2);
        patch(bytes, start + 2, row + 1, 2);
        ams(bytes, start + 8, prefix, service);
    }
    return bytes;
}

std::string command(unsigned type, unsigned id, unsigned owner, std::string_view name,
                    const std::map<unsigned, Bytes>& fields)
{
    Bytes header(180);
    patch(header, 0, type);
    patch(header, 8, 0xf0);
    patch(header, 12, 0x64000000);
    patch(header, 16, id);
    patch(header, 20, owner);
    std::copy(name.begin(), name.end(), header.begin() + 48);
    const auto packed = replace(object(std::move(header)), fields);
    return "<InitCmd><port>10</port><iGrp>3</iGrp><data>" + hex(packed.bytes) + "</data></InitCmd>";
}

std::string fixture(const Prefix& prefix, bool incorrect_mailbox = false, std::string_view extra_command = {})
{
    Bytes start(16), units(32), mailbox(8), device(6), input(60), output(60);
    ams(start, 0, prefix, 2);
    patch(start, 6, 65535, 2);
    patch(start, 14, 2, 2);
    ams(units, 4, prefix, 2);
    patch(units, 10, 2, 2);
    patch(units, 12, 1, 2);
    patch(units, 14, 1, 2);
    ams(units, 16, prefix, 2);
    patch(units, 22, 1002, 2);
    patch(input, 58, 1001, 2);
    patch(output, 58, incorrect_mailbox ? 1003 : 1002, 2);
    ams(mailbox, 0, prefix, 3);
    patch(mailbox, 6, 1000, 2);
    ams(device, 0, prefix, 3);
    std::string address;
    for (const auto octet : prefix) address += std::to_string(octet) + '.';
    return "<TcBootProject Platform=\"TwinCAT OS (ARMV7-M)\"><InitCmds>"
        + command(0x03020001, 1, 0, "CX7000 E-Bus", {{0x03021002, start}, {0x03021004, units}, {0x03008005, registry(prefix, 2, 3)}})
        + command(0x03021010, 2, 1, "EL1004", {{0x03022002, input}})
        + command(0x03021011, 3, 1, "EL3174", {{0x03022002, output}})
        + command(0x03021016, 4, 0, "CX7028 Mailbox", {{0x03021015, mailbox}})
        + command(0x031200e0, 5, 0, "CX7028", {{0x03000028, device}, {0x03008005, registry(prefix, 3, 1)}})
        + "<InitCmd><port>65535</port><iGrp>3</iGrp><iOffs>8</iOffs><netId>" + address + "2.1</netId></InitCmd>"
        + std::string(extra_command) + "</InitCmds></TcBootProject>";
}

void test_factory_configuration()
{
    constexpr auto factory =
        "<TcBootProject><Drivers>"
        "<Driver><Type>1</Type><ServiceName>TCIO</ServiceName></Driver>"
        "<Driver><Type>1</Type><ServiceName>TCIOETH</ServiceName></Driver>"
        "<Driver><Type>1</Type><ServiceName>TCRTSOBJECTS</ServiceName></Driver>"
        "<Driver><Type>1</Type><ServiceName>TCRTIME</ServiceName></Driver>"
        "<Driver><Type>1</Type><ServiceName>TCIODRIVERS</ServiceName></Driver>"
        "</Drivers><InitCmds/></TcBootProject>";
    check(is_factory_boot_configuration(factory), "Known factory configuration was not recognized");
    check(!is_factory_boot_configuration(""), "Empty configuration was identified as a factory XML");
    auto active = std::string(factory);
    active.replace(active.find("<InitCmds/>"), 11, "<InitCmds><InitCmd/></InitCmds>");
    check(!is_factory_boot_configuration(active), "Active initialization was identified as a factory XML");
    auto custom = std::string(factory);
    custom.insert(custom.find("<Drivers>"), "<System/>");
    check(!is_factory_boot_configuration(custom), "Custom system settings were identified as a factory XML");
}

void test_boot_rebinding()
{
    constexpr Prefix donor{13, 44, 156, 169}, target{91, 98, 102, 80};
    constexpr auto target_net_id = "91.98.102.80.1.1";
    const auto reference = fixture(donor);
    const auto expected = Project(fixture(target)).xml();
    check(rebind_boot_configuration(reference, target_net_id) == expected, "Wrong AMS fields were rebound");
    check(rebind_boot_configuration(expected, target_net_id) == expected, "Rebinding to the same AMS ID changed data");
    reject([&] { rebind_boot_configuration(reference, "91.98.102.256.1.1"); });
    reject([&] { rebind_boot_configuration(reference, "91.98.102.80.2.1"); });
    reject([&] { rebind_boot_configuration(fixture(donor, true), target_net_id); });
    reject([&] {
        rebind_boot_configuration(fixture(donor, false, "<InitCmd><netId>91.98.102.80.3.1</netId></InitCmd>"), target_net_id);
    });
    reject([&] {
        rebind_boot_configuration(fixture(donor, false, "<InitCmd><data>0d2c9ca90401</data></InitCmd>"), target_net_id);
    });
}
}

int main()
{
    try {
        test_factory_configuration();
        test_boot_rebinding();
        std::cout << "CX7000 factory configuration and AMS rebinding verified\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
