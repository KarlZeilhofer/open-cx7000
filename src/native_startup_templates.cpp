#include "cx7000/native_startup_templates.hpp"
#include "native_objects.hpp"

#include <set>

namespace cx7000 {
namespace {
using namespace native;
[[noreturn]] void invalid(const char* message) { throw std::runtime_error(std::string("Native startup templates: ") + message); }
struct Source {
    const NativeBytes* bytes;
    std::vector<NativeStartupCommand> commands;
    std::vector<NativeBytes> tail;
    bool mailbox{}, dc{}, input{}, output{};
};
bool process_sm(const NativeStartupCommand& c)
{
    return c.comment.starts_with("set sm ") && (c.comment.ends_with("(inputs)") || c.comment.ends_with("(outputs)"));
}
bool process_fmmu(const NativeStartupCommand& c)
{
    return c.comment.starts_with("set fmmu ") && (c.comment.ends_with("(inputs)") || c.comment.ends_with("(outputs)"));
}
bool mailbox_command(const NativeStartupCommand& c)
{
    return c.comment == "clear sm 0/1 (mailbox out/in)"
        || c.comment.ends_with("(mailbox out)") || c.comment.ends_with("(mailbox in)")
        || c.comment.ends_with("(bootstrap out)") || c.comment.ends_with("(bootstrap in)")
        || c.comment.ends_with("(mailbox state)");
}
bool dc_command(const NativeStartupCommand& c)
{
    return ((c.comment == "clear DC activation" || c.comment == "set DC activation") && c.register_address == 0x980)
        || (c.comment == "set DC cycle time" && c.register_address == 0x9a0)
        || (c.comment == "set DC start time" && c.register_address == 0x990)
        || (c.comment == "set DC latch0 cfg" && c.register_address == 0x9a8);
}
bool common(const NativeStartupCommand& c)
{
    if (c.comment == "check vendor id" || c.comment == "check product code" || c.comment == "check revision number (lo word)")
        return c.register_address == 0x502 || c.register_address == 0x508;
    if (c.comment == "set physical address") return c.register_address == 0x10 && c.data.size() == 2;
    if (c.comment == "assign EEPROM to ECAT" || c.comment == "assign EEPROM to PDI" || c.comment == "assign EEPROM back to ECAT")
        return c.register_address == 0x500 && c.data.size() == 1;
    for (const std::string_view state : {"INIT", "PREOP", "BOOT", "SAFEOP", "OP"}) {
        if (c.comment == "set device state to " + std::string(state)) return c.register_address == 0x120 && c.data.size() == 2;
        if (c.comment == "check device state for " + std::string(state)) return c.register_address == 0x130;
    }
    return false;
}
Source inspect(const NativeBytes& bytes)
{
    Source source{&bytes, read_native_startup(bytes), {}};
    std::set<unsigned> kinds;
    for (auto at = std::size_t(word(bytes, 4)); at < bytes.size();) {
        const auto size = word(bytes, at), kind = word(bytes, at + 4);
        if (size < 8 || size > bytes.size() - at || !kinds.insert(kind).second) invalid("invalid or duplicate extension");
        if (kind == 1) source.mailbox = true;
        else if (kind == 2) { if (size != 56) invalid("unsupported DC extension size"); source.dc = true; }
        else if (kind == 13) { if (size != 24) invalid("unsupported vendor identity extension size"); }
        else if (kind == 4 || kind == 6 || kind == 10 || kind == 8) {
            if ((kind == 4 && size != 12) || (kind == 6 && size != 40) || (kind == 10 && size != 44))
                invalid("unsupported platform extension size");
            const auto data = part(bytes, at, size); source.tail.emplace_back(data.begin(), data.end());
        } else invalid("unsupported terminal extension");
        at += size;
    }
    if (source.tail.size() != 4 || word(source.tail[0], 4) != 4 || word(source.tail[1], 4) != 6
        || word(source.tail[2], 4) != 10 || word(source.tail[3], 4) != 8) invalid("unsupported platform extension order");
    for (const auto& c : source.commands) {
        if (process_sm(c)) {
            if (c.data.size() != 8 || c.register_address < 0x800 || c.register_address >= 0x880) invalid("invalid process SM sample");
            source.output |= c.comment.ends_with("(outputs)"); source.input |= c.comment.ends_with("(inputs)");
        }
        if (process_fmmu(c) && (c.data.size() != 16 || c.register_address < 0x600 || c.register_address >= 0x700))
            invalid("invalid process FMMU sample");
        if (c.comment.starts_with("clear fmmu ") && (c.data != NativeBytes(16) || c.register_address < 0x600
            || c.register_address >= 0x700 || c.register_address % 16 || c.flags)) invalid("invalid FMMU reset sample");
        if (dc_command(c)) { source.dc = true; continue; }
        if (common(c) || process_sm(c) || process_fmmu(c) || mailbox_command(c)
            || c.comment == "clear sms" || c.comment == "clear output sm" || c.comment.starts_with("clear fmmu ")) continue;
        invalid("unrecognized terminal-specific startup command");
    }
    return source;
}
NativeBytes derive(const Source& source, bool output)
{
    const auto& all = source.commands;
    const auto find = [&](const auto& predicate, const char* reason) -> NativeStartupCommand {
        const auto found = std::find_if(all.begin(), all.end(), predicate);
        if (found == all.end()) invalid(reason);
        return *found;
    };
    const auto named = [&](std::string_view name) {
        return find([&](const auto& c) { return c.comment == name; }, "missing generic startup framing");
    };
    const auto physical = word(*source.bytes, 0x3a, 2), automatic = word(*source.bytes, 0x38, 2);
    auto clear = named("clear sms");
    if (clear.data.empty() || clear.data.size() % 8 || clear.register_address < 0x800 || clear.register_address >= 0x880)
        invalid("invalid process reset framing");
    clear.station = physical; clear.register_address = 0x800; clear.data.assign(8, 0);
    clear.command_flags = 0xa9; clear.command = 1; clear.address_field = 0xffff;
    clear.flags = 0; clear.expected.clear(); clear.mask.clear();
    auto sm = find([](const auto& c) { return process_sm(c) || (mailbox_command(c) && c.data.size() == 8); }, "missing SM sample");
    sm.station = physical; sm.register_address = 0x800; sm.command_flags = output ? 16 : 2;
    sm.command = 0; sm.address_field = 1; sm.flags = 0; sm.expected.clear(); sm.mask.clear(); sm.data.assign(8, 0);
    sm.comment = output ? "set sm 0 (outputs)" : "set sm 0 (inputs)";
    auto fmmu = find([](const auto& c) { return process_fmmu(c) || (c.comment.ends_with("(mailbox state)") && c.data.size() == 16); }, "missing FMMU sample");
    fmmu.station = physical; fmmu.register_address = 0x600; fmmu.command_flags = 2; fmmu.command = 0;
    fmmu.address_field = 1; fmmu.flags = 0; fmmu.expected.clear(); fmmu.mask.clear(); fmmu.data.assign(16, 0);
    fmmu.comment = output ? "set fmmu 0 (outputs)" : "set fmmu 0 (inputs)";
    auto clear_fmmu = find([](const auto& c) { return c.comment.starts_with("clear fmmu "); }, "missing FMMU reset framing");
    clear_fmmu.station = physical; clear_fmmu.register_address = 0x600; clear_fmmu.command_flags = 0xa8;
    clear_fmmu.command = 1; clear_fmmu.address_field = 0xffff; clear_fmmu.flags = 0;
    clear_fmmu.expected.clear(); clear_fmmu.mask.clear(); clear_fmmu.data.assign(16, 0); clear_fmmu.comment = "clear fmmu 0";
    std::vector<NativeStartupCommand> commands;
    bool inserted = false, reset = false, safe = false;
    for (auto c : all) {
        if (dc_command(c)) continue;
        if (mailbox_command(c) || process_sm(c) || process_fmmu(c) || c.comment == "clear output sm") continue;
        if (c.comment == "clear sms") {
            if (inserted || safe) invalid("ambiguous process initialization order");
            commands.push_back(clear);
            if (output) { auto off = sm; off.command_flags = 0x40; off.address_field = 0xffff; off.comment = "clear output sm"; commands.push_back(off); }
            commands.push_back(sm); commands.push_back(fmmu); inserted = true; continue;
        }
        if (c.comment.starts_with("clear fmmu ")) {
            if (!safe) invalid("FMMU reset precedes SAFEOP framing");
            if (!reset) commands.push_back(clear_fmmu);
            reset = true; continue;
        }
        if (!common(c)) invalid("unsupported generic startup command");
        if (c.comment == "set device state to SAFEOP") {
            if (!inserted) invalid("SAFEOP precedes process initialization");
            safe = true;
        }
        if (c.register_address == 0x120) c.data[0] &= ~0x10U;
        commands.push_back(std::move(c));
    }
    if (!inserted || !reset || !safe) invalid("incomplete generic process state framing");
    // Some valid references omit a revision check. Supply the standard SII
    // revision-word request/read from the existing product-check framing.
    const auto revision = std::count_if(commands.begin(), commands.end(), [](const auto& c) { return c.comment == "check revision number (lo word)"; });
    if (!revision) {
        auto request = find([](const auto& c) { return c.comment == "check product code" && c.register_address == 0x502; }, "missing EEPROM product request");
        auto read = find([](const auto& c) { return c.comment == "check product code" && c.register_address == 0x508; }, "missing EEPROM product comparison");
        if (request.data.size() != 6 || read.data.size() != 4 || read.expected.size() != 4 || !(read.flags & 4)) invalid("unsupported EEPROM identity framing");
        request.station = read.station = automatic; request.comment = read.comment = "check revision number (lo word)";
        patch(request.data, 2, 0x0c); read.flags = (read.flags & 0xff) | 0x500;
        read.data.assign(2, 0); read.expected.assign(2, 0); read.mask.clear();
        patch(read.expected, 0, word(*source.bytes, 0x30) & 0xffff, 2);
        const auto address = std::find_if(commands.begin(), commands.end(), [](const auto& c) { return c.comment == "set physical address"; });
        if (address == commands.end()) invalid("missing physical station initialization");
        const auto index = std::size_t(address - commands.begin());
        commands.insert(commands.begin() + index, {request, read});
    } else if (revision != 2) invalid("incomplete revision comparison framing");
    NativeBytes base(source.bytes->begin(), source.bytes->begin() + 104);
    patch(base, 4, 104); patch(base, 0x42, 0, 2); patch(base, 0x44, 0); patch(base, 0x3c, 1, 2);
    patch(base, 0x3e, (word(base, 0x3e, 2) & ~0x200U) | (output ? 0x200 : 0), 2);
    for (const auto& extension : source.tail) base.insert(base.end(), extension.begin(), extension.end());
    patch(base, 0, base.size());
    return replace_native_startup(base, commands);
}
}
NativeStartupTemplates derive_native_startup_templates(std::span<const NativeBytes> payloads)
{
    if (payloads.empty()) invalid("reference contains no slave startup records");
    std::vector<Source> sources;
    for (const auto& payload : payloads) sources.push_back(inspect(payload));
    const auto choose = [&](bool output) -> const Source& {
        for (const auto& s : sources) if (!s.mailbox && !s.dc && (output ? s.output : s.input)) return s;
        for (const auto& s : sources) if (output ? s.output : s.input) return s;
        return sources.front();
    };
    return {derive(choose(false), false), derive(choose(true), true)};
}

NativeBytes standard_native_input_startup()
{
    constexpr unsigned automatic = 0, station = 1001, process_image = 0x03040020;
    constexpr unsigned product = 0x03ec3052, revision = 0x00120000;
    const std::string_view name = "EL1004";
    NativeBytes payload(104);
    std::copy(name.begin(), name.end(), payload.begin() + 8);
    patch(payload, 4, payload.size());
    patch(payload, 0x28, 2);
    patch(payload, 0x2c, product);
    patch(payload, 0x30, revision);
    patch(payload, 0x3a, station, 2);
    patch(payload, 0x3c, 1, 2);
    patch(payload, 0x3e, 0x04c4, 2);
    patch(payload, 0x40, payload.size(), 2);
    patch(payload, 0x48, 6, 2);
    patch(payload, 0x52, 1, 2);
    patch(payload, 0x54, 0x8000000c);
    for (const auto offset : {0x5c, 0x5e, 0x60}) patch(payload, offset, 1000, 2);
    patch(payload, 0x62, 0x33, 2);

    // Process frame reference, label, and the synthetic input window.
    append(payload, 12); append(payload, 4); append(payload, 0x01000000);
    append(payload, 40); append(payload, 6);
    payload.insert(payload.end(), name.begin(), name.end());
    payload.resize(payload.size() + 32 - name.size());
    NativeBytes process(44);
    patch(process, 0, process.size()); patch(process, 4, 10);
    patch(process, 8, process_image); patch(process, 12, 41); patch(process, 16, 41);
    patch(process, 22, 1, 2); patch(process, 24, 0x2f90);
    patch(process, 32, 0x00010004); patch(process, 36, 0x0638);
    payload.insert(payload.end(), process.begin(), process.end());
    constexpr std::string_view description = "<ProcessData></ProcessData>";
    append(payload, 8 + description.size()); append(payload, 8);
    payload.insert(payload.end(), description.begin(), description.end());
    patch(payload, 0, payload.size());

    std::vector<NativeStartupCommand> commands;
    const auto command = [&](std::string comment, unsigned transition, unsigned address, unsigned reg, unsigned command_flags,
                             unsigned op, unsigned expected_wkc, unsigned flags, unsigned deadline, NativeBytes data,
                             NativeBytes expected = {}, NativeBytes mask = {}, unsigned retries = 3) {
        commands.push_back({transition, address, reg, 0, command_flags, op, expected_wkc, flags, deadline, retries, 0,
                            std::move(data), std::move(expected), std::move(mask), std::move(comment)});
    };
    const auto set = [&](std::string state, unsigned value, unsigned transition, unsigned address,
                         unsigned flags, unsigned op, unsigned wkc, unsigned timeout, unsigned retries = 3) {
        command("set device state to " + state, transition, address, 0x0120, flags, op, wkc, 1, timeout,
                {static_cast<std::uint8_t>(value), 0}, {}, {}, retries);
    };
    const auto check = [&](std::string state, unsigned value, unsigned transition, unsigned address, unsigned command_flags,
                           unsigned op, unsigned wkc, unsigned flags, unsigned timeout, std::size_t length, unsigned mask) {
        NativeBytes expected(length), bits(length);
        expected[0] = value;
        bits[0] = mask;
        command("check device state for " + state, transition, address, 0x0130, command_flags, op, wkc, flags,
                timeout, NativeBytes(length), std::move(expected), std::move(bits));
    };
    set("INIT", 1, 2, automatic, 0x24, 5, 0xffff, 5000);
    check("INIT", 1, 1, automatic, 0x24, 1, 0xffff, 0x0d, 5000, 2, 0x0f);
    check("INIT", 1, 1, automatic, 0, 4, 0xffff, 0x0d, 10000, 2, 0x0f);
    set("INIT", 1, 2, automatic, 1, 2, 1, 3000);
    check("INIT", 1, 1, automatic, 1, 2, 1, 0x0d, 3000, 2, 0x0f);
    command("assign EEPROM to ECAT", 2, automatic, 0x0500, 1, 0, 1, 1, 0, {0});
    const auto identity = [&](std::string label, unsigned word_offset, unsigned value, unsigned width, unsigned flags) {
        NativeBytes expected;
        append(expected, value, width);
        command(label, 2, automatic, 0x0502, 1, 0, 1, 0, 0,
                {0, 1, static_cast<std::uint8_t>(word_offset), 0, 0, 0});
        command(std::move(label), 1, automatic, 0x0508, 1, 0, 1, flags, 100, NativeBytes(width), expected);
    };
    identity("check vendor id", 8, 2, 4, 0x105);
    identity("check product code", 10, product, 4, 0x205);
    identity("check revision number (lo word)", 12, revision & 0xffff, 2, 0x505);
    command("set physical address", 2, automatic, 0x0010, 1, 2, 1, 1, 0, {0xe9, 3});
    set("PREOP", 2, 5, station, 0x88, 0, 0xffff, 200, 300);
    command("clear sms", 5, station, 0x0800, 0xa9, 1, 0xffff, 0, 0, NativeBytes(8));
    command("set sm 0 (inputs)", 5, station, 0x0800, 2, 0, 1, 0, 0, NativeBytes(8));
    command("set fmmu 0 (inputs)", 5, station, 0x0600, 2, 0, 1, 0, 0, NativeBytes(16));
    set("SAFEOP", 4, 5, station, 0x40, 0, 0xffff, 200);
    command("clear fmmu 0", 5, station, 0x0600, 0xa8, 1, 0xffff, 0, 0, NativeBytes(16));
    check("PREOP", 2, 4, station, 0x88, 0, 0xffff, 0x0d, 5000, 6, 0x0f);
    command("assign EEPROM to PDI", 5, station, 0x0500, 1, 2, 1, 1, 0, {1});
    command("assign EEPROM back to ECAT", 2, automatic, 0x0500, 0, 8, 0xffff, 1, 0, {0});
    set("PREOP", 2, 5, station, 1, 0, 1, 3000, 300);
    check("PREOP", 2, 4, station, 1, 0, 1, 0x1d, 3000, 6, 0x1f);
    command("assign EEPROM back to ECAT", 2, automatic, 0x0500, 1, 4, 0xffff, 1, 0, {0});
    set("BOOT", 3, 5, station, 0, 2, 1, 3000);
    check("BOOT", 3, 4, station, 0, 2, 1, 0x0d, 3000, 6, 0x1f);
    set("SAFEOP", 4, 5, station, 2, 0, 1, 10000);
    check("SAFEOP", 4, 4, station, 2, 0, 1, 0x1d, 10000, 6, 0x1f);
    check("SAFEOP", 4, 4, station, 0x40, 0, 0xffff, 0x0d, 200, 6, 0x0f);
    set("OP", 8, 5, station, 0x10, 0, 1, 10000);
    check("OP", 8, 4, station, 0x10, 0, 1, 0x91d, 10000, 6, 0x1f);
    return replace_native_startup(payload, commands);
}
}
