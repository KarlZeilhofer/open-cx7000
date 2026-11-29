#include "cx7000/modbus.hpp"
#include "cx7000/boot_map.hpp"
#include "cx7000/output_frame.hpp"
#include <array>
#include <chrono>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <limits>
#include <mutex>
#include <netinet/in.h>
#include <stdexcept>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace cx7000;
using namespace std::chrono_literals;

void require(bool ok, const char* failure)
{
    if (!ok) throw std::runtime_error(failure);
}

void watchdog()
{
    OutputWatchdog watchdog;
    constexpr auto limit = std::numeric_limits<std::uint32_t>::max();
    const auto start = limit - 49;
    require(!watchdog.live(start), "controller should start with outputs disabled");
    require(!watchdog.accept(0, 100, start), "invalid sequence zero accepted");
    require(!watchdog.accept(1, 99, start), "timeout below range accepted");
    require(!watchdog.accept(1, max_watchdog_ms + 1, start), "timeout above range accepted");
    require(watchdog.accept(limit - 1, 100, start), "first valid image rejected");
    require(!watchdog.accept(limit - 1, 100, 10), "duplicate sequence renewed the deadline");
    require(!watchdog.accept(limit - 2, 100, 20), "old sequence renewed the deadline");
    require(watchdog.live(49), "milliseconds rollover shortened the deadline");
    require(!watchdog.live(50), "deadline was not enforced after milliseconds rollover");
    require(!watchdog.live(start + 1), "expired outputs revived after a full clock wrap");
    require(watchdog.accept(limit, 100, 51), "new image after timeout rejected");
    require(watchdog.accept(1, max_watchdog_ms, 100), "sequence rollover rejected");
    require(watchdog.live(100 + max_watchdog_ms - 1), "maximum timeout expired early");
    require(!watchdog.live(100 + max_watchdog_ms), "maximum timeout not enforced");
}

void simulator()
{
    Gateway gateway(true);
    gateway.activate();
    gateway.timeout(100ms);
    const auto input = std::array<std::uint8_t, 5>{2, 0, 0, 0, 1};
    const auto outputs = std::array<std::uint8_t, 5>{1, 0, 0, 0, 2};
    const auto set = std::array<std::uint8_t, 7>{15, 0, 0, 0, 2, 1, 3};
    const auto read = [&](const auto& pdu) { return modbus_response(gateway, 1, pdu).at(2); };
    require(modbus_response(gateway, 1, set).size() == 5, "multiple coils not accepted");
    require(read(outputs) == 0, "output changed before next image");
    const auto start = Gateway::Clock::now();
    gateway.cycle(start);
    require(read(outputs) == 3 && read(input) == 1, "whole image/loopback not applied");
    gateway.set_override_enabled("onboard.do.1", true);
    gateway.set_override_value("onboard.do.1", "ON");
    gateway.cycle(start + 50ms);
    require(read(outputs) == 3, "unexpired Modbus value changed");
    gateway.cycle(start + 100ms);
    require(read(outputs) == 1 && read(input) == 1, "expired Modbus value kept or override lost");
    gateway.set_simulated_link(false);
    gateway.cycle(start + 199ms);
    require(read(input) == 1, "controller timed out early during link interruption");
    gateway.cycle(start + 200ms);
    require(read(outputs) == 0 && read(input) == 0, "controller watchdog did not clear all channels");
    gateway.set_simulated_link(true);
    gateway.cycle(start + 250ms);
    require(read(outputs) == 1 && read(input) == 1, "reconnect did not resume the current image");
    gateway.set_override_enabled("onboard.do.1", false);
    gateway.cycle(start + 300ms);
    require(read(outputs) == 0 && read(input) == 0, "released override not cleared");
    bool rejected = false;
    try {
        gateway.set_override_value("onboard.do.1", "OFF");
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "manual value changed while override was off");
    gateway.set_override_enabled("onboard.do.1", true);
    gateway.cycle(start + 350ms);
    require(read(input) == 1, "the configured manual value was lost after toggling override");
    require(modbus_response(gateway, 2, input).at(1) == 11, "wrong unit was accepted");
    gateway.rename("onboard.di.1", "I1 Rückführung");
    const auto json = export_json(gateway.view(), "127.0.0.1", 1502);
    require(json.starts_with("{\n  \"schema_version\": 1,\n") && json.ends_with("}\n"),
            "JSON export is not consistently indented");
    require(json.find("I1 Rückführung") != std::string::npos,
            "renamed input missing in configuration");
    require(format_value(Type::u64, parse_value(Type::u64, "18446744073709551615")) == "18446744073709551615",
            "uint64 value did not round trip");
}

