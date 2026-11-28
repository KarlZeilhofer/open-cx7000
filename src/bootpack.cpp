#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using Span = std::span<const std::uint8_t>;

Bytes load(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Could not open " + path.string());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void save(const fs::path& path, Span bytes)
{
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!output) throw std::runtime_error("Could not write " + path.string());
}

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
}

int main(int argc, char** argv)
{
    try {
        if (argc != 4) {
            std::cerr << "Usage: cx7000-bootpack BASE/Port_851.app MAIN.bin OUTPUT_DIRECTORY\n";
            return 2;
        }
        const fs::path reference(argv[1]);
        auto app = load(reference);
        auto reader = Span(app);
        auto [header, body] = record(reader);
        if (header != 0x81) throw std::runtime_error("Expected an ARMv7-M PLC application");
        auto [id, port] = record(body);
        auto expected_crc = crc(app);
        if (id != 0x70 || port.size() != 12 || !std::equal(port.begin(), port.end(), expected_crc.begin() + 8)) {
            throw std::runtime_error("Expected Port_851 in the boot header");
        }
        auto companion = load(fs::path(reference).replace_extension(".crc"));
        if ((companion.size() != 20 && companion.size() != 28) ||
            !std::equal(companion.begin(), companion.end(), expected_crc.begin())) {
            throw std::runtime_error("Companion CRC does not match base application");
        }
        const auto main = code_at(app, 0x1588);
        const auto timer = code_at(app, 0x1730);
        const auto init = code_at(app, 0x3020);
        if (main.size() != 424 || timer.size() != 176 || init.size() != 280
            || digest(timer) != "6db13285678fcb8bdf1c6a08851f68d0133faf4d4b4776db33d6e45e2c366859"
            || digest(init) != "71f43eca99c9d45ad318116bc4afa049658cc01a3c6539648e32194fbe162de2") {
            throw std::runtime_error("Unsupported PLC reference layout");
        }
        const auto code = load(argv[2]);
        if (code.size() != main.size() || le(Span(code).last(4), 4) != 0x5e6a4 ||
            !std::equal(code.end() - 4, code.end(), main.end() - 4)) {
            throw std::runtime_error("Native code must preserve the 424-byte MAIN block and its data literal");
        }
        std::copy(code.begin(), code.end(), app.begin() + (main.data() - app.data()));
        const fs::path output(argv[3]);
        if (!fs::create_directory(output)) throw std::runtime_error("Select a new output directory");
        save(output / "Port_851.app", app);
        save(output / "Port_851.crc", crc(app));
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
