#include "cx7000/boot_image.hpp"
#include "cx7000/boot_seed_app.hpp"
#include "cx7000/sketch_module.hpp"

#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <span>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace cx7000 {
namespace fs = std::filesystem;
using Bytes = BootBytes;
using Span = std::span<const std::uint8_t>;

Bytes read_local_boot_file(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("Could not open " + path.string());
    const auto size = input.tellg();
    if (size < 0 || size > 32 * 1024 * 1024) throw std::runtime_error("Unexpected file length: " + path.string());
    Bytes bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!bytes.empty()) input.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
    if (!input) throw std::runtime_error("Could not read " + path.string());
    return bytes;
}

void write_local_boot_file(const fs::path& path, Span bytes)
{
    std::ofstream output(path, std::ios::binary);
    if (!bytes.empty()) output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    output.close();
    if (!output) throw std::runtime_error("Could not write " + path.string());
}

BootPair read_local_boot_pair(const fs::path& directory)
{
    return {read_local_boot_file(directory / "Port_851.app"), read_local_boot_file(directory / "Port_851.crc")};
}

namespace {
constexpr std::uint32_t seed_header_id = 0x4f435837;
constexpr std::uint32_t reference_data_area = 0x013f0000;
constexpr std::uint32_t volatile_data_area = 0x011f0000;
constexpr std::uint32_t native_area_capacity = 0x100000;
constexpr std::uint32_t area_alignment = 0x1000;

std::uint32_t le(Span bytes, unsigned size)
{
    if (bytes.size() < size) throw std::runtime_error("Truncated native record");
    std::uint32_t result{};
    for (unsigned i = 0; i < size; ++i) result |= std::uint32_t(bytes[i]) << (i * 8);
    return result;
}

unsigned uleb(Span& data)
{
    std::uint64_t value = 0;
    for (unsigned i = 0; i < 10 && !data.empty(); ++i) {
        auto byte = data.front();
        data = data.subspan(1);
        if (i == 9 && (byte & 0x7f) > 1) break;
        value |= std::uint64_t(byte & 0x7f) << (i * 7);
        if (!(byte & 0x80)) {
            if (value > UINT32_MAX) break;
            return unsigned(value);
        }
    }
    throw std::runtime_error("Invalid native record integer");
}

std::pair<unsigned, Span> record(Span& data)
{
    const auto tag = uleb(data);
    const auto size = uleb(data);
    if (data.size() < size) throw std::runtime_error("Truncated native record body");
    auto body = data.first(size);
    data = data.subspan(size);
    return {tag, body};
}

Span code_at(Span app, unsigned address)
{
    if (app.size() < 0xec) throw std::runtime_error("Truncated native application");
    auto table = app.subspan(0xec);
    while (!table.empty()) {
        auto [tag, block] = record(table);
        if (tag == 0x85) break;
        if (tag != 0xa0) throw std::runtime_error("Unsupported memory record");
        const auto [location_tag, location] = record(block);
        auto [content_tag, content] = record(block);
        if (location_tag != 0x21 || content_tag != 0x22 || location.size() != 6 ||
            !block.empty() || le(content, 4) != content.size() - 4) {
            throw std::runtime_error("Unsupported native memory record format");
        }
        if (le(location, 2) == 1 && le(location.subspan(2), 4) == address) {
            return content.subspan(4);
        }
    }
    throw std::runtime_error("Native application has no matching memory block");
}

std::string digest(Span bytes)
{
    std::array<unsigned char, SHA256_DIGEST_LENGTH> result{};
    SHA256(bytes.data(), bytes.size(), result.data());
    std::string hex;
    constexpr std::string_view digits = "0123456789abcdef";
    for (auto value : result) {
        hex += digits[value >> 4];
        hex += digits[value & 15];
    }
    return hex;
}

Bytes crc(Span app)
{
    std::uint32_t value = 0xffffffff;
    for (auto byte : app) {
        value ^= byte;
        for (int bit = 0; bit < 8; ++bit) value = value & 1 ? (value >> 1) ^ 0xedb88320 : value >> 1;
    }
    value ^= 0xffffffff;
    return {0xb1, 0x1a, 0x90, 0x00,
        std::uint8_t(value), std::uint8_t(value >> 8), std::uint8_t(value >> 16), std::uint8_t(value >> 24),
        'P','o','r','t','_','8','5','1', 0,0,0,0, 0xb2,0x1a,0x84,0,1,0,0,0};
}

struct NativeRecord {
    unsigned tag;
    std::size_t start, data, end;
};

NativeRecord native_record(Span app, std::size_t offset)
{
    if (offset > app.size()) throw std::runtime_error("Truncated native record");
    auto reader = app.subspan(offset);
    const auto [tag, body] = record(reader);
    return {tag, offset, static_cast<std::size_t>(body.data() - app.data()),
            static_cast<std::size_t>(body.data() - app.data()) + body.size()};
}

std::uint32_t word(Span data, std::size_t offset)
{
    if (offset > data.size() || data.size() - offset < 4) throw std::runtime_error("Truncated module metadata");
    return le(data.subspan(offset), 4);
}

void put_word(Bytes& bytes, std::size_t offset, std::uint32_t value)
{
    if (offset > bytes.size() || bytes.size() - offset < 4) throw std::runtime_error("Truncated native application");
    for (unsigned i = 0; i < 4; ++i) bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
}

void padded_integer(Bytes& bytes, std::size_t offset, unsigned width, std::uint32_t value)
{
    if (offset > bytes.size() || bytes.size() - offset < width) throw std::runtime_error("Truncated native application");
    for (unsigned i = 0; i < width; ++i) {
        bytes[offset + i] = static_cast<std::uint8_t>((value & 0x7f) | (i + 1 < width ? 0x80 : 0));
        value >>= 7;
    }
    if (value) throw std::runtime_error("Native record length exceeds its reserved encoding");
}

void validate_module(Span module)
{
    if (module.size() >= 80 && word(module, 76) == process_wire_version) {
        inspect_sketch_module(module);
        return;
    }
    constexpr std::array<std::uint8_t, 8> magic{'C','X','7','M','O','D','0','1'};
    constexpr unsigned header_size = 80;
    if (module.size() < header_size || module.size() > sketch_module_capacity || module.size() % 4
        || !std::equal(magic.begin(), magic.end(), module.begin()) || word(module, 8) != header_size
        || word(module, 12) != module.size()) {
        throw std::runtime_error("Unsupported sketch module header or size");
    }
    const auto entry = word(module, 16), data = word(module, 20), data_size = word(module, 24);
    const auto pristine = word(module, 28), bss = word(module, 32), bss_size = word(module, 36);
    const auto relocations = word(module, 40), relocation_count = word(module, 44);
    const auto constructors = word(module, 48), constructor_count = word(module, 52);
    const auto end = [&](std::uint32_t start, std::uint32_t size) {
        if (start > module.size() || size > module.size() - start) throw std::runtime_error("Sketch module range exceeds its image");
        return start + size;
    };
    if (entry < header_size || entry % 2 || data < header_size || data % 4 || entry >= data
        || bss % 4 || pristine % 4 || relocations % 4 || end(data, data_size) > bss
        || end(bss, bss_size) > pristine || end(pristine, data_size) > relocations || relocations > module.size()
        || relocation_count > (module.size() - relocations) / 8
        || end(relocations, relocation_count * 8) != module.size()
        || constructors % 4 || (constructor_count && (!constructors || constructors < data || constructors > end(data, data_size)))
        || (constructors && (constructors < data || constructors > end(data, data_size)))
        || (constructor_count && constructor_count > (end(data, data_size) - constructors) / 4)
        || word(module, 60) > 32 || word(module, 64) > 32
        || word(module, 68) || word(module, 72) || word(module, 76)) {
        throw std::runtime_error("Unsupported sketch module layout");
    }
    if (!std::equal(module.begin() + data, module.begin() + data + data_size, module.begin() + pristine)
        || std::any_of(module.begin() + bss, module.begin() + bss + bss_size, [](auto byte) { return byte != 0; })) {
        throw std::runtime_error("Sketch module must contain pristine data and zero BSS");
    }
    std::set<std::uint32_t> sites;
    for (unsigned i = 0; i < relocation_count; ++i) {
        const auto site = word(module, relocations + i * 8), original = word(module, relocations + i * 8 + 4);
        if (site < header_size || site % 4 || site > end(data, data_size) || end(data, data_size) - site < 4
            || (original & ~1U) > end(bss, bss_size) || !sites.insert(site).second || word(module, site) != original) {
            throw std::runtime_error("Unsupported sketch module relocation");
        }
    }
}

struct MemoryBlock {
    NativeRecord record;
    unsigned area;
    std::uint32_t address;
    std::size_t data, size;
};

struct NativeImage {
    NativeRecord table;
    std::vector<MemoryBlock> blocks;
    std::vector<MemoryBlock> modules;
};

NativeImage inspect_container(Span app)
{
    if (app.size() < 0xec || word(app, 0x7c) != 0x0010cd55 || word(app, 0x80) != 0x00050002
        || word(app, 0x88) != app.size() - 0x90) throw std::runtime_error("Unsupported native download envelope");
    const auto metadata = native_record(app, 0x9c);
    const auto table = native_record(app, 0xe4);
    const auto code_capacity = word(app, 0xd4);
    const bool generated = word(app, 0x18) == seed_header_id;
    const auto data_area = word(app, 0xd0);
    if (metadata.tag != 1 || metadata.data != 0xa0 || metadata.end != 0xe4 || word(app, 0xa0) != 0x00010002
        || word(app, 0xcc) != native_area_capacity
        || (data_area != reference_data_area && (!generated || data_area != volatile_data_area))
        || !code_capacity || code_capacity > native_area_capacity || code_capacity % area_alignment
        || (!generated && code_capacity != native_area_capacity) || word(app, 0xd8) != 0x00400001
        || word(app, 0xdc) || word(app, 0xe0) || table.tag != 0x82 || table.data != 0xec) {
        throw std::runtime_error("Unsupported native memory reservation");
    }
    NativeImage image{table, {}, {}};
    const std::array capacities{native_area_capacity, code_capacity};
    std::size_t cursor = table.data;
    std::array<std::vector<std::pair<std::uint32_t, std::uint32_t>>, 2> intervals;
    while (cursor < table.end) {
        const auto outer = native_record(app, cursor);
        const auto location = native_record(app, outer.data);
        const auto content = native_record(app, location.end);
        if (outer.tag != 0xa0 || outer.end > table.end || location.tag != 0x21 || location.end - location.data != 6
            || content.tag != 0x22 || content.end != outer.end || content.end - content.data < 4) {
            throw std::runtime_error("Unsupported native memory record format");
        }
        const auto area = le(app.subspan(location.data), 2), address = word(app, location.data + 2);
        const auto size = word(app, content.data);
        if (area >= capacities.size() || !size || size != content.end - content.data - 4
            || address > capacities[area] || size > capacities[area] - address) {
            throw std::runtime_error("Native memory block exceeds its reserved area");
        }
        MemoryBlock block{outer, area, address, content.data + 4, size};
        intervals[area].emplace_back(address, address + size);
        if (area == 1 && address >= sketch_module_address) {
            if (address % 4 || size % 4 || outer.start % 4 || block.data % 4 || outer.end % 4) {
                throw std::runtime_error("Unsupported sketch module memory alignment");
            }
            const auto expected = image.modules.empty() ? sketch_module_address
                : image.modules.back().address + image.modules.back().size;
            if (address != expected) throw std::runtime_error("Unsupported sketch module memory placement");
            image.modules.push_back(block);
        } else if (!image.modules.empty()) {
            throw std::runtime_error("Unsupported sketch module memory placement");
        }
        image.blocks.push_back(block);
        cursor = outer.end;
    }
    const auto logical_count = image.blocks.size() - image.modules.size() + !image.modules.empty();
    if (cursor != table.end || word(app, 0xa4) != logical_count) {
        throw std::runtime_error("Native memory record count or trailer is invalid");
    }
    if (!image.modules.empty()) {
        Bytes module;
        for (const auto& block : image.modules) {
            if (block.size > sketch_module_capacity - module.size()) throw std::runtime_error("Unsupported sketch module memory placement");
            module.insert(module.end(), app.begin() + block.data, app.begin() + block.data + block.size);
        }
        validate_module(module);
    }
    // XAE probes with different code/global sizes and an additional function
    // changed the memory count, while retaining 133 import pairs. New modules
    // resolve their own internal relocations and add no native imports.
    const auto imports = native_record(app, table.end);
    if (imports.tag != 0x85) throw std::runtime_error("Native memory record count or trailer is invalid");
    unsigned import_count = 0;
    cursor = imports.data;
    while (cursor < imports.end) {
        const auto symbol = native_record(app, cursor);
        const auto binding = native_record(app, symbol.end);
        if (symbol.tag != 0x50 || binding.tag != 0x80 || binding.end > imports.end) {
            throw std::runtime_error("Unsupported native import table");
        }
        ++import_count;
        cursor = binding.end;
    }
    if (cursor != imports.end || word(app, 0xa8) != import_count) throw std::runtime_error("Native import count is invalid");
    for (auto& ranges : intervals) {
        std::sort(ranges.begin(), ranges.end());
        for (std::size_t i = 1; i < ranges.size(); ++i) {
            if (ranges[i].first < ranges[i - 1].second) throw std::runtime_error("Overlapping native application memory blocks");
        }
    }
    return image;
}

Bytes without_module(Span app, const NativeImage& image)
{
    Bytes result(app.begin(), app.end());
    if (image.modules.empty()) return result;
    const auto start = image.modules.front().record.start;
    const auto size = image.table.end - start;
    result.erase(result.begin() + start, result.begin() + image.table.end);
    put_word(result, 0x88, result.size() - 0x90);
    put_word(result, 0xa4, image.blocks.size() - image.modules.size());
    padded_integer(result, 0xe6, 6, image.table.end - image.table.data - size);
    return result;
}

void integer(Bytes& bytes, std::uint32_t value)
{
    do {
        const auto byte = static_cast<std::uint8_t>(value & 0x7f);
        value >>= 7;
        bytes.push_back(byte | (value ? 0x80 : 0));
    } while (value);
}

Bytes native_record_bytes(unsigned tag, Span content, unsigned length_width = 0)
{
    Bytes result;
    integer(result, tag);
    if (length_width) {
        const auto offset = result.size();
        result.resize(offset + length_width);
        padded_integer(result, offset, length_width, content.size());
    } else integer(result, content.size());
    result.insert(result.end(), content.begin(), content.end());
    return result;
}

void append(Bytes& bytes, Span suffix)
{
    bytes.insert(bytes.end(), suffix.begin(), suffix.end());
}

void append_word(Bytes& bytes, std::uint32_t value)
{
    const auto offset = bytes.size();
    bytes.resize(offset + 4);
    put_word(bytes, offset, value);
}

void append_section(Bytes& bytes, unsigned tag, Span section, unsigned width)
{
    append(bytes, native_record_bytes(tag, section, width));
}

Bytes native_memory(unsigned area, std::uint32_t address, Span data)
{
    Bytes location{static_cast<std::uint8_t>(area), 0};
    append_word(location, address);
    Bytes content;
    append_word(content, data.size());
    append(content, data);
    auto block = native_record_bytes(0x21, location);
    append_section(block, 0x22, content, 3);
    return native_record_bytes(0xa0, block, block.size() < 0x4000 ? 2 : 6);
}

// Native downloads are a stream of <=64 KiB packets. Each continuation carries
// its own sequence record and memory-container header, not a repeated PLC header.
constexpr std::size_t packet_payload_limit = 65536 - 20;

BootPair flattened(BootPair pair)
{
    if (pair.app.size() < 0x90 || word(pair.app, 0x7c) != 0x0010cd55
        || word(pair.app, 0x88) == pair.app.size() - 0x90) return pair;
    const auto expected = crc(pair.app);
    if ((pair.crc.size() != 20 && pair.crc.size() != 28)
        || !std::equal(pair.crc.begin(), pair.crc.end(), expected.begin())) {
        throw std::runtime_error("Companion CRC does not match the boot application");
    }
    Bytes prefix, memory, trailer;
    std::size_t offset = 0x7c;
    unsigned sequence = 0;
    while (offset < pair.app.size()) {
        const auto app = Span(pair.app);
        if (app.size() - offset < 32 || word(app, offset) != 0x0010cd55
            || word(app, offset + 4) != 0x00050002 || word(app, offset + 8) || word(app, offset + 16)) {
            throw std::runtime_error("Unsupported native download envelope");
        }
        const auto length = word(app, offset + 12);
        if (length < 12 || length % 4 || length > packet_payload_limit || length > app.size() - offset - 20) {
            throw std::runtime_error("Unsupported native download envelope");
        }
        const auto end = offset + 20 + length;
        auto cursor = offset + 20;
        if (word(app, cursor) != 0x00808800 || word(app, cursor + 4) != 0x4711
            || word(app, cursor + 8) != sequence) throw std::runtime_error("Invalid native download packet sequence");
        cursor += 12;
        if (!sequence) {
            const auto metadata = native_record(app.first(end), cursor);
            if (metadata.tag != 1 || metadata.end != 0xe4) throw std::runtime_error("Unsupported native memory reservation");
            prefix.assign(app.begin(), app.begin() + metadata.end);
            cursor = metadata.end;
        }
        while (cursor < end) {
            const auto item = native_record(app.first(end), cursor);
            if (item.tag == 0x82 && trailer.empty()) {
                memory.insert(memory.end(), app.begin() + item.data, app.begin() + item.end);
            } else {
                if (item.tag == 0x82 || (trailer.empty() && item.tag != 0x85)) {
                    throw std::runtime_error("Unsupported native download command order");
                }
                trailer.insert(trailer.end(), app.begin() + item.start, app.begin() + item.end);
            }
            cursor = item.end;
        }
        offset = end;
        ++sequence;
    }
    if (prefix.empty() || memory.empty() || trailer.empty()) throw std::runtime_error("Unsupported native download envelope");
    const auto table = native_record_bytes(0x82, memory, 6);
    if (prefix.size() > pair.app.size() || table.size() > pair.app.size() - prefix.size()
        || trailer.size() > pair.app.size() - prefix.size() - table.size()) {
        throw std::runtime_error("Unsupported native download envelope");
    }
    Bytes normalized(prefix.size() + table.size() + trailer.size());
    auto destination = std::copy(prefix.begin(), prefix.end(), normalized.begin());
    destination = std::copy(table.begin(), table.end(), destination);
    std::copy(trailer.begin(), trailer.end(), destination);
    put_word(normalized, 0x88, normalized.size() - 0x90);
    pair.app = std::move(normalized);
    pair.crc = crc(pair.app);
    return pair;
}

Bytes packetized(Span app)
{
    if (app.size() - 0x90 <= packet_payload_limit) return {app.begin(), app.end()};
    const auto image = inspect_container(app);
    Bytes result(app.begin(), app.begin() + 0x7c);
    Bytes payload(app.begin() + 0x90, app.begin() + 0xe4), memory;
    unsigned sequence = 0;
    const auto flush_memory = [&] {
        if (memory.empty()) return;
        auto table = native_record_bytes(0x82, memory, memory.size() < 0x4000 ? 2 : 6);
        payload.insert(payload.end(), table.begin(), table.end());
        memory.clear();
    };
    const auto flush_packet = [&] {
        Bytes envelope(app.begin() + 0x7c, app.begin() + 0x90);
        put_word(envelope, 12, payload.size());
        result.insert(result.end(), envelope.begin(), envelope.end());
        result.insert(result.end(), payload.begin(), payload.end());
        payload.assign(app.begin() + 0x90, app.begin() + 0x9c);
        put_word(payload, 8, ++sequence);
    };
    for (const auto& block : image.blocks) {
        const auto size = block.record.end - block.record.start;
        // Eight bytes is the maximum aligned container-header size.
        if (payload.size() + memory.size() + size + 8 > packet_payload_limit) {
            flush_memory();
            flush_packet();
        }
        if (payload.size() + size + 8 > packet_payload_limit) throw std::runtime_error("Native memory record exceeds download packet capacity");
        memory.insert(memory.end(), app.begin() + block.record.start, app.begin() + block.record.end);
    }
    flush_memory();
    for (auto cursor = image.table.end; cursor < app.size();) {
        const auto item = native_record(app, cursor);
        const auto size = item.end - cursor;
        if (payload.size() + size > packet_payload_limit) flush_packet();
        if (payload.size() + size > packet_payload_limit) throw std::runtime_error("Native trailer exceeds download packet capacity");
        payload.insert(payload.end(), app.begin() + cursor, app.begin() + item.end);
        cursor = item.end;
    }
    flush_packet();
    return result;
}

void require_port_851(const BootPair& pair)
{
    auto reader = Span(pair.app);
    auto [header, body] = record(reader);
    if (header != 0x81) throw std::runtime_error("Expected an ARMv7-M PLC application");
    const auto [id, port] = record(body);
    const auto expected = crc(pair.app);
    if (id != 0x70 || port.size() != 12 || !std::equal(port.begin(), port.end(), expected.begin() + 8)) {
        throw std::runtime_error("Expected Port_851 in the boot header");
    }
    if ((pair.crc.size() != 20 && pair.crc.size() != 28) ||
        !std::equal(pair.crc.begin(), pair.crc.end(), expected.begin())) {
        throw std::runtime_error("Companion CRC does not match the boot application");
    }
}

Span reference_main(const BootPair& pair)
{
    require_port_851(pair);
    const auto main = code_at(pair.app, 0x1588);
    const auto timer = code_at(pair.app, 0x1730);
    const auto init = code_at(pair.app, 0x3020);
    if (main.size() != 424 || timer.size() != 176 || init.size() != 280 || le(main.last(4), 4) != 0x5e6a4 ||
        digest(timer) != "6db13285678fcb8bdf1c6a08851f68d0133faf4d4b4776db33d6e45e2c366859" ||
        digest(init) != "71f43eca99c9d45ad318116bc4afa049658cc01a3c6539648e32194fbe162de2") {
        throw std::runtime_error("Unsupported PLC reference layout");
    }
    inspect_container(pair.app);
    return main;
}

BootPair attach_module(BootPair base, Span module)
{
    const auto image = inspect_container(base.app);
    Bytes records;
    constexpr std::size_t fragment_size = 48 * 1024;
    for (std::size_t offset = 0; offset < module.size(); offset += fragment_size) {
        const auto fragment = module.subspan(offset, std::min(fragment_size, module.size() - offset));
        append(records, native_memory(1, sketch_module_address + offset, fragment));
    }
    base.app.insert(base.app.begin() + image.table.end, records.begin(), records.end());
    put_word(base.app, 0x88, base.app.size() - 0x90);
    put_word(base.app, 0xa4, image.blocks.size() + 1);
    padded_integer(base.app, 0xe6, 6, image.table.end - image.table.data + records.size());
    // As with native continuation packets, all contiguous fragments are one logical record.
    base.app = packetized(base.app);
    base.crc = crc(base.app);
    const auto normalized = flattened(base);
    inspect_container(normalized.app);
    return base;
}
}

