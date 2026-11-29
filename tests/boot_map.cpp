#include "cx7000/boot_map.hpp"
#include "../src/native_objects.hpp"

#include <initializer_list>
#include <stdexcept>

namespace {
using namespace std::string_literals;

std::string words(std::initializer_list<unsigned> values)
{
    std::string bytes;
    for (const auto value : values) {
        for (unsigned bit = 0; bit < 32; bit += 8) bytes += static_cast<char>(value >> bit);
    }
    return bytes;
}

std::string record(unsigned type, unsigned id, std::initializer_list<std::pair<unsigned, std::string>> parameters, unsigned trailer_size = 0, bool nonzero_trailer = false)
{
    std::string fields;
    for (const auto& [key, value] : parameters) {
        fields += words({0, key, static_cast<unsigned>(value.size())});
        fields += value;
        fields.resize((fields.size() + 3) & ~std::size_t(3), 0);
    }
    auto trailer = std::string(trailer_size, '\0');
    if (nonzero_trailer && !trailer.empty()) trailer.back() = 1;
    const auto data = words({type, 0, 0xf0, 0x64000000, id, 0, 2}) + std::string(148, '\0')
        + words({static_cast<unsigned>(12 + fields.size() + trailer.size()), static_cast<unsigned>(fields.size()),
                 static_cast<unsigned>(parameters.size()), 0}) + fields + trailer;
    constexpr std::string_view digit = "0123456789abcdef";
    std::string xml = "<InitCmd><port>10</port><iGrp>3</iGrp><data>";
    for (const unsigned char byte : data) {
        xml += digit[byte >> 4];
        xml += digit[byte & 0xf];
    }
    return xml + "</data></InitCmd>";
}

std::string project(unsigned input_bit, unsigned input_count, std::string symbols = "MAIN.nPhysicalInputs\0MAIN.nPhysicalOutputs\0"s, unsigned direct = 0)
{
    const auto app = record(0x08500001, 1, {
        {0x08500003, "Port_851\0"s}, {0x08500006, words({2})}, {0x0850000c, "WatchdogPLC\0"s}
    });
    const auto link = record(0x01020060, 2, {
        {0x03002030, words({1})}, {0x03002031, words({42})},
        {0x01020062, words({0, 0, 16, input_bit + (direct ? (direct == 1 ? 0x5e6acU : 0x80000U) * 8 : 0), input_count, 0, direct ? 0U : 0x80000000U, 3})},
        {0x01020063, words({1, 1, 3 + (direct ? (direct == 1 ? 0x5e6b0U : 0x90000U) * 8 : 0), 8, 1, direct ? 0U : 0x80000015U, 0, 3})},
        {0x01028066, std::move(symbols)}
    });
    auto payload = std::string(0x28, '\0') + words({2, 123, 456, 0}) + std::string("\0\0\xe9\x03", 4);
    payload += "<ProcessData>"
               "<Inputs><SyncMan><Pdo><Entry><Index>#x6000</Index><SubIndex>17</SubIndex><BitLen>16</BitLen>"
               "<AdsInfo><AmsAddress><AmsPort>11</AmsPort></AmsAddress><IndexGroup>42</IndexGroup>"
               "<IndexOffset>-2147483646</IndexOffset></AdsInfo></Entry></Pdo></SyncMan></Inputs>"
               "<Outputs><SyncMan><Pdo><Entry><Index>#x7000</Index><SubIndex>1</SubIndex><BitLen>1</BitLen>"
               "<AdsInfo><AmsAddress><AmsPort>11</AmsPort></AmsAddress><IndexGroup>42</IndexGroup>"
               "<IndexOffset>3238002696</IndexOffset></AdsInfo></Entry></Pdo></SyncMan></Outputs>"
               "</ProcessData>";
    return "<TcBootProject Platform=\"TwinCAT OS (ARMV7-M)\"><InitCmds>" + app + link
        + record(0x03020000, 3, {{0x03022002, payload}}) + "</InitCmds></TcBootProject>";
}

void reject(const std::string& xml, std::string_view reason)
{
    try {
        cx7000::receiver_bindings(xml);
    } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()).ends_with(reason)) return;
        throw;
    }
    throw std::runtime_error("Invalid receiver map was accepted");
}
}

