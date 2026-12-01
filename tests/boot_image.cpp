#include "cx7000/boot_image.hpp"
#include "cx7000/boot_seed_app.hpp"
#include "cx7000/sketch_module.hpp"
#include "retain_boot_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using cx7000::BootBytes;
using cx7000::BootPair;

void require(bool result, std::string_view message)
{
    if (!result) throw std::runtime_error(std::string(message));
}

template<class Action>
void reject(Action action, std::string_view message)
{
    try {
        action();
    } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()) == message) return;
        throw std::runtime_error("Expected '" + std::string(message) + "', got '" + error.what() + "'");
    }
    throw std::runtime_error("Expected rejection: " + std::string(message));
}

void integer(BootBytes& bytes, std::uint32_t value)
{
    do {
        auto byte = static_cast<std::uint8_t>(value & 0x7f);
        value >>= 7;
        bytes.push_back(byte | (value ? 0x80 : 0));
    } while (value);
}

void little_endian(BootBytes& bytes, std::uint32_t value, unsigned width)
{
    for (unsigned i = 0; i < width; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
}

BootBytes record(unsigned tag, const BootBytes& body)
{
    BootBytes bytes;
    integer(bytes, tag);
    integer(bytes, body.size());
    bytes.insert(bytes.end(), body.begin(), body.end());
    return bytes;
}

void append(BootBytes& bytes, const BootBytes& body)
{
    bytes.insert(bytes.end(), body.begin(), body.end());
}

BootBytes crc(std::span<const std::uint8_t> bytes)
{
    std::uint32_t result = 0xffffffff;
    for (const auto byte : bytes) {
        result ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit) {
            result = (result >> 1) ^ (0xedb88320u & (0u - (result & 1u)));
        }
    }
    BootBytes bytes_crc{0xb1, 0x1a, 0x90, 0};
    little_endian(bytes_crc, result ^ 0xffffffff, 4);
    append(bytes_crc, {'P', 'o', 'r', 't', '_', '8', '5', '1', 0, 0, 0, 0, 0xb2, 0x1a, 0x84, 0, 1, 0, 0, 0});
    return bytes_crc;
}

BootPair pair(BootBytes app)
{
    auto companion = crc(app);
    return {std::move(app), std::move(companion)};
}

BootBytes application_header()
{
    return record(0x81, record(0x70, {'P', 'o', 'r', 't', '_', '8', '5', '1', 0, 0, 0, 0}));
}