BootPair pack_boot_code(BootPair reference, Span code)
{
    reference = flattened(std::move(reference));
    const auto main = reference_main(reference);
    if (code.size() != main.size() || !std::equal(code.end() - 4, code.end(), main.end() - 4)) {
        throw std::runtime_error("Native code must preserve the 424-byte MAIN block and its data literal");
    }
    const auto offset = main.data() - reference.app.data();
    reference.app = without_module(reference.app, inspect_container(reference.app));
    std::copy(code.begin(), code.end(), reference.app.begin() + offset);
    reference.crc = crc(reference.app);
    return reference;
}

BootPair pack_boot_module(BootPair reference, Span trampoline, Span module)
{
    validate_module(module);
    reference = attach_module(pack_boot_code(std::move(reference), trampoline), module);
    const auto normalized = flattened(reference);
    reference_main(normalized);
    return reference;
}

namespace {
constexpr std::uint32_t seed_initialize = 0x08;
constexpr std::uint32_t seed_relocate = 0x40;
constexpr std::uint32_t seed_cycle = 0x80;
constexpr std::uint32_t seed_resident = 0x5e6a4;
constexpr std::uint32_t seed_clock_slot = 0x5efdc;
constexpr std::uint32_t seed_object_server_slot = 0x5f14c;
constexpr std::uint32_t seed_main_slot = 0x5f148;
constexpr std::uint32_t seed_pou_descriptor = 0x5f39c;
constexpr std::uint32_t seed_resident_end = 0x5f900; // Includes the native task object at 0x5f800.

Bytes words(std::initializer_list<std::uint32_t> values)
{
    Bytes result;
    for (const auto value : values) append_word(result, value);
    return result;
}

Bytes seed_prefix()
{
    constexpr std::array<std::uint8_t, 12> port{'P', 'o', 'r', 't', '_', '8', '5', '1'};
    Bytes header;
    append_section(header, 0x70, port, 3);
    append_section(header, 0x71, words({seed_header_id, 0, 0, 0, seed_application_id, 0, 0, 0}), 3);
    append_section(header, 0x74, words({0x4711}), 3);        // Download handle.
    append_section(header, 0x75, words({0x10020006}), 3);    // ARMv7-M application platform.
    append_section(header, 0x77, words({0x1000}), 3);
    append_section(header, 0x76, words({0x0100000c}), 3);    // Native PLC version flags.
    auto file = native_record_bytes(0x81, header, 2);
    append(file, words({0x0010cd55, 0x00030002, 0, 16, 0}));
    append_section(file, 0x81, native_record_bytes(0x10, Span(port).first(10)), 2);
    append(file, words({0x0010cd55, 0x00050002, 0, 0, 0}));
    append_section(file, 0, words({0x4711, 0}), 3);        // Packet sequence record.
    return file;
}

void add_seed_import(Bytes& imports, std::string_view name, std::uint32_t address,
                     std::uint32_t hash, std::uint32_t ordinal, std::uint32_t version)
{
    Bytes symbol{0, 0};  // Native data area.
    append(symbol, words({address, 0}));
    Bytes name_bytes(name.begin(), name.end());
    name_bytes.push_back(0);
    auto stored_name = name_bytes;
    stored_name.resize((stored_name.size() + 3) & ~std::size_t{3});
    append(symbol, stored_name);

    Bytes target{0, 0};
    append(target, words({address, hash, ordinal, version}));
    auto binding = native_record_bytes(0x01, target);
    append_section(binding, 0x02, name_bytes, 1);

    append_section(imports, 0x50, symbol, 1);
    append_section(imports, 0x80, binding, 2);
}

Bytes seed_imports()
{
    Bytes imports;
    add_seed_import(imports, "GET__TIME", seed_clock_slot, 0x296e9c47, 0x2c, 0);
    add_seed_import(imports, "FW_OBJMGR_GETOBJECTSERVER", seed_object_server_slot, 0x70c5c91a, 0x81, 0x03040700);
    return imports;
}

Bytes seed_resident_data()
{
    // Declare one POU and omit the debugger's type and name dictionary.
    // Open CX7000 communicates with the module through fixed process offsets.
    auto pou = words({0, 0x03051700, 0x00020001, 5, process_image_control_address,
        seed_header_id, seed_application_id, 16, 1, seed_cycle, seed_main_slot, seed_header_id, 0});
    put_word(pou, 0, pou.size());
    Bytes resident(seed_resident_end - seed_resident, 0);
    std::copy(pou.begin(), pou.end(), resident.begin() + (seed_pou_descriptor - seed_resident));
    return resident;
}

BootPair seed_image(Span glue, std::uint32_t code_capacity)
{
    auto app = seed_prefix();
    const auto metadata = words({0x00010002, 2, 2, seed_header_id, 0, 0, 0,
        seed_application_id, 0, 0, 0, native_area_capacity, volatile_data_area, code_capacity, 0x00400001, 0, 0});
    append_section(app, 1, metadata, 3);
    auto memory = native_memory(1, 0, glue);
    append(memory, native_memory(0, seed_resident, seed_resident_data()));
    append_section(app, 0x82, memory, 6);
    append_section(app, 0x85, seed_imports(), 6);
    append_section(app, 0x88, {}, 2);

    constexpr std::array<std::uint8_t, 18> name{'O', 'p', 'e', 'n', 'C', 'X', '7', '0', '0', '0'};
    const auto project = native_record_bytes(1, name);
    append_section(app, 0x87, project, 2);
    append_section(app, 0x20089, native_record_bytes(1, {}, 3), 1);

    const auto callbacks = words({
        0x10660, seed_initialize, 0x661, 0x5f354, 0x664, 0x5f358, 0x663, 0x5f180,
        0x10662, seed_relocate, 0x665, 0x5eb80, 0x66b, 0x5f718, 0x66f, seed_pou_descriptor,
        0x0080846e, 0, 0x00808466, 0x0305153d, 0x00808473, 0x03051514, 0x00808467, 0x0100000c});
    append_section(app, 0x86, callbacks, 2);
    put_word(app, 0x88, app.size() - 0x90);
    return {app, crc(app)};
}

NativeImage inspect_application(const BootPair& normalized)
{
    if (boot_is_seed_application(normalized)) require_port_851(normalized);
    else reference_main(normalized);
    return inspect_container(normalized.app);
}
}

