#include "cx7000/native_profile.hpp"
#include "cx7000/process_image.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {
using namespace cx7000;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::string description(std::string_view type, unsigned bits)
{
    return "<EtherCATInfo><Vendor><Id>2</Id></Vendor><Descriptions><Devices><Device Physics=\"KK\">"
        "<Type ProductCode=\"123\" RevisionNo=\"456\">ScalarFixture</Type><Fmmu>Inputs</Fmmu>"
        "<Sm StartAddress=\"#x1000\" DefaultSize=\"" + std::to_string((bits + 7) / 8)
        + "\" ControlByte=\"#x20\">Inputs</Sm><TxPdo Sm=\"0\" Fixed=\"1\"><Index>#x1a00</Index>"
        "<Entry><Index>#x6000</Index><SubIndex>1</SubIndex><BitLen>" + std::to_string(bits)
        + "</BitLen><DataType>" + std::string(type) + "</DataType></Entry></TxPdo>"
        "</Device></Devices></Descriptions></EtherCATInfo>";
}
void compare(const std::filesystem::path& directory, std::string_view type, unsigned bits, bool accepted)
{
    std::ofstream(directory / "fixture.xml") << description(type, bits);
    Bus bus; bus.configured.push_back({1, 1001, {2, 123, 456}, 0, 8, {}});
    std::vector<Channel> ordinary, selected;
    bool ordinary_ok = false, selected_ok = false;
    try { ordinary = catalog_channels(bus, directory); (void)process_image_layout(ordinary); ordinary_ok = true; }
    catch (const std::runtime_error&) {}
    bus.configured[0].pdo_assignment[0] = {0x1a00};
    try { selected = catalog_channels(bus, directory); (void)process_image_layout(selected); selected_ok = true; }
    catch (const std::runtime_error&) {}
    require(ordinary_ok == accepted && selected_ok == accepted, "Default and selected PDO scalar validation disagree");
    if (accepted) {
        require(ordinary.size() == selected.size() && ordinary.back().type == selected.back().type
            && ordinary.back().bit_length == selected.back().bit_length, "Default and selected PDO types differ");
    }
}
}
int main()
{
    std::string pattern = "/tmp/cx7000-esi-test-XXXXXX";
    if (!::mkdtemp(pattern.data())) return 1;
    try {
        compare(pattern, "BOOL", 1, true); compare(pattern, "BOOL", 2, false);
        compare(pattern, "SINT", 4, true); compare(pattern, "INT", 12, true);
        compare(pattern, "USINT", 16, false); compare(pattern, "SINT", 16, false);
        compare(pattern, "BIT3", 3, true); compare(pattern, "REAL", 32, true);
        compare(pattern, "REAL", 16, false); compare(pattern, "UnknownAlias", 16, false);
        std::filesystem::remove_all(pattern);
    } catch (const std::exception& error) {
        std::filesystem::remove_all(pattern); std::cerr << error.what() << '\n'; return 1;
    }
}
