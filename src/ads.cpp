#include "cx7000/ads.hpp"

#include <AdsLib.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <iomanip>
#include <mutex>
#include <span>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace cx7000 {
namespace {
using Bytes = std::vector<std::uint8_t>;
using namespace std::chrono_literals;
std::mutex ads_router_mutex;

class AdsError : public std::runtime_error {
public:
    explicit AdsError(long code) : std::runtime_error(message(code)), code(code) {}
    long code;
private:
    static std::string message(long code)
    {
        std::ostringstream result;
        result << "ADS 0x" << std::hex << code << ". Check the route on the controller and the local AMS Net ID.";
        return result.str();
    }
};

std::uint32_t value(std::span<const std::uint8_t> bytes, std::size_t offset, unsigned width)
{
    std::uint32_t number = 0;
    for (unsigned i = 0; i < width; ++i) {
        number |= std::uint32_t(bytes[offset + i]) << (8 * i);
    }
    return number;
}

void append(Bytes& bytes, std::uint32_t number, unsigned width)
{
    for (unsigned i = 0; i < width; ++i) bytes.push_back(std::uint8_t(number >> (8 * i)));
}

AmsNetId validate_id(const std::string& id)
{
    const auto net = AmsNetId(id);
    if (std::all_of(std::begin(net.b), std::end(net.b), [](auto n) {return n == 0;})) {
        throw std::invalid_argument("Expected a nonzero six-component AMS Net ID");
    }
    return net;
}

class AdsPort {
public:
    AdsPort() : port_(AdsPortOpenEx())
    {
        if (!port_) throw std::runtime_error("No local ADS port available");
        AdsSyncSetTimeoutEx(port_, 1800);
    }
    AdsPort(const AdsPort&) = delete;
    ~AdsPort() { AdsPortCloseEx(port_); }
    Bytes read(const AmsAddr& target, unsigned group, unsigned offset, unsigned size) const
    {
        Bytes result(size);
        std::uint32_t got = 0;
        auto status = AdsSyncReadReqEx2(port_, &target, group, offset, size, result.data(), &got);
        if (status) throw AdsError(status);
        if (got != size) throw std::runtime_error("Unexpected ADS read length");
        return result;
    }
    Bytes datagram(const AmsAddr& target, unsigned command, unsigned position,
                   unsigned reg, const Bytes& payload) const
    {
        Bytes out{std::uint8_t(command), 255};
        append(out, (1u - position) & 0xffff, 2);
        append(out, reg, 2);
        append(out, payload.size(), 2);
        append(out, 0, 2);
        out.insert(out.end(), payload.begin(), payload.end());
        append(out, 0, 2);
        Bytes reply(out.size());
        std::uint32_t got = 0;
        auto status = AdsSyncReadWriteReqEx2(port_, &target, 0x2c, 0, reply.size(), reply.data(),
                                            out.size(), out.data(), &got);
        if (status) throw AdsError(status);
        if (got != reply.size() || !std::equal(out.begin(), out.begin() + 2, reply.begin())
            || !std::equal(out.begin() + 4, out.begin() + 8, reply.begin() + 4)) {
            throw std::runtime_error("Unexpected EtherCAT datagram response");
        }
        return reply;
    }
private:
    long port_;
};

class Route {
public:
    Route(AmsNetId id, const std::string& host) : id_(id)
    {
        const auto error = bhf::ads::AddLocalRoute(id, host.c_str());
        if (error) throw AdsError(error);
    }
    Route(const Route&) = delete;
    ~Route() { bhf::ads::DelLocalRoute(id_); }
private:
    AmsNetId id_;
};

std::uint32_t read_sii(const AdsPort& port, const AmsAddr& master, unsigned position, unsigned word)
{
    auto access = [&](unsigned command, unsigned reg, const Bytes& bytes) {
        auto reply = port.datagram(master, command, position, reg, bytes);
        if (value(reply, reply.size() - 2, 2) != 1) {
            throw std::runtime_error("Station " + std::to_string(position) + " did not respond to SII");
        }
        return value(reply, 10, std::min<std::size_t>(4, bytes.size()));
    };
    if (access(1, 0x0500, Bytes(1)) & 1) throw std::runtime_error("The station assigns SII to PDI");
    Bytes request;
    append(request, 0x0100, 2);
    append(request, word, 4);
    access(2, 0x0502, request);
    const auto end = std::chrono::steady_clock::now() + 500ms;
    while (access(1, 0x0502, Bytes(2)) & 0xf800) {
        if (std::chrono::steady_clock::now() >= end) throw std::runtime_error("SII read timed out");
        std::this_thread::sleep_for(2ms);
    }
    return access(1, 0x0508, Bytes(4));
}

std::string net_id(const Bytes& bytes)
{
    std::string text;
    for (auto byte : bytes) {
        if (!text.empty()) text += '.';
        text += std::to_string(byte);
    }
    return text;
}
}