bool boot_is_seed_application(const BootPair& pair)
{
    return pair.app.size() >= 0xe4 && word(pair.app, 0x18) == seed_header_id
        && word(pair.app, 0x28) == seed_application_id && word(pair.app, 0xbc) == seed_application_id;
}

BootPair build_seed_application(Span glue, Span module)
{
    if (glue.size() < 0xc4 || glue.size() >= sketch_module_address || glue.size() % 4 || word(glue, 0xc0) != 0) {
        throw std::runtime_error("Invalid seed PLC glue layout");
    }
    const auto info = inspect_sketch_module(module);
    if (info.retain_bytes) throw std::runtime_error("Native retain is unavailable in generated PLC applications");
    const auto code_end = sketch_module_address + module.size();
    const auto code_capacity = (code_end + area_alignment - 1) & ~(std::size_t{area_alignment} - 1);
    return attach_module(seed_image(glue, static_cast<std::uint32_t>(code_capacity)), module);
}

bool boot_has_sketch_module(const BootPair& reference)
{
    return !inspect_application(flattened(reference)).modules.empty();
}

bool boot_requires_native_retain(const BootPair& reference)
{
    const auto normalized = flattened(reference);
    const auto image = inspect_application(normalized);
    if (image.modules.empty()) return false;
    Bytes module;
    for (const auto& block : image.modules) {
        module.insert(module.end(), normalized.app.begin() + block.data,
                      normalized.app.begin() + block.data + block.size);
    }
    // Legacy V1 modules have no retain service descriptor. Their established
    // validator remains authoritative; do not apply later V2 constraints.
    return word(module, 76) == process_wire_version && inspect_sketch_module(module).retain_bytes != 0;
}

