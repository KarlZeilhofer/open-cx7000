#include "cx7000/sketch_module.hpp"
#include "cx7000/retain.hpp"
#include <cstring>

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using cx7000::BootBytes;

void check(bool value, const char* description)
{
    if (!value) throw std::runtime_error(description);
}

void put(BootBytes& bytes, unsigned offset, unsigned value, unsigned width = 4)
{
    for (unsigned i = 0; i < width; ++i) bytes.at(offset + i) = static_cast<std::uint8_t>(value >> (8 * i));
}

unsigned get(const BootBytes& bytes, unsigned offset)
{
    unsigned value = 0;
    for (unsigned i = 0; i < 4; ++i) value |= unsigned(bytes.at(offset + i)) << (8 * i);
    return value;
}

template<class Action>
void reject(Action action, std::string_view reason)
{
    try { action(); }
    catch (const std::runtime_error& error) {
        if (std::string_view(error.what()).find(reason) != std::string_view::npos) return;
        throw std::runtime_error("Unexpected rejection: " + std::string(error.what()));
    }
    throw std::runtime_error("Expected rejection: " + std::string(reason));
}

// Minimal linked ARM ELF written from the ELF32 specification. Its code is
// invented Thumb bx-lr/nop bytes, with an absolute data pointer, one initialized
// global, one constructor pointer, and a BSS region. No compiler or firmware
// fixture is needed to check section and relocation handling.
struct Fixture {
    BootBytes bytes;
    unsigned section_table{}, symbol_table{}, strings{}, text_relocations{}, data_relocations{};

    unsigned section(unsigned index) const { return section_table + index * 40; }
    unsigned symbol(unsigned index) const { return symbol_table + index * 16; }
};

Fixture executable()
{
    Fixture f;
    f.bytes.resize(0x160, 0);
    auto& b = f.bytes;
    b[0] = 0x7f; b[1] = 'E'; b[2] = 'L'; b[3] = 'F';
    b[4] = b[5] = b[6] = 1;
    put(b, 16, 2, 2); put(b, 18, 40, 2); put(b, 20, 1);
    put(b, 24, 81); put(b, 36, 0x05000400); put(b, 40, 52, 2);
    put(b, 46, 40, 2); put(b, 48, 9, 2);
    b[0x150] = 0x70; b[0x151] = 0x47; // bx lr
    b[0x152] = 0x00; b[0x153] = 0xbf; // nop
    put(b, 0x154, 88); // absolute pointer to initialized global
    put(b, 0x158, 123); put(b, 0x15c, 81); // global value, Thumb ctor
    f.symbol_table = b.size();
    b.resize(b.size() + 9 * 16, 0);
    std::string names(1, '\0');
    const auto symbol = [&](unsigned index, const char* name, unsigned value, unsigned section, unsigned info = 0x10) {
        const auto name_offset = names.size();
        names += name; names += '\0';
        const auto at = f.symbol(index);
        put(b, at, name_offset); put(b, at + 4, value);
        put(b, at + 12, info, 1); put(b, at + 14, section, 2);
    };
    symbol(1, "global_value", 88, 3);
    symbol(2, "entry", 81, 2, 0x12);
    symbol(3, "__sketch_data_start", 88, 3);
    symbol(4, "__sketch_data_end", 96, 3);
    symbol(5, "__sketch_bss_start", 96, 4);
    symbol(6, "__sketch_bss_end", 112, 4);
    symbol(7, "__init_array_start", 92, 3);
    symbol(8, "__init_array_end", 96, 3);
    f.strings = b.size();
    b.insert(b.end(), names.begin(), names.end());
    b.resize((b.size() + 3) & ~std::size_t(3), 0);
    f.text_relocations = b.size();
    b.resize(b.size() + 8, 0);
    put(b, f.text_relocations, 84); put(b, f.text_relocations + 4, (1 << 8) | 2);
    f.data_relocations = b.size();
    b.resize(b.size() + 8, 0);
    put(b, f.data_relocations, 92); put(b, f.data_relocations + 4, (2 << 8) | 2);
    f.section_table = b.size();
    put(b, 32, f.section_table);
    b.resize(b.size() + 9 * 40, 0);
    const auto section = [&](unsigned index, unsigned type, unsigned flags, unsigned address, unsigned offset,
                             unsigned size, unsigned link = 0, unsigned target = 0, unsigned alignment = 4,
                             unsigned entry_bytes = 0) {
        const auto at = f.section(index);
        put(b, at + 4, type); put(b, at + 8, flags); put(b, at + 12, address);
        put(b, at + 16, offset); put(b, at + 20, size); put(b, at + 24, link);
        put(b, at + 28, target); put(b, at + 32, alignment); put(b, at + 36, entry_bytes);
    };
    section(1, 1, 2, 0, 0x100, 80);
    section(2, 1, 6, 80, 0x150, 8);
    section(3, 1, 3, 88, 0x158, 8);
    section(4, 8, 3, 96, 0, 16);
    section(5, 2, 0, 0, f.symbol_table, 9 * 16, 6, 0, 4, 16);
    section(6, 3, 0, 0, f.strings, names.size(), 0, 0, 1);
    section(7, 9, 0, 0, f.text_relocations, 8, 5, 2, 4, 8);
    section(8, 9, 0, 0, f.data_relocations, 8, 5, 3, 4, 8);
    return f;
}