Bus inspect_bus(const Device& controller, const std::string& local_net_id)
{
    std::scoped_lock lock(ads_router_mutex);
    bhf::ads::SetLocalAddress(validate_id(local_net_id));
    const auto target = validate_id(controller.net_id);
    const Route connection(target, controller.address);
    const AdsPort port;
    const AmsAddr io{target, 300};
    Bus bus;
    bus.controller = controller;
    const auto count = value(port.read(io, 0x5000, 2, 4), 0, 4);
    if (count > 4096) throw std::runtime_error("Unexpected number of projected I/O devices");
    if (!count) return bus;
    const auto ids = port.read(io, 0x5000, 1, 2 * (count + 1));
    if (value(ids, 0, 2) != count) throw std::runtime_error("The projected I/O devices changed during scan");
    for (unsigned i = 1; i <= count; ++i) {
        unsigned group = 0x5000 + value(ids, 2 * i, 2);
        unsigned type;
        try {
            type = value(port.read(io, group, 7, 2), 0, 2);
        } catch (const AdsError& error) {
            if (error.code != 1819) throw;
            continue;
        }
        if (type != 94 && type != 111) continue;
        if (!bus.master_net_id.empty()) throw std::runtime_error("Several EtherCAT masters are configured");
        bus.master_net_id = net_id(port.read(io, group, 5, 6));
    }
    if (bus.master_net_id.empty()) return bus;
    const AmsAddr master{validate_id(bus.master_net_id), 65535};
    const Route master_connection(master.netId, controller.address);
    try {
        bus.physical_count = value(port.datagram(master, 1, 1, 0, Bytes(4)), 2, 2);
    } catch (const AdsError& error) {
        if (error.code != 1817) throw;
        return bus;
    }
    if (*bus.physical_count > 4096) throw std::runtime_error("Unexpected EtherCAT terminal count");
    for (unsigned position = 1; position <= *bus.physical_count; ++position) {
        Terminal terminal;
        terminal.position = position;
        terminal.identity = {read_sii(port, master, position, 8), read_sii(port, master, position, 10),
                             read_sii(port, master, position, 12)};
        terminal.serial = read_sii(port, master, position, 14);
        bus.configured.push_back(terminal);
    }
    return bus;
}

bool install_route(const Device& controller, const std::string& host,
                   const std::string& local_net_id, const std::string& username,
                   const std::string& password)
{
    std::scoped_lock lock(ads_router_mutex);
    AmsNetId actual;
    if (bhf::ads::GetRemoteAddress(controller.address, actual) || actual != validate_id(controller.net_id)) {
        throw std::runtime_error("The selected controller no longer answers with the discovered AMS Net ID");
    }
    const auto result = bhf::ads::AddRemoteRoute(controller.address, validate_id(local_net_id),
                                                 host, "open-cx7000", username, password);
    if (result) throw AdsError(result);
    return true;
}
}
