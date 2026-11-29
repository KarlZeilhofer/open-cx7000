#include "cx7000/io_compiler.hpp"
#include "cx7000/boot_map.hpp"
#include "cx7000/process_image.hpp"

#include <tinyxml2.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <set>
#include <stdexcept>

namespace {
using namespace cx7000;
using namespace std::string_literals;

void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template<class Action>
void reject(Action action, std::string_view reason)
{
    try { action(); }
    catch (const std::runtime_error& error) {
        if (std::string_view(error.what()).find(reason) != std::string_view::npos) return;
        throw std::runtime_error("Unexpected compiler rejection: " + std::string(error.what()));
    }
    throw std::runtime_error("Expected I/O compiler rejection: " + std::string(reason));
}

std::string words(std::initializer_list<unsigned> values)
{
    std::string bytes;
    for (const auto value : values) {
        for (unsigned bit = 0; bit < 32; bit += 8) bytes += static_cast<char>(value >> bit);
    }
    return bytes;
}

std::string object(unsigned type, unsigned id, std::initializer_list<std::pair<unsigned, std::string>> parameters)
{
    std::string fields;
    for (const auto& [key, value] : parameters) {
        fields += words({0, key, static_cast<unsigned>(value.size())});
        fields += value;
        fields.resize((fields.size() + 3) & ~std::size_t(3), 0);
    }
    const auto data = words({type, 0, 0xf0, 0x64000000, id, 0, 2}) + std::string(148, '\0')
        + words({static_cast<unsigned>(12 + fields.size()), static_cast<unsigned>(fields.size()),
                 static_cast<unsigned>(parameters.size()), 0}) + fields;
    constexpr std::string_view digits = "0123456789abcdef";
    std::string xml = "<InitCmd><port>10</port><iGrp>3</iGrp><data>";
    for (const unsigned char byte : data) {
        xml += digits[byte >> 4];
        xml += digits[byte & 15];
    }
    return xml + "</data></InitCmd>";
}

std::string entry(unsigned index, bool output, unsigned offset, unsigned width = 1)
{
    return "<Entry><Index>" + std::to_string(index) + "</Index><SubIndex>1</SubIndex><BitLen>" + std::to_string(width) + "</BitLen>"
        "<AdsInfo><AmsAddress><AmsPort>11</AmsPort></AmsAddress><IndexGroup>42</IndexGroup>"
        "<IndexOffset>" + std::to_string((output ? 0xc1000000U : 0xc0000000U) + offset)
        + "</IndexOffset></AdsInfo></Entry>";
}

std::string project(unsigned inputs = 3, unsigned outputs = 2, bool additional_writer = false, unsigned plc_setting = 0, unsigned input_width = 1, unsigned output_width = 1)
{
    const auto app = object(0x08500001, 1, {
        {0x08500003, "Port_851\0"s}, {0x08500004, words({plc_setting})},
        {0x08500006, words({2})}, {0x0850000c, "WatchdogPLC\0"s}
    });
    const auto link = object(0x01020060, 2, {
        {0x03002030, words({1})}, {0x03002031, words({42})},
        {0x01020062, words({0, 0, 0, 7, input_width, 0, 0x80000000, 3})},
        {0x01020063, words({1, 1, output_width == 1 ? 9U : 0U, 0, output_width, 0x80000015, 0, 3})},
        {0x01028066, "MAIN.nPhysicalInputs\0MAIN.nPhysicalOutputs\0"s}
    });
    auto payload = std::string(0x28, '\0') + words({2, 123, 456, 0}) + std::string("\0\0\xe9\x03", 4);
    payload += "<ProcessData><Inputs><SyncMan><Pdo>";
    for (unsigned i = 0; i < inputs; ++i) payload += entry(0x6000 + i * 16, false, i * input_width, input_width);
    payload += "</Pdo></SyncMan></Inputs><Outputs><SyncMan><Pdo>";
    for (unsigned i = 0; i < outputs; ++i) payload += entry(0x7000 + i * 16, true, i * output_width, output_width);
    payload += "</Pdo></SyncMan></Outputs></ProcessData>";
    auto xml = "<TcBootProject Platform=\"TwinCAT OS (ARMV7-M)\"><System><Setting>1</Setting></System><InitCmds>"
        + app + link + object(0x03021010, 3, {{0x03022002, payload}});
    if (additional_writer) {
        xml += object(0x01020060, 4, {{0x03002030, words({999})}, {0x03002031, words({42})},
                                    {0x01020063, words({1, 1, 0, 0, 1, 0, 0, 3})}});
    }
    return xml + "</InitCmds></TcBootProject>";
}

Bus scan()
{
    Bus bus;
    bus.physical_count = 1;
    bus.configured = {{1, 1001, {2, 123, 456}, 0, 8, "Synthetic digital terminal"}};
    return bus;
}

std::vector<Channel> channels(unsigned inputs = 3, unsigned outputs = 2)
{
    std::vector<Channel> result;
    for (bool output : {false, true}) {
        for (unsigned i = 0; i < (output ? outputs : inputs); ++i) {
            Channel channel;
            channel.id = std::string(output ? "out." : "in.") + std::to_string(i);
            channel.type = Type::boolean;
            channel.station = 1;
            channel.output = output;
            channel.index = (output ? 0x7000 : 0x6000) + i * 16;
            channel.subindex = 1;
            channel.bit_length = 1;
            result.push_back(channel);
        }
    }
    return result;
}

void process_image_tests()
{
    std::vector<Channel> mixed;
    const auto add = [&](Type type, unsigned bits, bool output) {
        Channel channel;
        channel.type = type; channel.bit_length = bits; channel.output = output;
        mixed.push_back(channel);
    };
    add(Type::boolean, 1, false); add(Type::i16, 16, false);
    add(Type::boolean, 1, true); add(Type::u8, 8, false);
    add(Type::f64, 64, true); add(Type::i64, 64, false);
    add(Type::f32, 32, false); add(Type::boolean, 1, true);
    const auto layout = process_image_layout(mixed);
    check(layout.channel_bits == std::vector<std::uint32_t>{0, 16, 0, 32, 64, 64, 128, 128},
          "Mixed process image does not respect scalar alignment and direction");
    check(layout.input_bytes == 20 && layout.output_bytes == 17 && layout.input_count == 5 && layout.output_count == 3,
          "Mixed process image extents/counts differ");
    check(layout.channels[1].scalar == ProcessImageScalar::i16 && layout.channels[4].bit_count == 64
          && layout.channels[4].flags == 1, "Binary channel descriptor differs");
    const auto repeated = process_image_layout(mixed);
    check(layout.channel_bits == repeated.channel_bits, "Process image layout is not deterministic");
    mixed[1].bit_length = 17;
    reject([&] { process_image_layout(mixed); }, "type and PDO bit width differ");
    mixed.assign(8193, Channel{});
    for (auto& channel : mixed) { channel.type = Type::u64; channel.bit_length = 64; }
    reject([&] { process_image_layout(mixed); }, "64 KiB");
    mixed.pop_back();
    check(process_image_layout(mixed).input_bytes == process_image_capacity, "Exact-capacity process image was rejected");
    auto digital = channels(128, 96);
    const auto wide = process_image_layout(digital);
    check(wide.input_bytes == 16 && wide.output_bytes == 12 && wide.channel_bits.back() == 95,
          "Process image retained the old 32-bit limit");
    std::array<std::uint8_t, 12> image{};
    image.fill(0xa5);
    const auto before = image;
    const auto expected = std::uint64_t{0xfedcba9876543210};
    check(write_process_bits(image, 7, 64, expected), "Unaligned 64-bit write failed");
    std::uint64_t actual{};
    check(read_process_bits(image, 7, 64, actual) && actual == expected, "Unaligned 64-bit read/write differs");
    check((image[0] & 0x7f) == (before[0] & 0x7f) && (image[8] & 0x80) == (before[8] & 0x80)
          && image[9] == before[9], "Bit write changed adjacent channels");
    const auto unchanged = image;
    check(!write_process_bits(image, 95, 2, 3) && image == unchanged, "Out-of-range bit write modified the image");
    check(!read_process_bits(image, UINT32_MAX, 64, actual) && actual == 0, "Overflowing bit range was accepted");
    check(!write_process_bits(image, 0, 65, 0) && !read_process_bits(image, 0, 0, actual), "Invalid scalar bit width was accepted");
}

void synthetic_tests()
{
    const auto original = project();
    const auto bus = scan();
    const auto points = channels();
    const auto compiled = compile_io_configuration(original, bus, points);
    const auto mapping = receiver_bindings(compiled);
    check(mapping.size() == 5, "Compiler did not cover every digital channel");
    unsigned input = 0, output = 0;
    for (const auto& binding : mapping) {
        auto& position = binding.output ? output : input;
        check(binding.image_bit == position++ && binding.bit_count == 1 && binding.station == 1001,
              "Compiler generated wrong receiver positions");
    }
    check(compile_io_configuration(compiled, bus, points) == compiled, "Compilation is not deterministic");
    verify_io_configuration_replacement(original, compiled);
    verify_io_configuration_replacement(compiled, original);
    tinyxml2::XMLDocument doc;
    check(doc.Parse(compiled.c_str()) == tinyxml2::XML_SUCCESS, "Compiler did not emit XML");
    tinyxml2::XMLPrinter compact(nullptr, true);
    doc.Print(&compact);
    verify_io_configuration_replacement(compiled, compact.CStr());

    const auto large = compile_io_configuration(project(128, 96), bus, channels(128, 96), IoImageMode::extended);
    const auto large_map = receiver_bindings(large);
    check(large_map.size() == 224, "Extended compiler retained the 32-channel limit");
    for (const auto& binding : large_map) check(binding.extended && binding.image_bit < (binding.output ? 96U : 128U),
                                               "Extended binding addresses were not made relative");
    verify_io_configuration_replacement(original, compile_io_configuration(original, bus, points, IoImageMode::extended));
    check(compile_io_configuration(large, bus, channels(128, 96), IoImageMode::extended) == large,
          "Extended compilation is not deterministic");
    auto numeric = channels();
    for (auto& channel : numeric) {
        channel.type = channel.output ? Type::f32 : Type::i16;
        channel.bit_length = channel.output ? 32 : 16;
    }
    const auto numeric_reference = project(3, 2, false, 0, 16, 32);
    const auto numeric_xml = compile_io_configuration(numeric_reference, bus, numeric, IoImageMode::extended);
    const auto numeric_map = receiver_bindings(numeric_xml);
    unsigned input_bit = 0, output_bit = 0;
    for (const auto& binding : numeric_map) {
        auto& next = binding.output ? output_bit : input_bit;
        check(binding.extended && binding.image_bit == next && binding.bit_count == (binding.output ? 32U : 16U),
              "Mixed numeric PDO binding differs");
        next += binding.bit_count;
    }
    verify_io_configuration_replacement(numeric_reference, numeric_xml);
    auto changed = bus;
    changed.physical_count.reset();
    reject([&] { compile_io_configuration(original, changed, points); }, "physically confirmed");
    changed = bus;
    changed.physical_count = 2;
    reject([&] { compile_io_configuration(original, changed, points); }, "physically confirmed");
    changed = bus;
    changed.configured[0].identity.revision++;
    reject([&] { compile_io_configuration(original, changed, points); }, "identity, revision or station");
    changed = bus;
    changed.configured[0].station++;
    reject([&] { compile_io_configuration(original, changed, points); }, "identity, revision or station");
    changed = bus;
    changed.configured[0].position++;
    reject([&] { compile_io_configuration(original, changed, points); }, "identity, revision or station");
    changed = bus;
    changed.configured.clear();
    changed.physical_count = 0;
    reject([&] { compile_io_configuration(original, changed, points); }, "different native EtherCAT");
    auto invalid = points;
    invalid.pop_back();
    reject([&] { compile_io_configuration(original, bus, invalid); }, "complete native digital");
    invalid = points;
    invalid[0].type = Type::u16;
    reject([&] { compile_io_configuration(original, bus, invalid); }, "digital one-bit");
    invalid = points;
    invalid[0].index++;
    reject([&] { compile_io_configuration(original, bus, invalid); }, "does not match a native");
    invalid = points;
    invalid[0] = invalid[1];
    reject([&] { compile_io_configuration(original, bus, invalid); }, "duplicate channel");
    invalid = points;
    invalid[0].station++;
    reject([&] { compile_io_configuration(original, bus, invalid); }, "does not belong to the scanned bus");
    reject([&] { compile_io_configuration(project(33, 1), bus, channels(33, 1)); }, "at most 32");
    reject([&] { compile_io_configuration(project(3, 2, true), bus, points); }, "additional output writers");
    reject([&] { verify_io_configuration_replacement(original, project(3, 2, false, 1)); }, "unrelated native object");
    doc.RootElement()->FirstChildElement("System")->FirstChildElement("Setting")->SetText("2");
    tinyxml2::XMLPrinter metadata;
    doc.Print(&metadata);
    reject([&] { verify_io_configuration_replacement(compiled, metadata.CStr()); }, "system metadata");
}

void fixture_test(const char* reference_path, const char* catalog_path)
{
    std::ifstream input(reference_path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot open local reference fixture");
    const std::string xml(std::istreambuf_iterator<char>{input}, {});
    Bus bus;
    bus.physical_count = 4;
    bus.configured = {
        {1, 1001, {2, 0x03ec3052, 0x00120000}, 0, 8, "EL1004"},
        {2, 1002, {2, 0x07d83052, 0x00120000}, 0, 8, "EL2008"},
        {3, 1003, {2, 0x07463052, 0x00130000}, 0, 8, "EL1862"},
        {4, 1004, {2, 0x0b383052, 0x00130000}, 0, 8, "EL2872"}
    };
    const auto points = catalog_channels(bus, catalog_path);
    check(points.size() == 56, "Local reference does not expose the expected digital channels");
    const auto compiled = compile_io_configuration(xml, bus, points);
    const auto mapping = receiver_bindings(compiled);
    check(mapping.size() == 56, "Local compilation did not cover every scanned digital channel");
    std::array<std::set<unsigned>, 2> bits;
    for (const auto& binding : mapping) check(bits[binding.output].insert(binding.image_bit).second,
                                             "Local compilation has overlapping channel bits");
    check(bits[0].size() == 28 && bits[1].size() == 28, "Local compilation did not produce 28DI and 28DO");
    verify_io_configuration_replacement(xml, compiled);
    verify_io_configuration_replacement(compiled, xml);
    std::cout << "Compiled local fixture: 28 digital inputs and 28 digital outputs\n";
}
}

int main(int argc, char** argv)
{
    try {
        process_image_tests();
        synthetic_tests();
        if (argc == 3) fixture_test(argv[1], argv[2]);
        else if (argc != 1) throw std::runtime_error("Usage: io_compiler_test [CurrentConfig.xml ESI_DIRECTORY]");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
