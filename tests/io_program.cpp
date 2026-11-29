#include "cx7000/io_program.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {
using namespace cx7000;
namespace fs = std::filesystem;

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
        throw std::runtime_error("Unexpected I/O program rejection: " + std::string(error.what()));
    }
    throw std::runtime_error("Expected I/O program guard: " + std::string(reason));
}

struct TemporaryDirectory {
    TemporaryDirectory()
    {
        std::array<char, 48> pattern{};
        const std::string value = "/tmp/cx7000-io-program-test-XXXXXX";
        std::copy(value.begin(), value.end(), pattern.begin());
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("Cannot create I/O program test directory");
        root = pattern.data();
    }
    ~TemporaryDirectory() { std::error_code ignored; fs::remove_all(root, ignored); }
    fs::path root;
};

std::vector<Channel> channels(unsigned inputs = 2, unsigned outputs = 1)
{
    std::vector<Channel> result;
    for (bool output : {false, true}) {
        for (unsigned i = 0; i < (output ? outputs : inputs); ++i) {
            Channel channel;
            channel.id = std::string(output ? "output." : "input.") + std::to_string(i);
            channel.name = channel.id;
            channel.terminal = "Test digital I/O";
            channel.station = 1;
            channel.type = Type::boolean;
            channel.output = output;
            channel.index = (output ? 0x7000 : 0x6000) + i * 16;
            channel.subindex = 1;
            channel.bit_length = 1;
            result.push_back(channel);
        }
    }
    return result;
}

View confirmed_view()
{
    Bus bus;
    // This loopback target is deliberately not a controller. Guarded actions
    // must fail for the expected reason before attempting an ADS connection.
    bus.controller = {"127.0.0.2", "1.2.3.4.5.6", "Test controller"};
    bus.master_net_id = "1.2.3.4.2.1";
    bus.local_net_id = "192.0.2.10.1.1";
    bus.physical_count = 1;
    bus.configured = {{1, 1001, {2, 123, 456}, 0, 8, "Test digital I/O"}};
    Gateway gateway(false);
    gateway.preview(bus, channels());
    return gateway.view();
}

void guarded_actions(const View& view, std::string_view reason, const fs::path& workspace, bool upload = true)
{
    IoProgram program(workspace);
    const auto before = program.status(view);
    check(!before.can_compile && !before.can_upload, "Invalid scan enabled an I/O program action");
    check(before.build_id.empty(), "Invalid scan reported an existing build");
    reject([&] { program.compile(view); }, reason);
    check(!fs::exists(workspace), "Rejected compilation created a project directory");
    if (upload) {
        Gateway gateway(false);
        gateway.preview(view.bus, view.channels, view.simulated);
        reject([&] { program.upload(gateway); }, reason);
        check(!gateway.view().active, "Rejected upload activated the gateway");
        check(!fs::exists(workspace), "Rejected upload created a project directory");
    }
    const auto after = program.status(confirmed_view());
    check(after.can_compile && !after.can_upload && after.phase == "idle",
          "Rejected precondition poisoned the next valid scan or enabled an upload");
}

void tests()
{
    TemporaryDirectory directory;
    const auto workspace = directory.root / "projects";
    const auto valid = confirmed_view();
    IoProgram program(workspace);
    const auto ready_to_compile = program.status(valid);
    check(ready_to_compile.can_compile && !ready_to_compile.can_upload && ready_to_compile.phase == "idle",
          "A confirmed inactive scan did not offer compilation exclusively");
    check(ready_to_compile.inputs == 2 && ready_to_compile.outputs == 1, "Status lost the scan channel counts");
    Gateway gateway(false);
    gateway.preview(valid.bus, valid.channels);
    reject([&] { program.upload(gateway); }, "Zuerst die aktuelle I/O-Konfiguration kompilieren");
    check(!fs::exists(workspace), "Upload without a compile created a workspace");

    Gateway simulator(true);
    guarded_actions(simulator.view(), "CX7000 auswählen", workspace);
    auto invalid = valid;
    invalid.bus.controller.net_id.clear();
    guarded_actions(invalid, "CX7000 auswählen", workspace);
    invalid = valid;
    invalid.bus.physical_count.reset();
    guarded_actions(invalid, "bestätigter physischer E-Bus-Scan", workspace);
    invalid = valid;
    invalid.bus.physical_count = 2;
    guarded_actions(invalid, "bestätigter physischer E-Bus-Scan", workspace);
    invalid = valid;
    invalid.bus.local_net_id.clear();
    guarded_actions(invalid, "bestätigter physischer E-Bus-Scan", workspace);
    invalid = valid;
    invalid.channels.clear();
    guarded_actions(invalid, "keine I/O-Kanäle", workspace);
    invalid = valid;
    invalid.channels = channels(33, 1);
    check(program.status(invalid).can_compile, "Extended inputs retained the old 32-bit limit");
    invalid = valid;
    invalid.channels = channels(1, 33);
    check(program.status(invalid).can_compile, "Extended outputs retained the old 32-bit limit");
    invalid = valid;
    invalid.channels.front().type = Type::u16;
    invalid.channels.front().bit_length = 16;
    check(program.status(invalid).can_compile, "Numeric channels were rejected before compilation");
    invalid = valid;
    invalid.channels.front().bit_length = 2;
    guarded_actions(invalid, "PDO bit width", workspace);
    invalid = valid;
    invalid.channels = channels(8193, 1);
    for (auto& channel : invalid.channels) {
        if (!channel.output) { channel.type = Type::u64; channel.bit_length = 64; }
    }
    guarded_actions(invalid, "64 KiB per direction", workspace);

    // A public Gateway can become hardware-active only by connecting to a
    // controller. Exercise the shared active-view guard directly without one.
    invalid = valid;
    invalid.active = true;
    guarded_actions(invalid, "aktive Konfiguration deaktivieren", workspace, false);
    simulator.activate();
    reject([&] { program.upload(simulator); }, "CX7000 auswählen");
    check(simulator.view().active && !fs::exists(workspace), "Rejected upload changed an active simulator");
}
}

int main()
{
    try { tests(); }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
