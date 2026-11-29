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
}