int main()
{
    const auto bindings = cx7000::receiver_bindings(project(16, 16));
    const cx7000::Identity identity{2, 123, 456};
    if (bindings.size() != 2) throw std::runtime_error("Expected two PDO bindings");
    const auto& input = bindings[0];
    const auto& output = bindings[1];
    if (input.output || input.identity != identity || input.station != 1001 || input.index != 0x6000
        || input.subindex != 17 || input.bit_count != 16 || input.image_bit != 16
        || !output.output || output.identity != identity || output.station != 1001 || output.index != 0x7000
        || output.subindex != 1 || output.bit_count != 1 || output.image_bit != 3) {
        throw std::runtime_error("Process image mapping does not match the boot records");
    }
    for (unsigned direct : {1U, 2U}) {
        const auto absolute = cx7000::receiver_bindings(project(16, 16, {}, direct));
        if (absolute.size() != 2 || absolute[0].image_bit != 16 || absolute[1].image_bit != 3
            || absolute[0].extended != (direct == 2) || absolute[1].extended != (direct == 2)) {
            throw std::runtime_error("Absolute PLC image binding was not normalized");
        }
    }
    const auto extended = cx7000::receiver_bindings(project(128, 16, {}, 2));
    if (extended[0].image_bit != 128 || !extended[0].extended) throw std::runtime_error("Extended image retained a 32-bit limit");
    for (const auto type : {0x03010062U, 0x03010068U}) {
        const auto padded = record(type, 99, {{0x03010001, words({1})}}, 16);
        auto xml = project(16, 16);
        xml.insert(xml.find("</InitCmds>"), padded);
        if (cx7000::receiver_bindings(xml).size() != 2) throw std::runtime_error("Known native NOVRAM padding lost boot mappings");
        cx7000::native::Project decoded(xml);
        const auto& item = decoded.objects.back();
        if (item.type != type || item.bytes.size() != 224) throw std::runtime_error("Native NOVRAM raw padding was not retained");
        for (const auto tail : {12U, 20U}) {
            auto bad = project(16, 16); bad.insert(bad.find("</InitCmds>"), record(type, 99, {{0x03010001, words({1})}}, tail));
            reject(bad, "incorrect parameter extent");
        }
        auto bad = project(16, 16); bad.insert(bad.find("</InitCmds>"), record(type, 99, {{0x03010001, words({1})}}, 16, true));
        reject(bad, "incorrect parameter extent");
        bool rejected = false;
        try { cx7000::native::Project invalid(bad); } catch (const std::runtime_error&) { rejected = true; }
        if (!rejected) throw std::runtime_error("Nonzero native NOVRAM padding was accepted");
    }
    auto unrelated_tail = project(16, 16);
    unrelated_tail.insert(unrelated_tail.find("</InitCmds>"), record(0x03000022, 99, {{0x03010001, words({1})}}, 16));
    reject(unrelated_tail, "incorrect parameter extent");
    auto framed = project(16, 16);
    framed.insert(framed.find("</InitCmds>"), record(0x03020001, 77,
        {{0x03021003, words({1})}, {0x03021003, words({2})}}));
    if (cx7000::receiver_bindings(framed).size() != 2) throw std::runtime_error("Repeated native frame parameters lost PLC mappings");
    cx7000::native::Project frame_project(framed);
    const auto& frame_object = frame_project.objects.back();
    if (frame_object.values(0x03021003).size() != 2 || frame_object.parameters.size() != 2) {
        throw std::runtime_error("Native object codec discarded a repeated cyclic frame");
    }
    auto replaced_frames = cx7000::native::replace(frame_object, {}, {{0x03021003,
        {{3,0,0,0}, {4,0,0,0}, {5,0,0,0}}}});
    if (replaced_frames.values(0x03021003).size() != 3 || cx7000::native::word(replaced_frames.bytes,184) != 3) {
        throw std::runtime_error("Native repeated-frame replacement count differs");
    }
    const auto preserved_frames = cx7000::native::replace(frame_object, {{0x03021006, {9,0,0,0}}});
    if (preserved_frames.values(0x03021003).size() != 2 || preserved_frames.parameters.size() != 3) {
        throw std::runtime_error("Replacing another parameter discarded native frames");
    }
    auto invalid_frames = project(16, 16);
    invalid_frames.insert(invalid_frames.find("</InitCmds>"), record(0x03000022, 77,
        {{0x03021003, words({1})}, {0x03021003, words({2})}}));
    reject(invalid_frames, "duplicate object parameter");
    reject(project(17, 16), "unsupported receiver copy instruction");
    reject(project(16, 15), "receiver copy does not bind uniquely to complete PDOs");
    reject(project(16, 16, "unrelated\0"s), "unsupported receiver copy instruction");
}
