#include <cx7000/native_startup_templates.hpp>
#include "../src/native_objects.hpp"

#include <fstream>
#include <iostream>
#include <iterator>

namespace {
using namespace cx7000;
using namespace cx7000::native;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class F> void rejects(F fn, const char* reason)
{
    bool rejected = false; try { fn(); } catch (const std::exception&) { rejected = true; }
    check(rejected, reason);
}
NativeBytes extension(unsigned kind, unsigned size)
{
    NativeBytes bytes(size, 0); patch(bytes, 0, size); patch(bytes, 4, kind); return bytes;
}
NativeBytes seed(bool mailbox, bool output, bool revision = true, bool dc = false)
{
    NativeBytes bytes(104, 0); patch(bytes, 4, 104); patch(bytes, 0x40, 104, 2);
    patch(bytes, 0x38, 0xffff, 2); patch(bytes, 0x3a, 1002, 2); patch(bytes, 0x30, 0x12340056);
    patch(bytes, 0x3c, mailbox ? 2 : 1, 2); patch(bytes, 0x3e, output ? 0x6c4 : 0x4c4, 2);
    for (const auto kind : {4U, 1U, 2U, 6U, 13U, 10U, 8U}) {
        if ((kind == 1 || kind == 13) && !mailbox) continue;
        if (kind == 2 && !dc) continue;
        const auto size = kind == 4 ? 12 : kind == 1 ? 86 : kind == 2 ? 56 : kind == 6 ? 40 : kind == 13 ? 24 : kind == 10 ? 44 : 8;
        const auto ext = extension(kind, size); bytes.insert(bytes.end(), ext.begin(), ext.end());
    }
    patch(bytes, 0, bytes.size());
    std::vector<NativeStartupCommand> commands;
    const auto add = [&](std::string name, unsigned reg, unsigned count, unsigned flags = 2) -> NativeStartupCommand& {
        NativeStartupCommand c; c.transition = 5; c.station = 1002; c.register_address = reg;
        c.command_flags = flags; c.address_field = 1; c.retries = 3; c.comment = std::move(name); c.data.assign(count, 0);
        commands.push_back(c); return commands.back();
    };
    for (const auto* name : {"check vendor id", "check product code"}) {
        auto& request = add(name, 0x502, 6, 1); request.station = 0xffff; request.data = {0, 1, 10, 0, 0, 0};
        auto& read = add(name, 0x508, 4, 1); read.station = 0xffff; read.flags = 0x205; read.expected.assign(4, 0);
    }
    if (revision) {
        add("check revision number (lo word)", 0x502, 6, 1);
        auto& read = add("check revision number (lo word)", 0x508, 2, 1); read.flags = 0x505; read.expected.assign(2, 0);
    }
    add("set physical address", 0x10, 2, 1).data = {0xea, 3};
    add("set device state to INIT", 0x120, 2).data = {mailbox ? std::uint8_t(0x11) : std::uint8_t(1), 0};
    if (mailbox) {
        add("clear sm 0/1 (mailbox out/in)", 0x800, 16);
        add("set sm 0 (mailbox out)", 0x800, 8); add("set sm 1 (mailbox in)", 0x808, 8);
        add("set sm 0 (bootstrap out)", 0x800, 8); add("set sm 1 (bootstrap in)", 0x808, 8);
    }
    add("set device state to PREOP", 0x120, 2).data = {mailbox ? std::uint8_t(0x12) : std::uint8_t(2), 0};
    if (dc) {
        add("clear DC activation", 0x980, 2); add("set DC cycle time", 0x9a0, 8);
        add("set DC start time", 0x990, 8); add("set DC activation", 0x980, 2); add("set DC latch0 cfg", 0x9a8, 2);
    }
    add("clear sms", mailbox ? 0x810 : 0x800, 16, 0xa9).command = 1;
    add(output ? "set sm 2 (outputs)" : "set sm 3 (inputs)", mailbox ? 0x818 : 0x800, 8, output ? 16 : 2);
    add(output ? "set fmmu 1 (outputs)" : "set fmmu 1 (inputs)", 0x610, 16);
    if (mailbox) add("set fmmu 2 (mailbox state)", 0x620, 16);
    add("set device state to SAFEOP", 0x120, 2).data = {4, 0};
    add("clear fmmu 0", 0x600, 16, 0xa8).command = 1;
    if (mailbox) add("clear fmmu 2", 0x620, 16, 0x24).command = 5;
    add("set device state to BOOT", 0x120, 2).data = {mailbox ? std::uint8_t(0x13) : std::uint8_t(3), 0};
    add("set device state to OP", 0x120, 2).data = {8, 0};
    return replace_native_startup(bytes, commands);
}
void validate(const NativeStartupTemplates& templates)
{
    for (const bool output : {false, true}) {
        const auto& payload = output ? templates.output : templates.input;
        check(word(payload, 0) == payload.size() && word(payload, 0x3c, 2) == 1,
              "Template descriptor/mailbox count was not normalized");
        check(bool(word(payload, 0x3e, 2) & 0x200) == output, "Active-output header bit does not match template direction");
        unsigned count = 0;
        for (auto at = word(payload, 4); at < payload.size(); at += word(payload, at)) {
            constexpr unsigned kinds[]{4, 6, 10, 8};
            check(count < 4 && word(payload, at + 4) == kinds[count++], "Mailbox/DC/vendor extension leaked into platform framing");
        }
        check(count == 4, "Missing generic platform extension");
        bool sm = false, fmmu = false, off = false;
        unsigned revisions = 0;
        for (const auto& c : read_native_startup(payload)) {
            check(c.comment.find("mailbox") == std::string::npos && c.comment.find("bootstrap") == std::string::npos
                && c.comment.find("DC") == std::string::npos, "Specialized startup command leaked into template");
            if (c.register_address == 0x120) check(!(c.data[0] & 0x10), "Mailbox state flag remained in generic state request");
            if (c.comment == "check revision number (lo word)") ++revisions;
            if (c.comment == (output ? "set sm 0 (outputs)" : "set sm 0 (inputs)")) {
                check(c.command_flags == (output ? 16 : 2) && c.command == 0 && c.data.size() == 8, "Wrong SM transition sample"); sm = true;
            }
            if (c.comment == (output ? "set fmmu 0 (outputs)" : "set fmmu 0 (inputs)")) {
                check(c.command_flags == 2 && c.command == 0 && c.data.size() == 16, "Wrong FMMU transition sample"); fmmu = true;
            }
            if (c.comment == "clear output sm") {
                check(c.command_flags == 0x40 && c.command == 0 && c.address_field == 0xffff && c.data == NativeBytes(8),
                      "Wrong output disable sample"); off = true;
            }
        }
        check(sm && fmmu && off == output && revisions == 2, "Incomplete process/revision framing");
    }
    NativeProfile profile;
    profile.identity = {2, 123, 456}; profile.model = "GenericTerminal"; profile.physics = "KK"; profile.revision_check = "LW_EQ";
    profile.sync_managers = {{0, "Outputs", 0x1100, 0x24, 2, 16, true, true, {}},
                             {1, "Inputs", 0x1180, 0x20, 2, 16, true, false, {}}};
    profile.fmmus = {{0, "Outputs", false}, {1, "Inputs", false}};
    const auto regions = native_process_map(std::span{&profile, 1});
    const auto composed = synthesize_native_profile(templates.input, templates.output, profile, regions);
    const auto commands = read_native_startup(composed);
    check(std::any_of(commands.begin(), commands.end(), [](const auto& c) {
        return c.comment == "set sm 0 (outputs)" && c.data[2] == 2 && c.command_flags == 16;
    }), "Derived framing could not synthesize output SM configuration");
}
void synthetic()
{
    for (const auto& source : {seed(false, false), seed(false, true, false), seed(true, false), seed(true, false, true, true)}) {
        const auto original = source;
        const auto templates = derive_native_startup_templates(std::span{&source, 1});
        validate(templates);
        for (const auto* result : {&templates.input, &templates.output}) {
            for (unsigned i = 8; i < 104; ++i) {
                if ((i >= 0x3c && i < 0x40) || (i >= 0x42 && i < 0x48)) continue;
                check((*result)[i] == source[i], "Derivation changed unrelated platform header bytes");
            }
        }
        check(source == original, "Derivation mutated its reference payload");
    }
    rejects([] { derive_native_startup_templates({}); }, "Empty reference was accepted");
    auto source = seed(true, false);
    source.pop_back(); rejects([&] { derive_native_startup_templates(std::span{&source, 1}); }, "Truncated reference was accepted");
    source = seed(true, false);
    auto commands = read_native_startup(source);
    auto unknown = commands.back(); unknown.comment = "unrecognized device initialization"; unknown.register_address = 0x9b0;
    commands.push_back(unknown); source = replace_native_startup(source, commands);
    rejects([&] { derive_native_startup_templates(std::span{&source, 1}); }, "Unknown DC-region command was silently discarded");
    source = seed(true, false); auto at = word(source, 4); patch(source, at + 4, 99);
    rejects([&] { derive_native_startup_templates(std::span{&source, 1}); }, "Unknown extension was silently discarded");
    source = seed(true, false); commands = read_native_startup(source);
    commands.erase(std::remove_if(commands.begin(), commands.end(), [](const auto& c) { return c.comment == "clear sms"; }), commands.end());
    source = replace_native_startup(source, commands);
    rejects([&] { derive_native_startup_templates(std::span{&source, 1}); }, "Missing process reset framing was accepted");
}
}
int main(int argc, char** argv)
{
    try {
        synthetic();
        // Optional private offline compiler fixtures; never controller access.
        for (int i = 1; i < argc; ++i) {
            std::ifstream file(argv[i], std::ios::binary); NativeBytes bytes{std::istreambuf_iterator<char>(file), {}};
            check(!bytes.empty(), "Missing private startup fixture");
            validate(derive_native_startup_templates(std::span{&bytes, 1}));
        }
        std::cout << "Startup template derivation and analog-only fallback tests passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