void numeric_override()
{
    Gateway gateway(true);
    auto preview = gateway.view();
    Channel output;
    output.id = "test.analog.output";
    output.name = "Analog output";
    output.type = Type::i16;
    output.output = true;
    preview.channels.push_back(output);
    gateway.preview(preview.bus, preview.channels, true);
    gateway.activate();
    gateway.set_override_enabled(output.id, true);
    gateway.set_override_value(output.id, "-11");
    gateway.cycle();
    const auto raw = gateway.read(Area::holding, 0, 1).at(0);
    require(format_value(output.type, raw) == "-11", "signed analog override changed value");
    gateway.set_override_enabled(output.id, false);
    gateway.cycle();
    require(gateway.read(Area::holding, 0, 1).at(0) == 0, "analog override failed to release");
}

using Bytes = std::vector<std::uint8_t>;

void append(Bytes& bytes, unsigned value, unsigned width = 4)
{
    for (unsigned i = 0; i < width; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

unsigned little(const Bytes& bytes, std::size_t offset, unsigned width = 4)
{
    require(offset + width <= bytes.size(), "Truncated fake ADS packet");
    unsigned result = 0;
    for (unsigned i = 0; i < width; ++i) result |= unsigned(bytes[offset + i]) << (8 * i);
    return result;
}

std::string words(std::initializer_list<unsigned> values)
{
    Bytes bytes;
    for (auto value : values) append(bytes, value);
    return {bytes.begin(), bytes.end()};
}

std::string object(unsigned type, unsigned id, std::initializer_list<std::pair<unsigned, std::string>> parameters)
{
    std::string fields;
    for (const auto& [key, value] : parameters) {
        fields += words({0, key, static_cast<unsigned>(value.size())}) + value;
        fields.resize((fields.size() + 3) & ~std::size_t(3), '\0');
    }
    const auto raw = words({type, 0, 0xf0, 0x64000000, id, 0, 2}) + std::string(148, '\0')
        + words({static_cast<unsigned>(12 + fields.size()), static_cast<unsigned>(fields.size()),
                 static_cast<unsigned>(parameters.size()), 0}) + fields;
    constexpr std::string_view digits = "0123456789abcdef";
    std::string xml = "<InitCmd><port>10</port><iGrp>3</iGrp><data>";
    for (const unsigned char byte : raw) { xml += digits[byte >> 4]; xml += digits[byte & 15]; }
    return xml + "</data></InitCmd>";
}

std::string sketch_project()
{
    using namespace std::string_literals;
    const auto app = object(0x08500001, 1, {{0x08500003, "Port_851\0"s}, {0x08500006, words({2})},
                                         {0x0850000c, "WatchdogPLC\0"s}});
    const auto link = object(0x01020060, 2, {{0x03002030, words({1})}, {0x03002031, words({42})},
        {0x01020062, words({0, 0, 0, 0, 1, 0, 0x80000000, 3})},
        {0x01020063, words({1, 1, 0, 0, 1, 0x80000015, 0, 3})},
        {0x01028066, "MAIN.nPhysicalInputs\0MAIN.nPhysicalOutputs\0"s}});
    auto payload = std::string(0x28, '\0') + words({2, 123, 456, 0}) + std::string("\0\0\xe9\x03", 4);
    for (bool output : {false, true}) {
        payload += output ? "<Outputs><SyncMan><Pdo>" : "<ProcessData><Inputs><SyncMan><Pdo>";
        payload += "<Entry><Index>" + std::to_string(output ? 0x7000 : 0x6000)
            + "</Index><SubIndex>1</SubIndex><BitLen>1</BitLen><AdsInfo><AmsAddress><AmsPort>11</AmsPort>"
              "</AmsAddress><IndexGroup>42</IndexGroup><IndexOffset>"
            + std::to_string(output ? 0xc1000000U : 0xc0000000U) + "</IndexOffset></AdsInfo></Entry>";
        payload += output ? "</Pdo></SyncMan></Outputs></ProcessData>" : "</Pdo></SyncMan></Inputs>";
    }
    return "<TcBootProject Platform=\"TwinCAT OS (ARMV7-M)\"><InitCmds>" + app + link
        + object(0x03020000, 3, {{0x03022002, payload}}) + "</InitCmds></TcBootProject>";
}

class SketchAdsServer {
public:
    SketchAdsServer() : xml(sketch_project())
    {
        tag = boot_configuration_tag(xml);
        listener_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        require(listener_ >= 0, "Cannot create sketch ADS test socket");
        const int reuse = 1;
        ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(48898);
        address.sin_addr.s_addr = htonl(0x7f000003); // Loopback only; independent of boot transport test.
        if (::bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) || ::listen(listener_, 4)) {
            ::close(listener_);
            throw std::runtime_error("Cannot bind sketch ADS test service to127.0.0.3:48898");
        }
        worker_ = std::thread([&] { serve(); });
    }
    ~SketchAdsServer() { stop(); }

    void finish()
    {
        stop();
        if (!error_.empty()) throw std::runtime_error(error_);
        require(io_writes == 0, "Standalone monitoring wrote an I/O command image");
    }

    std::string xml;
    unsigned tag{};
    std::atomic<unsigned> signature{custom_sketch_signature}, heartbeat{}, outputs{1}, inputs{1}, io_writes{}, controls{};
    std::atomic<bool> running{true}, freeze{};

private:
    static bool receive(int socket, std::uint8_t* data, std::size_t bytes)
    {
        std::size_t got = 0;
        while (got < bytes) {
            const auto count = ::recv(socket, data + got, bytes - got, 0);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0 && !got) return false;
            require(count > 0, "Truncated sketch ADS request");
            got += count;
        }
        return true;
    }

    static void send(int socket, const Bytes& bytes)
    {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto count = ::send(socket, bytes.data() + offset, bytes.size() - offset, MSG_NOSIGNAL);
            if (count < 0 && errno == EINTR) continue;
            require(count > 0, "Cannot send sketch ADS response");
            offset += count;
        }
    }

    Bytes response(const Bytes& request, std::size_t& file_offset)
    {
        const auto command = little(request, 16, 2), port = little(request, 6, 2);
        Bytes result;
        append(result, 0);
        if (command == 4 && port == 851) {
            append(result, 5, 2); append(result, 0, 2);
        } else if (command == 9 && port == 10000) {
            const auto group = little(request, 32);
            Bytes data;
            if (group == 120) { file_offset = 0; append(data, 1); }
            else if (group == 122) {
                const auto size = std::min<std::size_t>(little(request, 40), xml.size() - file_offset);
                data.insert(data.end(), xml.begin() + file_offset, xml.begin() + file_offset + size);
                file_offset += size;
            } else require(group == 121, "Unexpected sketch boot file operation");
            append(result, data.size()); result.insert(result.end(), data.begin(), data.end());
        } else if (command == 2 && port == 851) {
            require(little(request, 32) == 0x4040, "Wrong sketch status memory group");
            const auto offset = little(request, 36);
            Bytes data;
            if (offset == 0x5e8ac) { append(data, tag); append(data, signature); }
            else if (offset == 0x5e6a8) {
                if (!freeze) ++heartbeat;
                append(data, heartbeat); append(data, inputs); append(data, outputs);
            } else if (offset == 0x5e8a8) append(data, running ? 1 : 0);
            else throw std::runtime_error("Unexpected sketch memory read");
            require(little(request, 40) == data.size(), "Incorrect sketch status read length");
            append(result, data.size()); result.insert(result.end(), data.begin(), data.end());
        } else if (command == 3 && port == 851) {
            require(little(request, 32) == 0x4040, "Incorrect sketch control memory group");
            if (little(request, 36) == 0x5e890) ++io_writes;
            else {
                require(little(request, 40) == 4, "Incorrect sketch control write length");
                require(little(request, 36) == 0x5e8a4, "Sketch control wrote the wrong memory location");
                const auto control = little(request, 44);
                require(control == 0 || control == 0x53544f50, "Incorrect sketch RUN/STOP value");
                ++controls; running = control == 0; outputs = running ? 1U : 0U;
            }
        } else throw std::runtime_error("Unexpected standalone ADS request");
        return result;
    }

    void serve() noexcept
    {
        try {
            while (!stopping_) {
                const int socket = ::accept4(listener_, nullptr, nullptr, SOCK_CLOEXEC);
                if (socket < 0 && stopping_) break;
                require(socket >= 0, "Cannot accept sketch ADS connection");
                { std::scoped_lock lock(socket_mutex_); client_ = socket; }
                try {
                    std::size_t file_offset = 0;
                    for (;;) {
                        Bytes tcp(6);
                        if (!receive(socket, tcp.data(), tcp.size())) break;
                        const auto size = little(tcp, 2);
                        require(size >= 32 && size <= 65536, "Invalid sketch ADS frame size");
                        Bytes request(size);
                        require(receive(socket, request.data(), request.size()), "Missing sketch ADS packet");
                        const auto data = response(request, file_offset);
                        Bytes answer(request.begin(), request.begin() + 32);
                        std::swap_ranges(answer.begin(), answer.begin() + 8, answer.begin() + 8);
                        answer[18] = 5; answer[19] = 0;
                        for (unsigned i = 0; i < 4; ++i) answer[20 + i] = static_cast<std::uint8_t>(data.size() >> (8 * i));
                        std::fill(answer.begin() + 24, answer.begin() + 28, 0);
                        answer.insert(answer.end(), data.begin(), data.end());
                        Bytes frame{0, 0}; append(frame, answer.size()); frame.insert(frame.end(), answer.begin(), answer.end());
                        send(socket, frame);
                    }
                } catch (...) {
                    std::scoped_lock lock(socket_mutex_); ::close(client_); client_ = -1;
                    throw;
                }
                { std::scoped_lock lock(socket_mutex_); ::close(client_); client_ = -1; }
            }
        } catch (const std::exception& error) { if (!stopping_) error_ = error.what(); }
    }

    void stop()
    {
        if (!worker_.joinable()) return;
        stopping_ = true;
        ::shutdown(listener_, SHUT_RDWR);
        { std::scoped_lock lock(socket_mutex_); if (client_ >= 0) ::shutdown(client_, SHUT_RDWR); }
        worker_.join(); ::close(listener_);
    }

    int listener_{-1}, client_{-1};
    std::mutex socket_mutex_;
    std::atomic<bool> stopping_{};
    std::thread worker_;
    std::string error_;
};

