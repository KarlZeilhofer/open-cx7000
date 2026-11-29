#include "cx7000/sketch_module.hpp"
#include "cx7000/sketch_runtime.hpp"
#include "cx7000/native_services.hpp"
#include "cx7000/retain.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

namespace cx7000 {
namespace {
using Span = std::span<const std::uint8_t>;
constexpr std::array<std::uint8_t, 8> magic{'C','X','7','M','O','D','0','1'};

[[noreturn]] void invalid(const std::string& reason) { throw std::runtime_error("Sketch module: " + reason); }

Span part(Span bytes, std::uint64_t offset, std::uint64_t count)
{
    if (offset > bytes.size() || count > bytes.size() - offset) invalid("truncated data");
    return bytes.subspan(offset, count);
}

std::uint32_t number(Span bytes, std::uint64_t offset, unsigned width = 4)
{
    std::uint32_t result = 0;
    unsigned shift = 0;
    for (auto byte : part(bytes, offset, width)) { result |= std::uint32_t(byte) << shift; shift += 8; }
    return result;
}

void put(BootBytes& bytes, unsigned offset, std::uint32_t value)
{
    part(bytes, offset, 4);
    for (unsigned i = 0; i < 4; ++i) bytes[offset + i] = std::uint8_t(value >> (8 * i));
}

std::uint32_t align(std::uint32_t value, std::uint32_t alignment)
{
    const auto result = (std::uint64_t(value) + alignment - 1) & ~std::uint64_t(alignment - 1);
    if (result > sketch_max_module_bytes) invalid("code and data exceed the reserved module memory");
    return static_cast<std::uint32_t>(result);
}

struct Section {
    std::uint32_t type, flags, address, offset, size, link, info, alignment, entry_bytes;
    bool allocated() const { return flags & 2; }
    bool executable() const { return flags & 4; }
};

struct Symbol { std::string name; std::uint32_t value; unsigned section, binding; };

std::string string_at(Span strings, std::uint32_t offset)
{
    if (offset >= strings.size()) invalid("invalid ELF string offset");
    const auto start = strings.begin() + offset;
    const auto end = std::find(start, strings.end(), 0);
    if (end == strings.end()) invalid("unterminated ELF string");
    return {start, end};
}
}

SketchRetainRequestInfo inspect_sketch_retain_request(Span elf)
{
    if (elf.size() < 52 || number(elf, 0) != 0x464c457f || elf[4] != 1 || elf[5] != 1
        || number(elf, 18, 2) != 40 || number(elf, 46, 2) != 40) invalid("expected ARM ELF32 retain request");
    const auto table = number(elf, 32), count = number(elf, 48, 2), names_index = number(elf, 50, 2);
    part(elf, table, std::uint64_t(count) * 40);
    if (!names_index) return {};
    if (names_index >= count) invalid("invalid ELF section names");
    const auto names_at = table + std::uint64_t(names_index) * 40;
    const auto names = part(elf, number(elf, names_at + 16), number(elf, names_at + 20));
    SketchRetainRequestInfo request;
    for (unsigned i = 0; i < count; ++i) {
        const auto section = table + std::uint64_t(i) * 40;
        const auto name = number(elf, section);
        if (name >= names.size()) invalid("invalid ELF section name");
        const auto end = std::find(names.begin() + name, names.end(), 0);
        if (end == names.end()) invalid("unterminated ELF section name");
        if (std::string_view(reinterpret_cast<const char*>(names.data() + name), end - names.begin() - name) != ".cx_retain_request") continue;
        const auto bytes = number(elf, section + 20);
        if (!bytes) continue;
        if (request.payload_bytes || bytes != sizeof(SketchRetainRequest) || number(elf, section + 4) != 1 || !(number(elf, section + 8) & 2)) invalid("one native retain reservation is allowed per program");
        const auto data = part(elf, number(elf, section + 16), bytes);
        const auto identity = data.subspan(16, 64);
        const auto text_end = std::find(identity.begin(), identity.end(), 0);
        if (number(data, 0) != retain_request_magic || !number(data, 4) || number(data, 4) > retain_max_payload
            || !number(data, 8) || number(data, 12) || text_end == identity.begin() || text_end == identity.end()) invalid("invalid native retain reservation");
        std::uint32_t owner = 2166136261U;
        for (auto it = identity.begin(); it != text_end; ++it) {
            if (*it < 0x20 || *it == 0x7f) invalid("invalid native retain identity");
            owner = (owner ^ *it) * 16777619U;
        }
        if (owner != number(data, 8)) invalid("native retain owner does not match identity");
        request = {number(data, 4), owner, std::string(identity.begin(), text_end)};
    }
    return request;
}

SketchModuleInfo inspect_sketch_module(Span module)
{
    if (module.size() < sketch_header_bytes || module.size() > sketch_max_module_bytes
        || !std::equal(magic.begin(), magic.end(), module.begin()) || number(module, 8) != sketch_header_bytes
        || number(module, 12) != module.size()) {
        invalid("invalid module header");
    }
    SketchModuleInfo info{number(module, 12), number(module, 16), number(module, 20), number(module, 24),
        number(module, 28), number(module, 32), number(module, 36), number(module, 40), number(module, 44),
        number(module, 48), number(module, 52), number(module, 56), number(module, 60), number(module, 64)};
    info.extended = number(module, 76) == process_wire_version;
    if ((!info.extended && (info.inputs > 32 || info.outputs > 32 || number(module, 68) || number(module, 72) || number(module, 76)))
        || !info.boot_tag || info.entry < sketch_header_bytes
        || (info.entry & 1) || (info.data_offset & 3) || (info.bss_offset & 3)
        || (info.data_template & 3) || (info.relocations_offset & 3) || (info.constructors_offset & 3)) {
        invalid("invalid entry, alignment, tag or I/O count");
    }
    const auto data_end = std::uint64_t(info.data_offset) + info.data_bytes;
    const auto bss_end = std::uint64_t(info.bss_offset) + info.bss_bytes;
    const auto template_end = std::uint64_t(info.data_template) + info.data_bytes;
    const auto constructors_end = std::uint64_t(info.constructors_offset) + std::uint64_t(info.constructors) * 4;
    const auto relocations_end = std::uint64_t(info.relocations_offset) + std::uint64_t(info.relocations) * 8;
    const auto image_end = info.extended ? number(module, 68) : module.size();
    if (info.entry + 2ULL > info.data_offset || data_end > info.bss_offset || bss_end > info.data_template
        || template_end > info.relocations_offset || relocations_end != image_end
        || info.constructors_offset < info.data_offset || constructors_end > data_end) {
        invalid("overlapping or out-of-bounds module regions");
    }
    part(module, info.data_offset, info.data_bytes);
    part(module, info.bss_offset, info.bss_bytes);
    part(module, info.data_template, info.data_bytes);
    if (!std::equal(module.begin() + info.data_offset, module.begin() + data_end, module.begin() + info.data_template)
        || std::any_of(module.begin() + info.bss_offset, module.begin() + bss_end, [](auto byte) { return byte != 0; })) {
        invalid("module must contain pristine data and zero BSS");
    }
    std::set<std::uint32_t> sites;
    for (unsigned i = 0; i < info.relocations; ++i) {
        const auto offset = info.relocations_offset + std::uint64_t(i) * 8;
        const auto site = number(module, offset), original = number(module, offset + 4);
        if (site < sketch_header_bytes || (site & 3) || site + 4ULL > data_end
            || (original & ~1U) > bss_end || !sites.insert(site).second) {
            invalid("invalid absolute-pointer relocation");
        }
        if (number(module, site) != original) invalid("relocation does not match the linked image");
    }
    for (unsigned i = 0; i < info.constructors; ++i) {
        const auto site = info.constructors_offset + i * 4;
        const auto value = number(module, site);
        if (!(value & 1U) || (value & ~1U) < sketch_header_bytes || (value & ~1U) >= info.data_offset
            || !sites.contains(site)) invalid("constructor is not a relocatable Thumb function");
    }
    if (info.extended) {
        info.extension_offset = number(module, 68);
        const auto extent = number(module, 72), offset = info.extension_offset;
        if ((offset & 3) || extent != sizeof(SketchModuleExtension) || std::uint64_t(offset) + extent != module.size()
            || number(module, offset) != sketch_extension_magic || number(module, offset + 4) != process_wire_version
            || number(module, offset + 8) != sizeof(SketchModuleExtension)
            || number(module, offset + 12) > 1 || number(module, offset + 16) != process_image_input_address
            || number(module, offset + 24) != process_image_output_address
            || number(module, offset + 32) != process_image_control_address
            || number(module, offset + 36) != process_mailbox_address || number(module, offset + 60)
            || number(module, offset + 56) > 60000 || number(module, offset + 76)
            || number(module, offset + 100) != process_retain_snapshot_address
            || number(module, offset + 104) != process_retain_metadata_address
            || number(module, offset + 108) || number(module, offset + 116) || number(module, offset + 120) || number(module, offset + 124)
            || (number(module, offset + 64) && (!sketch_native_watchdog_available || !native_watchdog_ticks(number(module, offset + 64), number(module, offset + 68))))) {
            invalid("invalid process-image extension");
        }
        info.mode = static_cast<ProcessProgramMode>(number(module, offset + 12));
        info.input_bytes = number(module, offset + 20); info.output_bytes = number(module, offset + 28);
        info.output_shadow = number(module, offset + 40);
        info.exports_offset = number(module, offset + 44); info.exports = number(module, offset + 48);
        const auto shadow_bytes = std::uint64_t(info.output_bytes) * (info.mode == ProcessProgramMode::receiver ? 2 : 1);
        if (info.input_bytes > process_image_capacity || info.output_bytes > process_image_capacity
            || info.inputs > std::uint64_t(info.input_bytes) * 8 || info.outputs > std::uint64_t(info.output_bytes) * 8
            || info.output_shadow < info.bss_offset || std::uint64_t(info.output_shadow) + shadow_bytes > bss_end
            || info.exports > process_variable_capacity || (info.exports && (info.exports_offset < info.data_offset
                || (info.exports_offset & 3) || std::uint64_t(info.exports_offset) + info.exports * 16 > data_end))) {
            invalid("out-of-bounds process image, output shadow or exports");
        }
        info.retain_bytes = number(module, offset + 72); info.retain_request = number(module, offset + 112);
        info.retain = {number(module, offset + 80), number(module, offset + 84), number(module, offset + 88),
                       number(module, offset + 92), number(module, offset + 96)};
        if (info.retain_bytes) {
            if (info.retain_bytes > retain_max_payload || (info.retain.object_id & 0xffff0000U) != 0x03010000U
                || info.retain.offset % 32 || info.retain.bytes < 128 || info.retain.bytes % 64 || info.retain.offset > 8192
                || info.retain.bytes > 8192 - info.retain.offset || info.retain_bytes > info.retain.bytes / 2 - 32
                || !info.retain.owner_id || (info.retain_request & 3) || info.retain_request < info.data_offset
                || std::uint64_t(info.retain_request) + sizeof(SketchRetainRequest) > data_end
                || number(module, info.retain_request) != retain_request_magic
                || number(module, info.retain_request + 4) != info.retain_bytes
                || number(module, info.retain_request + 8) != info.retain.owner_id || number(module, info.retain_request + 12)) invalid("invalid native retain extension");
            const auto identity = part(module, info.retain_request + 16, 64);
            const auto end = std::find(identity.begin(), identity.end(), 0);
            std::uint32_t owner = 2166136261U;
            if (end == identity.begin() || end == identity.end()) invalid("invalid native retain identity");
            for (auto it = identity.begin(); it != end; ++it) {
                if (*it < 0x20 || *it == 0x7f) invalid("invalid native retain identity");
                owner = (owner ^ *it) * 16777619U;
            }
            if (owner != info.retain.owner_id) invalid("native retain owner does not match identity");
        } else if (info.retain.object_id || info.retain.offset || info.retain.bytes || info.retain.owner_id
                   || info.retain.snapshot_crc || info.retain_request) invalid("unexpected native retain configuration");
        std::set<std::string> names;
        for (unsigned i = 0; i < info.exports; ++i) {
            const auto at = info.exports_offset + i * 16;
            const auto name = number(module, at), address = number(module, at + 4);
            const auto scalar = number(module, at + 8), flags = number(module, at + 12);
            const unsigned width = scalar <= 2 ? 1 : scalar <= 4 ? 2 : scalar <= 6 || scalar == 9 ? 4 : 8;
            if (scalar > 10 || flags & ~process_variable_readonly || !sites.contains(at) || !sites.contains(at + 4)
                || name < sketch_header_bytes || name >= data_end || address < sketch_header_bytes
                || std::uint64_t(address) + width > bss_end
                || (!(flags & process_variable_readonly) && address < info.data_offset)) {
                invalid("invalid exported variable descriptor");
            }
            const auto text = part(module, name, std::min<std::uint64_t>(40, data_end - name));
            const auto end = std::find(text.begin(), text.end(), 0);
            if (end == text.begin() || end == text.end()
                || std::any_of(text.begin(), end, [](auto byte) { return byte < 0x20 || byte == 0x7f; })
                || !names.emplace(text.begin(), end).second) invalid("invalid or duplicate exported variable name");
        }
    }
    return info;
}

static BootBytes build_module(Span elf, std::uint32_t tag, unsigned inputs, unsigned outputs,
                              const ProcessImageLayout* layout, ProcessProgramMode mode, ProcessRuntimeOptions options)
{
    if (elf.size() < 52 || number(elf, 0) != 0x464c457f || elf[4] != 1 || elf[5] != 1 || elf[6] != 1
        || number(elf, 16, 2) != 2 || number(elf, 18, 2) != 40 || number(elf, 20) != 1
        || number(elf, 40, 2) != 52 || number(elf, 46, 2) != 40) {
        invalid("expected a linked little-endian ARM ELF32 executable");
    }
    const auto table = number(elf, 32), count = number(elf, 48, 2);
    if (!count) invalid("ELF has no section table");
    part(elf, table, std::uint64_t(count) * 40);
    std::vector<Section> sections;
    std::map<std::uint32_t, std::uint32_t> regions;
    std::uint32_t memory_bytes = 0;
    for (unsigned i = 0; i < count; ++i) {
        const auto at = table + std::uint64_t(i) * 40;
        Section section{number(elf, at + 4), number(elf, at + 8), number(elf, at + 12), number(elf, at + 16),
            number(elf, at + 20), number(elf, at + 24), number(elf, at + 28), number(elf, at + 32), number(elf, at + 36)};
        if (section.allocated() && section.size) {
            const auto end = std::uint64_t(section.address) + section.size;
            if (end > sketch_max_module_bytes || section.alignment > 8 || (section.alignment &&
                ((section.alignment & (section.alignment - 1)) || section.address % section.alignment))) {
                invalid("ELF allocation exceeds module bounds or supported alignment");
            }
            for (const auto& [start, size] : regions) {
                if (start < end && section.address < std::uint64_t(start) + size) invalid("overlapping ELF allocations");
            }
            regions.emplace(section.address, section.size);
            memory_bytes = std::max(memory_bytes, static_cast<std::uint32_t>(end));
            if (section.type != 8 && section.type != 1 && section.type != 14 && section.type != 15) {
                invalid("unsupported allocated ELF section");
            }
            if (section.type != 8) part(elf, section.offset, section.size);
        }
        sections.push_back(section);
    }
    memory_bytes = align(memory_bytes, 8);
    BootBytes module(memory_bytes, 0);
    for (const auto& section : sections) {
        if (section.allocated() && section.size && section.type != 8) {
            const auto bytes = part(elf, section.offset, section.size);
            std::copy(bytes.begin(), bytes.end(), module.begin() + section.address);
        }
    }
    if (module.size() < sketch_header_bytes || !regions.contains(0) || regions.at(0) != sketch_header_bytes) {
        invalid("missing 80-byte module header reservation");
    }
    std::map<std::string, std::uint32_t> named;
    std::map<unsigned, std::vector<Symbol>> symbol_tables;
    for (unsigned i = 0; i < count; ++i) {
        const auto& section = sections[i];
        if (section.type != 2) continue;
        if (section.entry_bytes != 16 || section.size % 16 || section.link >= count || sections[section.link].type != 3) {
            invalid("invalid ELF symbol table");
        }
        const auto strings = part(elf, sections[section.link].offset, sections[section.link].size);
        auto& symbols = symbol_tables[i];
        for (std::uint64_t at = section.offset; at < std::uint64_t(section.offset) + section.size; at += 16) {
            Symbol symbol{string_at(strings, number(elf, at)), number(elf, at + 4), number(elf, at + 14, 2), number(elf, at + 12, 1) >> 4};
            if (symbol.section && symbol.binding && !symbol.name.empty()) {
                if (const auto old = named.find(symbol.name); old != named.end() && old->second != symbol.value) {
                    invalid("ambiguous linker symbol " + symbol.name);
                }
                named[symbol.name] = symbol.value;
            }
            symbols.push_back(std::move(symbol));
        }
    }
    const auto symbol = [&](const char* name) {
        const auto found = named.find(name);
        if (found == named.end()) invalid("missing linker boundary " + std::string(name));
        return found->second;
    };
    const auto data = symbol("__sketch_data_start"), data_end = symbol("__sketch_data_end");
    const auto bss = symbol("__sketch_bss_start"), bss_end = symbol("__sketch_bss_end");
    const auto constructors = symbol("__init_array_start"), constructors_end = symbol("__init_array_end");
    if (data_end < data || bss_end < bss || constructors_end < constructors || (constructors_end - constructors) % 4
        || data_end > bss || bss_end > memory_bytes) invalid("invalid linker memory boundaries");
    const auto entry = number(elf, 24) & ~1U;
    if (!(number(elf, 24) & 1U)) invalid("entry point must use ARM Thumb instructions");
    if (!std::any_of(sections.begin(), sections.end(), [&](const Section& section) {
        return section.allocated() && section.executable() && entry >= section.address && entry + 2ULL <= std::uint64_t(section.address) + section.size;
    })) invalid("entry point is not executable module code");
    const auto got_first = named.find("__sketch_got_start"), got_last = named.find("__sketch_got_end"), got_base = named.find("__sketch_got_origin");
    if ((got_first == named.end()) != (got_last == named.end()) || (got_first == named.end()) != (got_base == named.end())) invalid("incomplete linked GOT boundaries");
    const bool has_got = got_first != named.end();
    const auto got_start = has_got ? got_first->second : 0, got_end = has_got ? got_last->second : 0;
    const auto got_origin = has_got ? got_base->second : 0;
    if (has_got && ((got_start & 3) || (got_end & 3) || (got_origin & 3) || got_origin < data || got_origin > got_start || got_end < got_start || got_end > data_end)) {
        invalid("linked GOT lies outside initialized data");
    }
    std::map<std::uint32_t, std::uint32_t> relocations;
    std::set<std::uint32_t> explicit_absolute_sites;
    for (const auto& relocation : sections) {
        if (relocation.type != 9 && relocation.type != 4) continue;
        if (relocation.info >= count) invalid("invalid relocation target section");
        const auto& target = sections[relocation.info];
        if (!target.allocated()) continue;
        const auto table_it = symbol_tables.find(relocation.link);
        if (relocation.type != 9 || relocation.entry_bytes != 8 || relocation.size % 8 || table_it == symbol_tables.end()) {
            invalid("unsupported ELF relocation table");
        }
        part(elf, relocation.offset, relocation.size);
        for (std::uint64_t at = relocation.offset; at < std::uint64_t(relocation.offset) + relocation.size; at += 8) {
            const auto site = number(elf, at), encoded = number(elf, at + 4), type = encoded & 255, index = encoded >> 8;
            if (index >= table_it->second.size() || site < target.address || site + 4ULL > std::uint64_t(target.address) + target.size) {
                invalid("relocation outside its target section");
            }
            const auto& referenced = table_it->second[index];
            if (type == 0 || type == 40) continue; // NONE / V4BX: no absolute data pointer.
            if (!referenced.section) {
                if ((type == 2 || type == 38) && referenced.binding == 2 && number(module, site) == 0) continue;
                invalid("unresolved import " + referenced.name);
            }
            if (referenced.section >= count || !sections[referenced.section].allocated()) {
                invalid("relocation refers outside the module: " + referenced.name);
            }
            if (type == 2 || type == 38) { // ABS32 / TARGET1 with --target1-abs.
                if (site & 3 || !explicit_absolute_sites.insert(site).second) invalid("unaligned or duplicate absolute relocation");
                const auto original = number(module, site);
                const auto [found, inserted] = relocations.emplace(site, original);
                if (!inserted && found->second != original) invalid("conflicting absolute relocation");
            } else if (type == 25 || type == 26) {
                // AAELF32 proxy-generating relocations keep relative literals
                // unchanged, but the linker's generated GOT entries need rebase.
                // https://github.com/ARM-software/abi-aa/blob/main/aaelf32/aaelf32.rst
                if (!has_got || got_start == got_end) invalid("linked GOT boundaries required; recompile with the current module linker");
                if (site & 3) invalid("unaligned GOT relocation");
                if (type == 25) { // BASE_PREL: the linked PC-relative origin is invariant.
                    if (referenced.name != "_GLOBAL_OFFSET_TABLE_" || referenced.value < got_start || referenced.value >= got_end
                        || sections[referenced.section].address != got_origin)
                        invalid("unsupported GOT base relocation target");
                } else { // GOT_BREL: support the compiler's unmodified symbol entries.
                    const auto entry = std::int64_t(got_origin) + std::int32_t(number(module, site));
                    if (entry < got_start || (entry & 3) || entry + 4 > got_end) invalid("GOT entry offset outside the linked table");
                    const auto original = number(module, entry);
                    if (original != referenced.value) invalid("GOT entry does not match its referenced module symbol");
                    const auto [found, inserted] = relocations.emplace(static_cast<std::uint32_t>(entry), original);
                    if (!inserted && found->second != original) invalid("conflicting GOT entry relocation");
                }
            } else if (type != 3 && type != 10 && type != 28 && type != 29 && type != 30 && type != 51) {
                invalid("unsupported ARM relocation " + std::to_string(type) + " for " + referenced.name);
            }
        }
    }
    const auto initial = part(module, data, data_end - data);
    const BootBytes pristine(initial.begin(), initial.end());
    const auto shadow = static_cast<std::uint32_t>(module.size());
    if (layout) {
        const auto bytes = std::uint64_t(shadow) + std::uint64_t(layout->output_bytes)
            * (mode == ProcessProgramMode::receiver ? 2 : 1);
        if (bytes > sketch_max_module_bytes) invalid("process output shadow exceeds module memory");
        module.resize(align(bytes, 8), 0);
    }
    const auto runtime_bss_end = static_cast<std::uint32_t>(module.size());
    const auto data_template = static_cast<std::uint32_t>(module.size());
    module.insert(module.end(), pristine.begin(), pristine.end());
    module.resize(align(module.size(), 4), 0);
    const auto relocation_offset = static_cast<std::uint32_t>(module.size());
    if (std::uint64_t(module.size()) + relocations.size() * 8 > sketch_max_module_bytes) invalid("relocations exceed module memory");
    for (const auto& [site, original] : relocations) {
        const auto offset = module.size();
        module.resize(offset + 8);
        put(module, offset, site); put(module, offset + 4, original);
    }
    const auto extension_offset = static_cast<std::uint32_t>(module.size());
    std::uint32_t exports = 0, export_count = 0, retain_request_offset = 0;
    if (layout) {
        if (options.retain_bytes) {
            const auto start = named.find("__sketch_retain_start"), end = named.find("__sketch_retain_end");
            if (start == named.end() || end == named.end() || end->second - start->second != sizeof(SketchRetainRequest)) invalid("missing native retain request boundaries");
            retain_request_offset = start->second;
        }
        const auto start = named.find("__sketch_exports_start"), end = named.find("__sketch_exports_end");
        if ((start == named.end()) != (end == named.end())) invalid("missing export table boundary");
        if (start != named.end()) {
            exports = start->second;
            if (end->second < exports || (end->second - exports) % 16) invalid("invalid export table extent");
            export_count = (end->second - exports) / 16;
        }
        if (std::uint64_t(module.size()) + sizeof(SketchModuleExtension) > sketch_max_module_bytes) invalid("process extension exceeds module memory");
        const std::array<std::uint32_t, 32> extension{sketch_extension_magic, process_wire_version, sizeof(SketchModuleExtension),
            static_cast<std::uint32_t>(mode), process_image_input_address, layout->input_bytes,
            process_image_output_address, layout->output_bytes, process_image_control_address, process_mailbox_address,
            shadow, exports, export_count, process_feature_exports | process_feature_log | process_feature_commands
                | (sketch_native_watchdog_available && options.native_tick_100ns ? process_feature_native_watchdog : 0U)
                | (options.retain_bytes ? process_feature_native_retain : 0U), options.budget_ms, 0,
            options.hard_watchdog_ms, options.native_tick_100ns, options.retain_bytes, 0,
            options.retain.object_id, options.retain.offset, options.retain.bytes, options.retain.owner_id, options.retain.snapshot_crc,
            process_retain_snapshot_address, process_retain_metadata_address, 0, retain_request_offset, 0, 0, 0};
        module.resize(module.size() + sizeof(SketchModuleExtension));
        for (unsigned i = 0; i < extension.size(); ++i) put(module, extension_offset + i * 4, extension[i]);
    }
    std::copy(magic.begin(), magic.end(), module.begin());
    const std::array<std::uint32_t, 18> fields{sketch_header_bytes, static_cast<std::uint32_t>(module.size()), entry,
        data, data_end - data, data_template, bss, runtime_bss_end - bss, relocation_offset, static_cast<std::uint32_t>(relocations.size()),
        constructors, (constructors_end - constructors) / 4, tag, inputs, outputs,
        layout ? extension_offset : 0, layout ? static_cast<std::uint32_t>(sizeof(SketchModuleExtension)) : 0, layout ? process_wire_version : 0};
    for (unsigned i = 0; i < fields.size(); ++i) put(module, 8 + i * 4, fields[i]);
    inspect_sketch_module(module);
    return module;
}

BootBytes build_sketch_module(Span elf, std::uint32_t tag, unsigned inputs, unsigned outputs)
{
    if (inspect_sketch_retain_request(elf).payload_bytes) invalid("native retain requires an extended process-image program");
    return build_module(elf, tag, inputs, outputs, nullptr, ProcessProgramMode::sketch, {});
}

BootBytes build_sketch_module(Span elf, std::uint32_t tag, const ProcessImageLayout& layout, ProcessProgramMode mode, ProcessRuntimeOptions options)
{
    const auto request = inspect_sketch_retain_request(elf);
    if (request.payload_bytes) {
        if (mode != ProcessProgramMode::sketch) invalid("native retain requires a custom program");
        if ((options.retain_bytes && options.retain_bytes != request.payload_bytes)
            || (options.retain.owner_id && options.retain.owner_id != request.owner_id)) invalid("native retain request and options disagree");
        options.retain_bytes = request.payload_bytes; options.retain.owner_id = request.owner_id;
        if (!options.retain.bytes) options.retain.bytes = ((request.payload_bytes + 32 + 31) / 32) * 64;
        if ((options.retain.object_id & 0xffff0000U) != 0x03010000U) invalid("native retain request requires a configured NOV device");
    } else if (options.retain_bytes || options.retain.object_id || options.retain.offset || options.retain.bytes
               || options.retain.owner_id || options.retain.snapshot_crc) invalid("native retain storage requires CX_RETAIN_RESERVE");
    if (options.budget_ms > 60000 || (options.hard_watchdog_ms && (!sketch_native_watchdog_available || !native_watchdog_ticks(options.hard_watchdog_ms, options.native_tick_100ns)))) invalid("invalid or unavailable native runtime resources");
    if (layout.input_bytes > process_image_capacity || layout.output_bytes > process_image_capacity
        || layout.input_count + std::uint64_t(layout.output_count) != layout.channels.size()
        || layout.channel_bits.size() != layout.channels.size()) invalid("invalid process-image layout");
    std::array<std::map<std::uint32_t, std::uint32_t>, 2> used;
    std::array<unsigned, 2> counts{};
    for (std::size_t i = 0; i < layout.channels.size(); ++i) {
        const auto& channel = layout.channels[i];
        const auto scalar = static_cast<unsigned>(channel.scalar);
        const unsigned width = scalar <= 2 ? 8 : scalar <= 4 ? 16 : scalar <= 6 || scalar == 9 ? 32 : 64;
        const auto direction = channel.flags & 1;
        const auto end = std::uint64_t(channel.bit_offset) + channel.bit_count;
        const auto capacity = std::uint64_t(direction ? layout.output_bytes : layout.input_bytes) * 8;
        if (scalar > 10 || channel.flags > 1 || !channel.bit_count || channel.bit_count > width
            || (scalar == 0 && channel.bit_count != 1) || (scalar >= 9 && channel.bit_count != width)
            || channel.bit_offset != layout.channel_bits[i] || end > capacity) invalid("invalid process-image channel");
        auto& spans = used[direction];
        const auto next = spans.lower_bound(channel.bit_offset);
        if ((next != spans.end() && next->first < end) || (next != spans.begin() && std::prev(next)->second > channel.bit_offset)) {
            invalid("overlapping process-image channels");
        }
        spans.emplace(channel.bit_offset, end);
        ++counts[direction];
    }
    if (counts[0] != layout.input_count || counts[1] != layout.output_count) invalid("process-image direction count mismatch");
    return build_module(elf, tag, layout.input_count, layout.output_count, &layout, mode, options);
}
}