void put_word(BootBytes& bytes, std::size_t offset, unsigned value)
{
    for (unsigned i = 0; i < 4; ++i) bytes[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

BootBytes module()
{
    BootBytes bytes(108, 0);
    const std::string magic = "CX7MOD01";
    std::copy(magic.begin(), magic.end(), bytes.begin());
    put_word(bytes, 8, 80);
    put_word(bytes, 12, bytes.size());
    put_word(bytes, 16, 80); // executable Thumb entry
    put_word(bytes, 20, 84); put_word(bytes, 24, 4); // initialized pointer
    put_word(bytes, 28, 96); // pristine initializer template
    put_word(bytes, 32, 88); put_word(bytes, 36, 8); // BSS
    put_word(bytes, 40, 100); put_word(bytes, 44, 1); // one ABS32 relocation
    put_word(bytes, 48, 84); put_word(bytes, 52, 1); // constructor function pointer
    put_word(bytes, 56, 123); put_word(bytes, 60, 28); put_word(bytes, 64, 28);
    bytes[80] = 0x70; bytes[81] = 0x47; // bx lr
    bytes[82] = 0x00; bytes[83] = 0xbf; // nop
    put_word(bytes, 84, 81); put_word(bytes, 96, 81);
    put_word(bytes, 100, 84); put_word(bytes, 104, 81);
    return bytes;
}

void malformed_module_tests()
{
    require(cx7000::inspect_sketch_module(cx7000::test::retained_module()).retain_bytes == 128,
            "Invented retain descriptor is invalid");
    reject([&]{cx7000::boot_requires_native_retain({});}, "Invalid native record integer");
    auto bad = module();
    bad[0] = 0;
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Unsupported sketch module header or size");
    bad = module(); put_word(bad, 8, 76);
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Unsupported sketch module header or size");
    bad = module(); put_word(bad, 12, 0);
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Unsupported sketch module header or size");
    bad = module(); put_word(bad, 16, 81);
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Unsupported sketch module layout");
    bad = module(); put_word(bad, 60, 33);
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Unsupported sketch module layout");
    bad = module(); put_word(bad, 68, 1);
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Unsupported sketch module layout");
    bad = module(); put_word(bad, 36, UINT32_MAX);
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Sketch module range exceeds its image");
    bad = module(); put_word(bad, 40, UINT32_MAX - 3);
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Unsupported sketch module layout");
    bad = module(); bad[88] = 1;
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Sketch module must contain pristine data and zero BSS");
    bad = module(); bad[96] = 0;
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Sketch module must contain pristine data and zero BSS");
    bad = module(); put_word(bad, 100, 4);
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Unsupported sketch module relocation");
    bad = module(); put_word(bad, 104, 97);
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Unsupported sketch module relocation");
    bad = BootBytes(cx7000::sketch_module_capacity + 1);
    reject([&] { cx7000::pack_boot_module({}, {}, bad); }, "Unsupported sketch module header or size");
    // A valid invented module reaches reference validation; no private boot
    // application is needed to exercise the module layout checks above.
    reject([&] { cx7000::pack_boot_module({}, {}, module()); }, "Invalid native record integer");
}

BootBytes memory(unsigned address, BootBytes code)
{
    BootBytes location;
    little_endian(location, 1, 2);
    little_endian(location, address, 4);
    BootBytes content;
    little_endian(content, code.size(), 4);
    append(content, code);
    auto block = record(0x21, location);
    append(block, record(0x22, content));
    return record(0xa0, block);
}

void malformed_tests()
{
    const auto invalid = [](const BootPair& input, std::string_view message) {
        reject([&] { cx7000::pack_boot_code(input, BootBytes(424)); }, message);
    };
    invalid({}, "Invalid native record integer");
    invalid(pair({0x80}), "Invalid native record integer");
    invalid(pair({0xff, 0xff, 0xff, 0xff, 0x7f}), "Invalid native record integer");
    invalid(pair(BootBytes(11, 0x80)), "Invalid native record integer");
    invalid(pair({0x81, 0x01, 0x7f}), "Truncated native record body");
    invalid(pair(record(0x80, {})), "Expected an ARMv7-M PLC application");
    invalid(pair(record(0x81, record(0x70, {'P'}))), "Expected Port_851 in the boot header");

    auto app = application_header();
    auto input = pair(app);
    input.crc[4] ^= 1;
    invalid(input, "Companion CRC does not match the boot application");
    input = pair(app);
    input.crc.resize(19);
    invalid(input, "Companion CRC does not match the boot application");
    input = pair(app);
    input.crc.push_back(0);
    invalid(input, "Companion CRC does not match the boot application");
    invalid(pair(app), "Truncated native application");

    app.resize(0xec);
    invalid(pair(app), "Native application has no matching memory block");
    auto table = app;
    append(table, record(0x90, {}));
    invalid(pair(table), "Unsupported memory record");
    table = app;
    append(table, record(0xa0, record(0x21, {})));
    invalid(pair(table), "Invalid native record integer");
    table = app;
    auto block = record(0x21, BootBytes(5));
    append(block, record(0x22, BootBytes(4)));
    append(table, record(0xa0, block));
    invalid(pair(table), "Unsupported native memory record format");
    table = app;
    BootBytes location;
    little_endian(location, 1, 2);
    little_endian(location, 0x1588, 4);
    block = record(0x21, location);
    append(block, record(0x22, {0}));
    append(table, record(0xa0, block));
    invalid(pair(table), "Truncated native record");
    table = app;
    block = record(0x21, location);
    append(block, record(0x22, {1, 0, 0, 0}));
    append(table, record(0xa0, block));
    invalid(pair(table), "Unsupported native memory record format");
    table = app;
    append(table, memory(0x1000, BootBytes(424)));
    append(table, record(0x85, {}));
    invalid(pair(table), "Native application has no matching memory block");

    // The parser reaches the reference fingerprint check using invented data.
    // No controller, manufacturer reference, or private firmware is needed.
    table = app;
    append(table, memory(0x1588, BootBytes(424)));
    append(table, memory(0x1730, BootBytes(176)));
    append(table, memory(0x3020, BootBytes(280)));
    append(table, record(0x85, {}));
    invalid(pair(table), "Unsupported PLC reference layout");

    // Check the independent test checksum against the standard CRC-32 vector.
    const auto known = crc(BootBytes{'1', '2', '3', '4', '5', '6', '7', '8', '9'});
    require(BootBytes(known.begin() + 4, known.begin() + 8) == BootBytes({0x26, 0x39, 0xf4, 0xcb}),
            "Invalid test CRC implementation");
}

void fixture_tests(const std::filesystem::path& base, const std::filesystem::path& candidate,
                   const std::filesystem::path& main_file)
{
    const auto original = cx7000::read_local_boot_pair(base);
    auto expected = cx7000::read_local_boot_pair(candidate);
    // Original device snapshots can use the shorter companion-file variant.
    if (expected.crc.size() == 20) expected.crc = crc(expected.app);
    const auto code = cx7000::read_local_boot_file(main_file);
    const auto packed = cx7000::pack_boot_code(original, code);
    require(packed == expected, "Packing changed the verified candidate boot pair");
    cx7000::verify_boot_replacement(original, original);
    cx7000::verify_boot_replacement(original, packed);
    cx7000::verify_boot_replacement(packed, original);
    auto short_crc = packed;
    short_crc.crc.resize(20);
    cx7000::verify_boot_replacement(original, short_crc);
    require(cx7000::pack_boot_code(short_crc, code) == packed, "20-byte CRC input was not normalized");

    for (const auto size : {0u, 3u, 423u, 425u}) {
        reject([&] { cx7000::pack_boot_code(original, BootBytes(size)); },
               "Native code must preserve the 424-byte MAIN block and its data literal");
    }
    auto wrong_literal = code;
    wrong_literal.back() ^= 1;
    reject([&] { cx7000::pack_boot_code(original, wrong_literal); },
           "Native code must preserve the 424-byte MAIN block and its data literal");
    auto changed = packed;
    changed.crc[4] ^= 1;
    reject([&] { cx7000::verify_boot_replacement(original, changed); },
           "Companion CRC does not match the boot application");
    const auto main = std::search(packed.app.begin(), packed.app.end(), code.begin(), code.end());
    require(main != packed.app.end(), "Packed MAIN code was not found in the application");
    const auto main_offset = static_cast<std::size_t>(main - packed.app.begin());
    changed = packed;
    changed.app[main_offset + code.size() - 1] ^= 1;
    changed.crc = crc(changed.app);
    reject([&] { cx7000::verify_boot_replacement(original, changed); },
           "Unsupported PLC reference layout");

    // The padded wrapper length is now parsed as part of module loading.
    // It must not permit a malformed record, even with a valid file CRC.
    changed = packed;
    changed.app[0xeb] ^= 1;
    changed.crc = crc(changed.app);
    reject([&] { cx7000::verify_boot_replacement(original, changed); },
           "Invalid native record integer");
    changed = packed;
    changed.app.push_back(0);
    changed.crc = crc(changed.app);
    reject([&] { cx7000::verify_boot_replacement(original, changed); },
           "Unsupported native download envelope");
    changed = packed;
    changed.app.pop_back();
    changed.crc = crc(changed.app);
    reject([&] { cx7000::verify_boot_replacement(original, changed); },
           "Unsupported native download envelope");

    auto extended = cx7000::pack_boot_module(original, code, module());
    require(!cx7000::boot_has_sketch_module(original), "Native I/O application was identified as a custom module");
    require(cx7000::boot_has_sketch_module(extended), "Custom module was not identified before upload");
    require(!cx7000::boot_requires_native_retain(original) && !cx7000::boot_requires_native_retain(extended),
            "Native/V1 program was falsely identified as requiring retain");
    const auto retained = cx7000::pack_boot_module(original,code,cx7000::test::retained_module());
    require(cx7000::boot_requires_native_retain(retained), "V2 retain program was not identified");
    auto no_retain = cx7000::test::retained_module();
    put_word(no_retain,244+72,0); put_word(no_retain,244+112,0); put_word(no_retain,244+52,7);
    for(unsigned at=80;at<=96;at+=4)put_word(no_retain,244+at,0);
    require(!cx7000::boot_requires_native_retain(cx7000::pack_boot_module(original,code,no_retain)),
            "Non-retain V2 program was falsely identified as requiring retain");
    const auto framed_retained = cx7000::pack_boot_module(original,code,cx7000::test::retained_module(160*1024));
    require(cx7000::boot_requires_native_retain(framed_retained), "Retain descriptor was lost across native packet fragments");
    auto invalid_retained = framed_retained; invalid_retained.crc[4]^=1;
    reject([&]{cx7000::boot_requires_native_retain(invalid_retained);}, "Companion CRC does not match the boot application");
    require(extended.app.size() > original.app.size(), "Module did not extend the native application");
    cx7000::verify_boot_replacement(original, extended);
    cx7000::verify_boot_replacement(extended, original);
    require(cx7000::pack_boot_code(extended, code) == packed, "Switching back to the I/O receiver retained a stale module");
    auto larger = module();
    // Grow BSS while retaining a data initializer and constructor relocation.
    larger.insert(larger.begin() + 96, 4096, 0);
    put_word(larger, 12, larger.size());
    put_word(larger, 28, 96 + 4096); put_word(larger, 36, 8 + 4096); put_word(larger, 40, 100 + 4096);
    const auto replacement = cx7000::pack_boot_module(extended, code, larger);
    cx7000::verify_boot_replacement(extended, replacement);
    cx7000::verify_boot_replacement(replacement, original);
    // A sizeable custom program spans several native download packets. Native
    // headers and the original receiver remain byte-identical after removal.
    auto huge = module();
    constexpr unsigned extra_bss = 160 * 1024;
    huge.insert(huge.begin() + 96, extra_bss, 0);
    put_word(huge, 12, huge.size());
    put_word(huge, 28, 96 + extra_bss); put_word(huge, 36, 8 + extra_bss);
    put_word(huge, 40, 100 + extra_bss);
    const auto framed = cx7000::pack_boot_module(replacement, code, huge);
    require(cx7000::boot_has_sketch_module(framed), "Packetized custom module was not identified before upload");
    require(framed.app.size() > 160 * 1024, "Large module did not reach packetized path");
    cx7000::verify_boot_replacement(original, framed);
    cx7000::verify_boot_replacement(framed, replacement);
    require(cx7000::pack_boot_code(framed, code) == packed, "Packetized module was not removed exactly");
    require(cx7000::pack_boot_module(framed, code, module()) == extended, "Packetized module replacement retained stale chunks");
    const auto word = [](const BootBytes& bytes, std::size_t offset) {
        return unsigned(bytes.at(offset)) | (unsigned(bytes.at(offset + 1)) << 8)
            | (unsigned(bytes.at(offset + 2)) << 16) | (unsigned(bytes.at(offset + 3)) << 24);
    };
    unsigned packet_count = 0;
    std::size_t second_packet = 0;
    for (std::size_t offset = 0x7c; offset < framed.app.size();) {
        require(word(framed.app, offset) == 0x0010cd55, "Missing native packet magic");
        require(word(framed.app, offset + 4) == 0x00050002, "Wrong native packet command");
        const auto length = word(framed.app, offset + 12);
        require(length <= 65516 && length % 4 == 0, "Native packet size/alignment invalid");
        require(word(framed.app, offset + 28) == packet_count++, "Native packet sequence invalid");
        offset += 20 + length;
        if (packet_count == 1) second_packet = offset;
        require(offset <= framed.app.size(), "Native packet runs beyond application");
    }
    require(packet_count >= 4 && word(framed.app, 0xa4) == word(original.app, 0xa4) + 1,
            "Module fragments changed the logical memory count");
    auto maximum = module();
    const auto maximum_extra = cx7000::sketch_module_capacity - maximum.size();
    maximum.insert(maximum.begin() + 96, maximum_extra, 0);
    put_word(maximum, 12, maximum.size());
    put_word(maximum, 28, 96 + maximum_extra); put_word(maximum, 36, 8 + maximum_extra);
    put_word(maximum, 40, 100 + maximum_extra);
    const auto maximum_packed = cx7000::pack_boot_module(original, code, maximum);
    cx7000::verify_boot_replacement(original, maximum_packed);
    require(cx7000::pack_boot_code(maximum_packed, code) == packed, "Full-capacity module did not roundtrip");
    changed = framed;
    changed.app[second_packet + 28]++;
    changed.crc = crc(changed.app);
    reject([&] { cx7000::verify_boot_replacement(original, changed); }, "Invalid native download packet sequence");
    changed = framed;
    changed.app[second_packet + 12] ^= 4;
    changed.crc = crc(changed.app);
    reject([&] { cx7000::verify_boot_replacement(original, changed); }, "Truncated native record body");
    changed = framed;
    changed.app.back() ^= 1;
    reject([&] { cx7000::verify_boot_replacement(original, changed); }, "Companion CRC does not match the boot application");
    changed.crc = crc(changed.app);
    reject([&] { cx7000::verify_boot_replacement(original, changed); }, "Boot replacement changes the project outside the supported MAIN block");
    changed = replacement;
    changed.app[0xa4]--;
    changed.crc = crc(changed.app);
    reject([&] { cx7000::verify_boot_replacement(original, changed); }, "Native memory record count or trailer is invalid");
    changed = replacement;
    changed.app.back() ^= 1;
    changed.crc = crc(changed.app);
    reject([&] { cx7000::verify_boot_replacement(original, changed); }, "Boot replacement changes the project outside the supported MAIN block");
}
}

namespace {
void generated_boot_tests()
{
    using namespace cx7000;
    const BootBytes glue(0xc4, 0);
    const auto without_retain = [](unsigned extra_bss) {
        const auto extension = 244 + extra_bss;
        auto module = test::retained_module(extra_bss);
        put_word(module, extension + 72, 0);
        put_word(module, extension + 112, 0);
        put_word(module, extension + 52, 7);
        for (unsigned at = 80; at <= 96; at += 4) put_word(module, extension + at, 0);
        return module;
    };
    const auto receiver = without_retain(160 * 1024);
    const auto seeded = build_seed_application(glue, receiver);
    require(seeded.app.size() > 160 * 1024, "Generated application did not exercise native packet splitting");
    require(seeded.crc == crc(seeded.app), "Generated application CRC differs");
    require(boot_is_seed_application(seeded) && boot_has_sketch_module(seeded), "Generated boot identity or module missing");
    require(!boot_requires_native_retain(seeded), "Generated boot falsely requests retain");
    require(build_seed_application(glue, receiver) == seeded, "Generated boot is not deterministic");
    const auto smaller = build_seed_application(glue, without_retain(0));
    verify_boot_replacement(seeded, smaller);
    verify_boot_replacement(smaller, seeded);
    auto other_glue = glue;
    other_glue[0] = 1;
    const auto mismatched = build_seed_application(other_glue, receiver);
    reject([&] { verify_boot_replacement(seeded, mismatched); }, "Boot replacement changes the generated PLC runtime");
    auto damaged = seeded;
    damaged.crc[4] ^= 1;
    reject([&] { (void)boot_has_sketch_module(damaged); }, "Companion CRC does not match the boot application");
    auto short_code_area = seeded;
    put_word(short_code_area.app, 0xd4, sketch_module_address);
    short_code_area.crc = crc(short_code_area.app);
    reject([&] { (void)boot_has_sketch_module(short_code_area); }, "Native memory block exceeds its reserved area");
    reject([&] { (void)build_seed_application({}, receiver); }, "Invalid seed PLC glue layout");
    reject([&] { (void)build_seed_application(glue, test::retained_module()); },
           "Native retain is unavailable in generated PLC applications");
}
}

int main(int argc, char** argv)
{
    try {
        if (argc != 1 && argc != 4) throw std::runtime_error("Usage: boot_image_test [BASE_DIR CANDIDATE_DIR MAIN.bin]");
        malformed_tests();
        malformed_module_tests();
        generated_boot_tests();
        if (argc == 4) fixture_tests(argv[1], argv[2], argv[3]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