void standalone_monitor()
{
    SketchAdsServer server;
    const Device device{"127.0.0.3", "1.2.3.4.5.6", "Synthetic standalone controller"};
    Bus bus{device, "1.2.3.4.2.1", 1, {{1, 1001, {2, 123, 456}, 0, 8, "Synthetic"}}, "192.0.2.30.1.1"};
    std::vector<Channel> channels;
    for (bool output : {false, true}) {
        Channel channel;
        channel.id = output ? "output" : "input";
        channel.name = channel.id;
        channel.output = output; channel.type = Type::boolean; channel.station = 1;
        channel.index = output ? 0x7000 : 0x6000; channel.subindex = channel.bit_length = 1;
        channels.push_back(channel);
    }
    Gateway gateway(false);
    gateway.preview(bus, channels);
    gateway.activate();
    require(gateway.view().standalone && gateway.view().program_running, "Standalone program was not identified");
    require(gateway.read(Area::discrete, 0, 1).at(0) == 1 && gateway.read(Area::coil, 0, 1).at(0) == 1,
            "Standalone monitoring lost live input/output values");
    const auto started = Gateway::Clock::now();
    gateway.cycle(started);
    const std::array<std::uint8_t, 5> write{5, 0, 0, 0, 0};
    const auto refused = modbus_response(gateway, 1, write);
    require(refused.size() == 2 && refused[0] == 0x85 && refused[1] == 1, "Modbus overwrote standalone outputs");
    for (bool enable : {false, true}) {
        bool rejected = false;
        try { gateway.set_override_enabled("output", enable); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "Override toggle accepted for standalone outputs");
    }
    bool rejected = false;
    try { gateway.set_override_value("output", "OFF"); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "Override value accepted for standalone outputs");
    const auto json = export_json(gateway.view(), "127.0.0.1", 1502);
    require(json.find("\"standalone\": true") != std::string::npos
            && live_json(gateway.view()).find("\"program_running\":true") != std::string::npos,
            "Standalone mode omitted from exported/live status");
    gateway.set_program_running(false);
    require(!gateway.view().program_running && gateway.read(Area::coil, 0, 1).at(0) == 0,
            "Paused sketch state or cleared outputs not observed");
    gateway.cycle(started + 5s);
    require(gateway.view().active && gateway.view().hardware_error.empty(), "Paused sketch heartbeat was falsely rejected");
    gateway.set_program_running(true);
    require(gateway.view().program_running, "Sketch did not resume");
    const auto writes = server.controls.load();
    gateway.deactivate();
    require(!gateway.view().active && gateway.view().standalone && gateway.view().program_running
            && server.outputs == 1 && server.controls == writes, "Stopping the monitor stopped or cleared the autonomous program");
    gateway.set_program_running(false);
    require(!gateway.view().active && !gateway.view().program_running && server.outputs == 0,
            "Paused control did not work while the monitor was inactive");
    gateway.set_program_running(true);
    gateway.activate();
    const auto clock = Gateway::Clock::now();
    gateway.cycle(clock);
    server.freeze = true;
    gateway.cycle(clock + 999ms);
    require(gateway.view().active, "Standalone heartbeat timed out before the minimum1s interval");
    gateway.cycle(clock + 1000ms);
    require(!gateway.view().active && gateway.view().standalone && server.outputs == 1
            && gateway.view().hardware_error.find("heartbeat stopped") != std::string::npos,
            "Standalone heartbeat stall was not detected without touching outputs");
    server.freeze = false;
    {
        OutputReceiver receiver(device, bus.local_net_id, server.tag, true);
        rejected = false;
        try { receiver.send(500ms, 0); } catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "Raw I/O sender accepted a standalone sketch");
    }
    {
        OutputReceiver receiver(device, bus.local_net_id, server.tag);
        rejected = false;
        try { receiver.status(); } catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "Legacy I/O transport silently accepted a standalone sketch");
    }
    server.signature = output_receiver_signature;
    {
        OutputReceiver receiver(device, bus.local_net_id, server.tag, true);
        rejected = false;
        try { receiver.set_sketch_running(false); } catch (const std::runtime_error&) { rejected = true; }
        require(rejected && server.controls == writes + 2, "Sketch control wrote to an ordinary I/O receiver");
    }
    gateway.select_simulator();
    require(!gateway.view().standalone && !gateway.view().program_running, "Simulator retained standalone program state");
    server.finish();
}
}

int main()
{
    watchdog();
    simulator();
    numeric_override();
    standalone_monitor();
}