void verify_boot_replacement(const BootPair& current, const BootPair& candidate)
{
    const auto old_pair = flattened(current), new_pair = flattened(candidate);
    const bool generated = boot_is_seed_application(old_pair);
    if (generated != boot_is_seed_application(new_pair)) {
        throw std::runtime_error("Boot replacement changes the PLC application type");
    }
    if (generated) {
        const auto old_image = inspect_application(old_pair);
        const auto new_image = inspect_application(new_pair);
        if (old_image.modules.empty() || new_image.modules.empty()) {
            throw std::runtime_error("Generated PLC applications require a program module");
        }
        auto before = without_module(old_pair.app, old_image);
        auto after = without_module(new_pair.app, new_image);
        // Each code reservation has already been checked against its module.
        put_word(before, 0xd4, 0);
        put_word(after, 0xd4, 0);
        if (before != after) throw std::runtime_error("Boot replacement changes the generated PLC runtime");
        return;
    }
    const auto old_main = reference_main(old_pair);
    const auto new_main = reference_main(new_pair);
    const auto offset = static_cast<std::size_t>(old_main.data() - old_pair.app.data());
    const auto new_offset = static_cast<std::size_t>(new_main.data() - new_pair.app.data());
    auto before = without_module(old_pair.app, inspect_container(old_pair.app));
    auto after = without_module(new_pair.app, inspect_container(new_pair.app));
    if (offset != new_offset || before.size() != after.size()) {
        throw std::runtime_error("Boot replacement changes the project outside the supported MAIN block");
    }
    std::fill(before.begin() + offset, before.begin() + offset + old_main.size(), 0);
    std::fill(after.begin() + new_offset, after.begin() + new_offset + new_main.size(), 0);
    if (before != after) throw std::runtime_error("Boot replacement changes the project outside the supported MAIN block");
}
}