Fixture got_executable(bool explicit_got_relocation = false)
{
    auto f = executable(); auto& b = f.bytes;
    const BootBytes old_symbols(b.begin() + f.symbol_table, b.begin() + f.symbol_table + 9 * 16);
    std::string names(b.begin() + f.strings, b.begin() + f.strings + get(b, f.section(6) + 20));
    const auto code = b.size(); b.resize(b.size() + 12);
    put(b, code, 0xbf004770); put(b, code + 4, 12); put(b, code + 8, 0);
    const auto data = b.size(); b.resize(b.size() + 8); put(b, data, 96); put(b, data + 4, 81);
    put(b, f.section(2) + 16, code); put(b, f.section(2) + 20, 12);
    put(b, f.section(3) + 12, 96); put(b, f.section(3) + 16, data);
    put(b, f.section(4) + 12, 112);
    f.symbol_table = b.size(); b.insert(b.end(), old_symbols.begin(), old_symbols.end()); b.resize(b.size() + 4 * 16);
    for (auto [index, value] : std::initializer_list<std::pair<unsigned,unsigned>>{{1,96},{3,96},{4,104},{5,112},{6,128},{7,100},{8,104}}) put(b, f.symbol(index) + 4, value);
    const auto add_symbol = [&](unsigned index, const char* name, unsigned value, unsigned binding = 0x10) {
        const auto offset = names.size(); names += name; names += '\0';
        put(b, f.symbol(index), offset); put(b, f.symbol(index) + 4, value);
        put(b, f.symbol(index) + 12, binding, 1); put(b, f.symbol(index) + 14, 3, 2);
    };
    add_symbol(9,"__sketch_got_start",96); add_symbol(10,"__sketch_got_end",100);
    add_symbol(11,"__sketch_got_origin",96); add_symbol(12,"_GLOBAL_OFFSET_TABLE_",96,1);
    f.strings = b.size(); b.insert(b.end(),names.begin(),names.end()); b.resize((b.size()+3)&~std::size_t(3));
    put(b,f.section(5)+16,f.symbol_table); put(b,f.section(5)+20,13*16);
    put(b,f.section(6)+16,f.strings); put(b,f.section(6)+20,names.size());
    f.text_relocations=b.size(); b.resize(b.size()+16);
    put(b,f.text_relocations,84); put(b,f.text_relocations+4,(12<<8)|25);
    put(b,f.text_relocations+8,88); put(b,f.text_relocations+12,(1<<8)|26);
    put(b,f.section(7)+16,f.text_relocations); put(b,f.section(7)+20,16);
    f.data_relocations=b.size(); b.resize(b.size()+(explicit_got_relocation?16:8));
    put(b,f.data_relocations,100); put(b,f.data_relocations+4,(2<<8)|2);
    if(explicit_got_relocation){put(b,f.data_relocations+8,96);put(b,f.data_relocations+12,(1<<8)|2);}
    put(b,f.section(8)+16,f.data_relocations); put(b,f.section(8)+20,explicit_got_relocation?16:8);
    return f;
}

BootBytes retain_request_elf()
{
    BootBytes bytes(52 + 3 * 40, 0);
    bytes[0] = 0x7f; bytes[1] = 'E'; bytes[2] = 'L'; bytes[3] = 'F'; bytes[4] = bytes[5] = 1;
    put(bytes, 18, 40, 2); put(bytes, 32, 52); put(bytes, 46, 40, 2); put(bytes, 48, 3, 2); put(bytes, 50, 2, 2);
    const auto data = bytes.size(); bytes.resize(data + sizeof(cx7000::SketchRetainRequest));
    constexpr auto request = cx7000::detail::make_retain_request(128, "unit-test/v1");
    std::memcpy(bytes.data() + data, &request, sizeof(request));
    const auto names = bytes.size();
    const char strings[] = "\0.cx_retain_request\0.shstrtab\0";
    bytes.insert(bytes.end(), strings, strings + sizeof(strings));
    put(bytes, 92, 1); put(bytes, 96, 1); put(bytes, 100, 2); put(bytes, 108, data); put(bytes, 112, sizeof(request));
    put(bytes, 132, 20); put(bytes, 136, 3); put(bytes, 148, names); put(bytes, 152, sizeof(strings));
    return bytes;
}

void tests()
{
    const auto got_elf = got_executable();
    const auto got_module = cx7000::build_sketch_module(got_elf.bytes, 0x12345678, 28, 28);
    const auto got_info = cx7000::inspect_sketch_module(got_module);
    check(got_info.relocations == 2 && get(got_module,84) == 12 && get(got_module,88) == 0
          && get(got_module,got_info.relocations_offset) == 96 && get(got_module,got_info.relocations_offset+4) == 96,
          "Linked GOT slot was not added to rebasing while relative literals remain unchanged");
    check(cx7000::build_sketch_module(got_executable(true).bytes,0x12345678,28,28)==got_module,
          "Explicit and linker-generated GOT relocations were not deduplicated");
    auto bad_got = got_elf; put(bad_got.bytes,bad_got.symbol(9),0);
    reject([&]{cx7000::build_sketch_module(bad_got.bytes,0x12345678,28,28);},"incomplete linked GOT");
    bad_got = got_elf; put(bad_got.bytes,get(bad_got.bytes,bad_got.section(2)+16)+8,4);
    reject([&]{cx7000::build_sketch_module(bad_got.bytes,0x12345678,28,28);},"GOT entry offset");
    put(bad_got.bytes,bad_got.symbol(10)+4,104);
    reject([&]{cx7000::build_sketch_module(bad_got.bytes,0x12345678,28,28);},"does not match its referenced");
    bad_got = got_elf; put(bad_got.bytes,bad_got.text_relocations+4,(1<<8)|25);
    reject([&]{cx7000::build_sketch_module(bad_got.bytes,0x12345678,28,28);},"unsupported GOT base");
    bad_got = got_elf; put(bad_got.bytes,bad_got.symbol(12)+14,2,2);
    reject([&]{cx7000::build_sketch_module(bad_got.bytes,0x12345678,28,28);},"unsupported GOT base");
    auto retain_elf = retain_request_elf();
    const auto retained = cx7000::inspect_sketch_retain_request(retain_elf);
    check(retained.payload_bytes == 128 && retained.identity == "unit-test/v1" && retained.owner_id,
          "Retain request size, identity or owner lost");
    auto bad_retain = retain_elf; put(bad_retain, 172 + 8, retained.owner_id ^ 1);
    reject([&] { cx7000::inspect_sketch_retain_request(bad_retain); }, "owner does not match");
    bad_retain = retain_elf; put(bad_retain, 172 + 4, 4065);
    reject([&] { cx7000::inspect_sketch_retain_request(bad_retain); }, "invalid native retain");
    bad_retain = retain_elf; put(bad_retain, 100, 0);
    reject([&] { cx7000::inspect_sketch_retain_request(bad_retain); }, "reservation is allowed");
    const auto f = executable();
    constexpr unsigned tag = 0x12345678;
    const auto module = cx7000::build_sketch_module(f.bytes, tag, 28, 28);
    const auto info = cx7000::inspect_sketch_module(module);
    check(info.image_bytes == 136 && info.entry == 80 && info.data_offset == 88 && info.data_bytes == 8,
          "ELF code/data layout was not retained");
    check(info.bss_offset == 96 && info.bss_bytes == 16 && info.data_template == 112
          && info.relocations_offset == 120 && info.relocations == 2,
          "BSS/template/relocations were not encoded correctly");
    check(info.constructors_offset == 92 && info.constructors == 1 && info.boot_tag == tag
          && info.inputs == 28 && info.outputs == 28, "Constructor or scan contract was lost");
    check(get(module, 84) == 88 && get(module, 88) == 123 && get(module, 92) == 81
          && get(module, 112) == 123 && get(module, 116) == 81, "Initialized data or its pristine copy changed");
    check(get(module, 120) == 84 && get(module, 124) == 88 && get(module, 128) == 92 && get(module, 132) == 81,
          "Absolute relocations were not retained in deterministic site order");
    check(std::all_of(module.begin() + 96, module.begin() + 112, [](auto byte) { return !byte; }), "BSS was not zero-filled");
    check(cx7000::build_sketch_module(f.bytes, tag, 28, 28) == module, "Module build is not deterministic");
    auto target1 = f;
    put(target1.bytes, target1.data_relocations + 4, (2 << 8) | 38);
    check(cx7000::build_sketch_module(target1.bytes, tag, 28, 28) == module,
          "R_ARM_TARGET1 under --target1-abs did not produce the same absolute-pointer relocation");

    auto changed = f;
    put(changed.bytes, 18, 62, 2);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "ARM ELF32");
    changed = f; changed.bytes[4] = 2;
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "ARM ELF32");
    changed = f; put(changed.bytes, 24, 80);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "entry point must use ARM Thumb");
    changed = f; put(changed.bytes, 32, UINT32_MAX);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "truncated data");
    changed = f; put(changed.bytes, changed.section(3) + 12, 84);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "overlapping ELF allocations");
    changed = f; put(changed.bytes, changed.section(2) + 8, 2);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "entry point is not executable");
    changed = f; put(changed.bytes, changed.section(1) + 20, 76);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "80-byte module header");
    changed = f; put(changed.bytes, changed.section(2) + 4, 7);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "unsupported allocated ELF section");
    changed = f; put(changed.bytes, changed.text_relocations + 4, (1 << 8) | 43);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "unsupported ARM relocation 43");
    changed = f; put(changed.bytes, changed.text_relocations, 0x1000);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "outside its target section");
    changed = f; put(changed.bytes, changed.symbol(1) + 14, 0, 2);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "unresolved import global_value");
    changed = f; put(changed.bytes, 0x15c, 80);
    reject([&] { cx7000::build_sketch_module(changed.bytes, tag, 28, 28); }, "constructor is not a relocatable Thumb function");
    reject([&] { cx7000::build_sketch_module(f.bytes, 0, 28, 28); }, "tag or I/O count");
    reject([&] { cx7000::build_sketch_module(f.bytes, tag, 33, 28); }, "tag or I/O count");

    cx7000::ProcessImageLayout layout;
    layout.input_bytes = layout.output_bytes = 64;
    for (unsigned direction = 0; direction < 2; ++direction) {
        for (unsigned bit = 0; bit < 512; ++bit) {
            layout.channel_bits.push_back(bit);
            layout.channels.push_back({bit, 1, cx7000::ProcessImageScalar::boolean, static_cast<std::uint8_t>(direction)});
        }
    }
    layout.input_count = layout.output_count = 512;
    const auto wide = cx7000::build_sketch_module(f.bytes, tag, layout);
    const auto wide_info = cx7000::inspect_sketch_module(wide);
    check(wide_info.extended && wide_info.inputs == 512 && wide_info.output_bytes == 64
          && wide_info.bss_bytes == 80, "Extended custom output shadow or channel count failed");
    const auto receiver = cx7000::build_sketch_module(f.bytes, tag, layout, cx7000::ProcessProgramMode::receiver);
    check(cx7000::inspect_sketch_module(receiver).bss_bytes == 144, "Receiver needs independent shadow and CRC candidate images");
    const auto guarded = cx7000::build_sketch_module(f.bytes, tag, layout, cx7000::ProcessProgramMode::sketch, {10, 0, 10000, 0});
    check(get(guarded, cx7000::inspect_sketch_module(guarded).extension_offset + 56) == 10, "Cooperative budget configuration missing");
    reject([&] { cx7000::build_sketch_module(f.bytes, tag, layout, cx7000::ProcessProgramMode::sketch, {10, 50, 10000, 0}); }, "runtime resources");
    reject([&] { cx7000::build_sketch_module(f.bytes, tag, layout, cx7000::ProcessProgramMode::sketch, {0, 50, 0, 0}); }, "runtime resources");
    reject([&] { cx7000::build_sketch_module(f.bytes, tag, layout, cx7000::ProcessProgramMode::sketch, {0, 0, 0, 1}); }, "CX_RETAIN_RESERVE");
    auto bad_layout = layout; bad_layout.channels[1].bit_offset = bad_layout.channel_bits[1] = 0;
    reject([&] { cx7000::build_sketch_module(f.bytes, tag, bad_layout); }, "overlapping process-image channels");
    bad_layout = layout; bad_layout.input_bytes = 65537;
    reject([&] { cx7000::build_sketch_module(f.bytes, tag, bad_layout); }, "invalid process-image layout");
    auto bad_wide = wide; put(bad_wide, wide_info.extension_offset + 40, wide_info.bss_offset - 4);
    reject([&] { cx7000::inspect_sketch_module(bad_wide); }, "output shadow");
    bad_wide = wide; put(bad_wide, wide_info.extension_offset + 72, 1);
    reject([&] { cx7000::inspect_sketch_module(bad_wide); }, "extension");

    // Weak undefined pointers with a zero linked value stay null, rather than
    // becoming pointers into the module header after rebasing.
    changed = f; put(changed.bytes, changed.symbol(1) + 14, 0, 2);
    put(changed.bytes, changed.symbol(1) + 12, 0x20, 1); put(changed.bytes, 0x154, 0);
    const auto weak = cx7000::build_sketch_module(changed.bytes, tag, 28, 28);
    check(cx7000::inspect_sketch_module(weak).relocations == 1 && get(weak, 84) == 0,
          "Weak undefined pointer did not remain null");

    auto bad_module = module;
    put(bad_module, 40, UINT32_MAX - 3);
    reject([&] { cx7000::inspect_sketch_module(bad_module); }, "out-of-bounds module regions");
    bad_module = module; put(bad_module, 120, 4);
    reject([&] { cx7000::inspect_sketch_module(bad_module); }, "absolute-pointer relocation");
    bad_module = module; put(bad_module, 128, 84);
    reject([&] { cx7000::inspect_sketch_module(bad_module); }, "absolute-pointer relocation");
    bad_module = module; bad_module[0] = 0;
    reject([&] { cx7000::inspect_sketch_module(bad_module); }, "invalid module header");
}
}

int main()
{
    try { tests(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
