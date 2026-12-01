#include "cx7000/ads.hpp"
#include "cx7000/boot_deploy.hpp"
#include "cx7000/boot_map.hpp"
#include "cx7000/output_frame.hpp"
#include "cx7000/process_image.hpp"
#include "cx7000/process_wire.hpp"
#include "cx7000/watchdog.hpp"

#include <AdsLib.h>
#include <AdsFile.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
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
    AdsError(std::string_view action, long code) : std::runtime_error(message(action, code)), code(code) {}
    long code;
private:
    static std::string message(std::string_view action, long code)
    {
        std::ostringstream result;
        result << action << ". ";
        switch (code) {
        case ADSERR_CLIENT_SYNCTIMEOUT:
            result << "The controller did not answer the ADS request in time. Check the Ethernet connection and try again.";
            break;
        case GLOBALERR_MISSING_ROUTE:
            result << "The ADS route is missing. Use the route command with the controller's IP address.";
            break;
        case GLOBALERR_TARGET_PORT:
            result << "The requested ADS service is unavailable on the controller.";
            break;
        case GLOBALERR_TCP_SEND:
        case -1:
            result << "The ADS connection was interrupted. Check the Ethernet connection and try again.";
            break;
        default:
            result << "The ADS request failed.";
            break;
        }
        if (code >= 0) result << " (ADS 0x" << std::hex << code << ')';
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

struct MemoryRead {
    std::uint32_t group, offset, bytes;
};

class AdsPort {
public:
    explicit AdsPort(unsigned timeout_ms = 1800) : port_(AdsPortOpenEx())
    {
        if (!port_) throw std::runtime_error("No local ADS port available");
        AdsSyncSetTimeoutEx(port_, timeout_ms);
    }
    AdsPort(const AdsPort&) = delete;
    ~AdsPort() { AdsPortCloseEx(port_); }
    void require_run(const AmsAddr& target) const
    {
        std::uint16_t ads_state = 0, device_state = 0;
        const auto status = AdsSyncReadStateReqEx(port_, &target, &ads_state, &device_state);
        if (status) throw AdsError("Cannot read the PLC state", status);
        if (ads_state != ADSSTATE_RUN) throw std::runtime_error("The ADS PLC port is not in RUN");
    }
    Bytes read(const AmsAddr& target, unsigned group, unsigned offset, unsigned size) const
    {
        Bytes result(size);
        std::uint32_t got = 0;
        auto status = AdsSyncReadReqEx2(port_, &target, group, offset, size, result.data(), &got);
        if (status) throw AdsError(target.port == 300 ? "Cannot read the controller's I/O configuration" : "Cannot read PLC data", status);
        if (got != size) throw std::runtime_error("Unexpected ADS read length");
        return result;
    }
    std::vector<Bytes> sum_read(const AmsAddr& target, std::span<const MemoryRead> requests) const
    {
        if (requests.empty() || requests.size() > 64) throw std::invalid_argument("Invalid coherent ADS read count");
        Bytes query;
        std::uint64_t response_bytes = requests.size() * 4;
        for (const auto& request : requests) {
            append(query, request.group, 4); append(query, request.offset, 4); append(query, request.bytes, 4);
            response_bytes += request.bytes;
        }
        if (response_bytes > 2ULL * process_image_capacity + process_variable_capacity * sizeof(ProcessVariableValue)
            + process_log_capacity * sizeof(ProcessLogEntry) + 4096) throw std::invalid_argument("Coherent ADS response exceeds bounds");
        Bytes reply(static_cast<std::size_t>(response_bytes));
        std::uint32_t got = 0;
        const auto status = AdsSyncReadWriteReqEx2(port_, &target, ADSIGRP_SUMUP_READ, requests.size(), reply.size(),
            reply.data(), query.size(), query.data(), &got);
        if (status) throw AdsError("Cannot read a coherent PLC snapshot with ADS SumRead", status);
        if (got < requests.size() * 4 || got > reply.size()) throw std::runtime_error("Unexpected ADS SumRead result length");
        for (unsigned i = 0; i < requests.size(); ++i) {
            const auto error = value(reply, i * 4, 4);
            if (error) throw AdsError("Cannot read PLC snapshot field " + std::to_string(i), error);
        }
        if (got != reply.size()) throw std::runtime_error("Unexpected ADS SumRead data length");
        std::vector<Bytes> parts;
        std::size_t cursor = requests.size() * 4;
        for (const auto& request : requests) {
            parts.emplace_back(reply.begin() + cursor, reply.begin() + cursor + request.bytes);
            cursor += request.bytes;
        }
        return parts;
    }
    void write(const AmsAddr& target, unsigned group, unsigned offset,
               std::span<const std::uint8_t> bytes) const
    {
        const auto status = AdsSyncWriteReqEx(port_, &target, group, offset, bytes.size(), bytes.data());
        if (status) throw AdsError("Cannot write the PLC output image", status);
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
        if (status) throw AdsError("Cannot access the E-bus master", status);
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
        if (error) throw AdsError("Cannot open a connection to " + host, error);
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

std::string net_id(std::span<const std::uint8_t> bytes)
{
    std::string text;
    for (auto byte : bytes) {
        if (!text.empty()) text += '.';
        text += std::to_string(byte);
    }
    return text;
}
std::string read_master_id(const Device& controller, const AdsPort& port)
{
    const auto target = validate_id(controller.net_id);
    const Route connection(target, controller.address);
    const AmsAddr io{target, 300};
    const auto count = value(port.read(io, 0x5000, 2, 4), 0, 4);
    if (count > 4096) throw std::runtime_error("Unexpected number of projected I/O devices");
    if (!count) return {};
    const auto ids = port.read(io, 0x5000, 1, 2 * (count + 1));
    if (value(ids, 0, 2) != count) throw std::runtime_error("The projected I/O devices changed during scan");
    std::string master_id;
    for (unsigned i = 1; i <= count; ++i) {
        unsigned group = 0x5000 + value(ids, 2 * i, 2);
        unsigned type;
        try {
            type = value(port.read(io, group, 7, 2), 0, 2);
        } catch (const AdsError& error) {
            if (error.code != ADSERR_DEVICE_INVALIDINTERFACE) throw;
            continue;
        }
        if (type != 94 && type != 111) continue;
        if (!master_id.empty()) throw std::runtime_error("Several EtherCAT masters are configured");
        master_id = net_id(port.read(io, group, 5, 6));
    }
    return master_id;
}
}

Bus inspect_bus(const Device& controller, const std::string& local_net_id)
{
    std::scoped_lock lock(ads_router_mutex);
    bhf::ads::SetLocalAddress(validate_id(local_net_id));
    const AdsPort port;
    Bus bus;
    bus.controller = controller;
    bus.local_net_id = local_net_id;
    // Close the controller route before opening the master route. The standalone
    // ADS router shares connections by IP, even for different AMS addresses.
    bus.master_net_id = read_master_id(controller, port);
    if (bus.master_net_id.empty()) return bus;
    const AmsAddr master{validate_id(bus.master_net_id), 65535};
    const Route master_connection(master.netId, controller.address);
    try {
        bus.physical_count = value(port.datagram(master, 1, 1, 0, Bytes(4)), 2, 2);
    } catch (const AdsError& error) {
        if (error.code != ADSERR_DEVICE_TIMEOUT && error.code != ADSERR_CLIENT_SYNCTIMEOUT) throw;
        return bus;
    }
    if (*bus.physical_count > 4096) throw std::runtime_error("Unexpected EtherCAT terminal count");
    for (unsigned position = 1; position <= *bus.physical_count; ++position) {
        Terminal terminal;
        terminal.position = position;
        const auto station = port.datagram(master, 1, position, 0x0010, Bytes(2));
        if (value(station, station.size() - 2, 2) != 1) {
            throw std::runtime_error("Could not read the EtherCAT station address at position " + std::to_string(position));
        }
        terminal.station = value(station, 10, 2);
        const auto state = port.datagram(master, 1, position, 0x0130, Bytes(2));
        if (value(state, state.size() - 2, 2) != 1) {
            throw std::runtime_error("Could not read the EtherCAT AL state at position " + std::to_string(position));
        }
        terminal.state = value(state, 10, 2) & 0xff;
        terminal.identity = {read_sii(port, master, position, 8), read_sii(port, master, position, 10),
                             read_sii(port, master, position, 12)};
        terminal.serial = read_sii(port, master, position, 14);
        bus.configured.push_back(terminal);
    }
    return bus;
}

BusAlStatus read_bus_al_status(const Bus& expected)
{
    std::scoped_lock lock(ads_router_mutex);
    BusAlStatus result;
    result.terminals.resize(expected.configured.size());
    try {
        bhf::ads::SetLocalAddress(validate_id(expected.local_net_id));
        const AdsPort port(200);
        const AmsAddr master{validate_id(expected.master_net_id), 65535};
        const Route connection(master.netId, expected.controller.address);
        const auto count = value(port.datagram(master, 1, 1, 0, Bytes(4)), 2, 2);
        if (count > 4096) throw std::runtime_error("Unexpected EtherCAT terminal count");
        result.physical_count = count;
        result.terminals.resize(std::max<std::size_t>(count, result.terminals.size()));
        for (std::size_t index = 0; index < result.terminals.size(); ++index) {
            auto& terminal = result.terminals[index];
            if (index >= count) {
                terminal.read_error = "Keine Klemme an dieser Position erkannt";
                continue;
            }
            const auto position = static_cast<unsigned>(index + 1);
            try {
                const auto reply = port.datagram(master, 1, position, 0x0130, Bytes(6));
                if (value(reply, reply.size() - 2, 2) != 1) {
                    terminal.read_error = "Keine eindeutige Antwort (EtherCAT Working Counter "
                        + std::to_string(value(reply, reply.size() - 2, 2)) + ")";
                } else {
                    terminal.status = value(reply, 10, 2);
                    terminal.code = value(reply, 14, 2);
                }
            } catch (const std::exception& error) {
                terminal.read_error = error.what();
            }
            if (!terminal.operational() && index < expected.configured.size() && count == expected.configured.size()) {
                try {
                    // The master can report startup faults absent from the ESC's AL status.
                    const auto state = port.read(master, 0x09, expected.configured[index].station, 2);
                    terminal.master_status = state[0];
                    terminal.link_status = state[1];
                } catch (const std::exception&) {
                    // This optional service does not replace the physical diagnostic.
                }
            }
        }
    } catch (const std::exception& error) {
        result.read_error = error.what();
    }
    return result;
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
    if (result) throw AdsError("Cannot create the ADS route on " + controller.address, result);
    return true;
}

std::string read_boot_configuration(const Device& controller, const std::string& local_net_id)
{
    std::scoped_lock lock(ads_router_mutex);
    bhf::ads::SetLocalAddress(validate_id(local_net_id));
    const AdsDevice device(controller.address, validate_id(controller.net_id), 10000);
    const AdsFile file(device, R"(TwinCAT\3.1\Boot\CurrentConfig.xml)", bhf::ads::FOPEN::READ | bhf::ads::FOPEN::BINARY);
    std::string xml;
    std::array<char, 2048> chunk{};
    for (;;) {
        std::uint32_t size = 0;
        file.Read(chunk.size(), chunk.data(), size);
        if (size > chunk.size() || xml.size() + size > 32 * 1024 * 1024) {
            throw std::runtime_error("Unexpected size of CX7000 boot configuration");
        }
        if (!size) return xml;
        xml.append(chunk.data(), size);
    }
}

namespace {
class AdsBootTransport final : public BootTransport {
public:
    // The factory holds ads_router_mutex while constructing the ADS route.
    AdsBootTransport(const Device& controller, AmsNetId source)
        : source_(source), plc_{validate_id(controller.net_id), 851},
          address_(controller.address),
          device_(std::make_unique<AdsDevice>(controller.address, plc_.netId, 10000))
    {
        device_->SetTimeout(file_timeout_ms);
    }

    ~AdsBootTransport() override
    {
        std::scoped_lock lock(ads_router_mutex);
        device_.reset();
    }

    BootBytes read(const std::string& path) override
    {
        auto file = read_if_exists(path);
        if (!file) throw AdsError("Cannot read controller file " + path, ADSERR_DEVICE_NOTFOUND);
        return std::move(*file);
    }

    std::optional<BootBytes> read_if_exists(const std::string& path) override
    {
        std::scoped_lock lock(ads_router_mutex);
        try {
            connect_locked();
            std::optional<AdsFile> file;
            try {
                file.emplace(*device_, path, bhf::ads::FOPEN::READ | bhf::ads::FOPEN::BINARY
                                            | bhf::ads::FOPEN::ENSURE_DIR);
            } catch (const AdsException& error) {
                if (error.errorCode != ADSERR_DEVICE_NOTFOUND) throw;
                device_.reset();
                return std::nullopt;
            }
            BootBytes result;
            std::array<std::uint8_t, 2048> chunk{};
            for (;;) {
                std::uint32_t count = 0;
                file->Read(chunk.size(), chunk.data(), count);
                if (count > chunk.size() || result.size() + count > max_file_size) {
                    throw std::runtime_error("Unexpected controller file length: " + path);
                }
                if (!count) return result;
                result.insert(result.end(), chunk.begin(), chunk.begin() + count);
            }
        } catch (const AdsException& error) {
            device_.reset();
            throw AdsError("Cannot read controller file " + path, error.errorCode);
        }
    }

    void write(const std::string& path, std::span<const std::uint8_t> bytes) override
    {
        if (bytes.size() > max_file_size) throw std::runtime_error("Controller file exceeds 32 MiB: " + path);
        std::scoped_lock lock(ads_router_mutex);
        try {
            connect_locked();
            const AdsFile file(*device_, path, bhf::ads::FOPEN::WRITE | bhf::ads::FOPEN::BINARY
                                               | bhf::ads::FOPEN::PLUS | bhf::ads::FOPEN::ENSURE_DIR);
            while (!bytes.empty()) {
                const auto chunk = bytes.first(std::min<std::size_t>(bytes.size(), 2048));
                file.Write(chunk.size(), chunk.data());
                bytes = bytes.subspan(chunk.size());
            }
        } catch (const AdsException& error) {
            device_.reset();
            throw AdsError("Cannot write controller file " + path, error.errorCode);
        }
    }

    void rename(const std::string& source, const std::string& destination) override
    {
        std::scoped_lock lock(ads_router_mutex);
        try {
            connect_locked();
            // Use the exact flags from upstream adstool file rename --overwrite.
            constexpr auto flags = (bhf::ads::SYSTEMSERVICE_OPENGENERIC << bhf::ads::FOPEN::SHIFT_OPENPATH)
                                 | bhf::ads::FOPEN::ENABLE_DIR | bhf::ads::FOPEN::OVERWRITE;
            AdsFile::Rename(*device_, source, destination, flags);
        } catch (const AdsException& error) {
            device_.reset();
            throw AdsError("Cannot rename controller file " + source + " to " + destination, error.errorCode);
        }
    }

    void remove(const std::string& path) override
    {
        std::scoped_lock lock(ads_router_mutex);
        try {
            connect_locked();
            AdsFile::Delete(*device_, path, bhf::ads::FOPEN::READ | bhf::ads::FOPEN::ENABLE_DIR);
        } catch (const AdsException& error) {
            device_.reset();
            throw AdsError("Cannot delete controller file " + path, error.errorCode);
        }
    }

    void require_run() override
    {
        std::scoped_lock lock(ads_router_mutex);
        connect_locked();
        require_run_locked();
    }

    void restart_and_wait_run() override { restart(true); }
    void restart_and_wait_system() override { restart(false); }
    void restart_and_wait_ethercat() override
    {
        restart_and_wait_system();
        std::scoped_lock lock(ads_router_mutex);
        connect_locked();
        require_system_locked(true);
        auto master = plc_.netId;
        master.b[4] = 2;
        const Device controller{address_, net_id(plc_.netId.b), {}};
        if (read_master_id(controller, AdsPort()) != net_id(master.b)) {
            throw std::runtime_error("The generated E-bus master did not register on the controller");
        }
    }

private:
    void restart(bool require_plc)
    {
        {
            std::scoped_lock lock(ads_router_mutex);
            connect_locked();
            const auto previous = device_->GetState();
            try {
                device_->SetState(ADSSTATE_RESET, previous.device);
            } catch (const AdsException& error) {
                // As in upstream adstool, a mode change can outlive the reset
                // request timeout. The state checks below verify its result.
                if (error.errorCode != ADSERR_CLIENT_SYNCTIMEOUT) {
                    device_.reset();
                    throw;
                }
            }
            // A system reset can invalidate the connection or leave a delayed
            // reply to the reset request. Drop its route and TCP connection
            // before polling; file handles are scoped to individual operations.
            device_.reset();
        }
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        std::optional<std::chrono::steady_clock::time_point> ready_since;
        auto ready_state = ADSSTATE_INVALID;
        std::string last_error = "No stable ADS state";
        while (std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(100ms);
            try {
                ADSSTATE state;
                {
                    std::scoped_lock lock(ads_router_mutex);
                    connect_locked();
                    // SD operations need a longer timeout than a restart poll.
                    // Restore it before any subsequent file read or rollback.
                    device_->SetTimeout(500);
                    try {
                        state = require_system_locked(require_plc);
                        if (require_plc) require_run_locked();
                    } catch (...) {
                        device_->SetTimeout(file_timeout_ms);
                        throw;
                    }
                    device_->SetTimeout(file_timeout_ms);
                }
                const auto now = std::chrono::steady_clock::now();
                if (!ready_since || state != ready_state) ready_since = now;
                ready_state = state;
                if (now - *ready_since >= 1s) return;
            } catch (const std::exception& error) {
                {
                    std::scoped_lock lock(ads_router_mutex);
                    device_.reset();
                }
                ready_since.reset();
                last_error = error.what();
            }
        }
        throw std::runtime_error(std::string(require_plc ? "Controller restart did not reach PLC RUN: "
                                                       : "Controller restart did not reach a stable system state: ") + last_error);
    }

    void connect_locked()
    {
        bhf::ads::SetLocalAddress(source_);
        if (!device_) {
            auto connection = std::make_unique<AdsDevice>(address_, plc_.netId, 10000);
            connection->SetTimeout(file_timeout_ms);
            device_ = std::move(connection);
        }
    }

    void require_run_locked() const
    {
        std::uint16_t ads_state = 0, device_state = 0;
        const auto status = AdsSyncReadStateReqEx(device_->GetLocalPort(), &plc_, &ads_state, &device_state);
        if (status) throw AdsError("Cannot read the PLC state", status);
        if (ads_state != ADSSTATE_RUN) throw std::runtime_error("The ADS PLC port is not in RUN");
    }

    ADSSTATE require_system_locked(bool require_run) const
    {
        const auto system = device_->GetState();
        if (system.ads != ADSSTATE_RUN && (require_run || system.ads != ADSSTATE_CONFIG)) {
            throw std::runtime_error(std::string("The controller system service is not in ")
                + (require_run ? "RUN" : "RUN or CONFIG") + " (ADS state "
                + std::to_string(static_cast<unsigned>(system.ads)) + ", device state "
                + std::to_string(static_cast<unsigned>(system.device)) + ")");
        }
        return system.ads;
    }

    static constexpr std::size_t max_file_size = 32 * 1024 * 1024;
    static constexpr std::uint32_t file_timeout_ms = 10000;
    const AmsNetId source_;
    const AmsAddr plc_;
    const std::string address_;
    std::unique_ptr<AdsDevice> device_;
};
}

std::unique_ptr<BootTransport> connect_boot_transport(const Device& controller, const std::string& local_net_id)
{
    std::scoped_lock lock(ads_router_mutex);
    const auto source = validate_id(local_net_id);
    bhf::ads::SetLocalAddress(source);
    return std::make_unique<AdsBootTransport>(controller, source);
}

struct OutputReceiver::Connection {
    static constexpr unsigned memory_group = 0x4040;
    static constexpr unsigned status_offset = 0x5e6a8;
    static constexpr unsigned mailbox_offset = 0x5e890;
    static constexpr unsigned boot_tag_offset = 0x5e8ac;
    static constexpr unsigned sketch_control_offset = 0x5e8a4;
    static constexpr unsigned sketch_state_offset = 0x5e8a8;

    Connection(const Device& controller, AmsNetId local_net_id, std::optional<std::uint32_t> boot_tag, bool accept_sketch)
        : source(local_net_id),
          target{validate_id(controller.net_id), 851},
          route(target.netId, controller.address),
          expected_tag(boot_tag), accepts_sketch(accept_sketch)
    {}

    static void validate_runtime(std::span<const std::uint8_t> info, std::uint32_t tag, bool sketch)
    {
        if (info.size() != sizeof(ProcessRuntimeStatus) || value(info,0,4) != process_wire_magic
            || value(info,4,4) != process_wire_version || value(info,8,4) != sizeof(ProcessRuntimeStatus)
            || value(info,12,4) != tag || value(info,16,4) != unsigned(sketch)
            || value(info,20,4) > process_image_capacity || value(info,24,4) > process_image_capacity
            || value(info,44,4) > 2) throw std::runtime_error("Unsupported variable controller image descriptor");
    }

    std::optional<std::vector<Bytes>> snapshot(std::span<const MemoryRead> payload,
                                              std::uint32_t tag, bool sketch) const
    {
        // One top-level ADS request is serviced before the next PLC cycle.
        // Keep BOTH seqlock observations inside it; separate requests can each
        // observe a different cycle even when every published image is valid.
        std::vector<MemoryRead> requests{{memory_group,boot_tag_offset,8},
            {memory_group,process_image_control_address,sizeof(ProcessRuntimeStatus)}};
        requests.insert(requests.end(),payload.begin(),payload.end());
        requests.push_back({memory_group,process_image_control_address+36,4});
        requests.push_back({memory_group,boot_tag_offset,8});
        bhf::ads::SetLocalAddress(source);
        auto parts=port.sum_read(target,requests);
        if(value(parts[0],0,4)!=tag || value(parts[0],4,4)!=(sketch?process_sketch_signature:process_receiver_signature)
            || parts[0]!=parts.back())
            throw std::runtime_error("The controller program changed during its coherent snapshot");
        validate_runtime(parts[1],tag,sketch);
        const auto first=value(parts[1],36,4),last=value(parts[parts.size()-2],0,4);
        if((first&1U)||first!=last)return std::nullopt;
        return parts;
    }

    ReceiverStatus status() const
    {
        bhf::ads::SetLocalAddress(source);
        port.require_run(target);
        const auto header = port.read(target, memory_group, boot_tag_offset, 8);
        const auto signature = value(header, 4, 4);
        const bool extended = signature == process_sketch_signature || signature == process_receiver_signature;
        const bool sketch = signature == custom_sketch_signature || signature == process_sketch_signature;
        if (signature != output_receiver_signature && signature != process_receiver_signature && !(accepts_sketch && sketch)) {
            throw std::runtime_error("The controller is not running the supported 32-bit output receiver");
        }
        const auto boot_tag = value(header, 0, 4);
        if (expected_tag && boot_tag != *expected_tag) {
            throw std::runtime_error("The loaded output receiver does not match the controller's boot configuration");
        }
        if (extended) {
            for (unsigned attempt = 0; attempt < 4; ++attempt) {
                const auto planned = port.read(target,memory_group,process_image_control_address,sizeof(ProcessRuntimeStatus));
                validate_runtime(planned,boot_tag,sketch);
                const auto input_bytes=value(planned,20,4),output_bytes=value(planned,24,4);
                std::vector<MemoryRead> reads;
                for(const auto& [address,bytes] : {std::pair{process_input_snapshot_address,input_bytes},
                                                std::pair{process_output_snapshot_address,output_bytes}}) {
                    for(unsigned at=0;at<bytes;at+=4096)reads.push_back({memory_group,address+at,std::min(4096U,bytes-at)});
                }
                const auto received=snapshot(reads,boot_tag,sketch);
                if(!received)continue;
                const auto& parts=*received;const auto& info=parts[1];
                if(value(info,20,4)!=input_bytes||value(info,24,4)!=output_bytes)continue;
                ReceiverStatus result{};
                result.kind=sketch?ProgramKind::sketch:ProgramKind::io;result.boot_tag=boot_tag;
                result.running=value(info,44,4)==1;result.extended=true;
                result.acknowledged=value(info,sketch?40:108,4);result.fault=value(info,48,4);
                result.last_cycle_us=value(info,60,4)*1000;result.max_cycle_us=value(info,64,4)*1000;
                std::size_t part=2;
                for(auto [image,bytes] : {std::pair{&result.input_image,input_bytes},std::pair{&result.output_image,output_bytes}}) {
                    image->reserve(bytes);
                    for(unsigned at=0;at<bytes;at+=4096){image->insert(image->end(),parts[part].begin(),parts[part].end());++part;}
                }
                for(unsigned i=0;i<4&&i<result.input_image.size();++i)result.inputs|=std::uint32_t(result.input_image[i])<<(8*i);
                for(unsigned i=0;i<4&&i<result.output_image.size();++i)result.outputs|=std::uint32_t(result.output_image[i])<<(8*i);
                return result;
            }
            throw std::runtime_error("The controller process image changed during every snapshot attempt");
        }
        const auto words = port.read(target, memory_group, status_offset, 12);
        bool running = true;
        if (sketch) {
            const auto state = value(port.read(target, memory_group, sketch_state_offset, 4), 0, 4);
            if (state > 1) throw std::runtime_error("The standalone program has not reached a valid running or paused state");
            running = state == 1;
        }
        ReceiverStatus result{};
        result.acknowledged = value(words, 0, 4); result.inputs = value(words, 4, 4); result.outputs = value(words, 8, 4);
        result.boot_tag = boot_tag; result.kind = sketch ? ProgramKind::sketch : ProgramKind::io; result.running = running;
        return result;
    }

    const AmsNetId source;
    const AmsAddr target;
    const Route route;
    const std::optional<std::uint32_t> expected_tag;
    const bool accepts_sketch;
    const AdsPort port{100};
};

OutputReceiver::OutputReceiver(const Device& controller, const std::string& local_net_id,
                               std::optional<std::uint32_t> boot_tag, bool accept_sketch)
    : connection_([&] {
        std::scoped_lock lock(ads_router_mutex);
        const auto source = validate_id(local_net_id);
        bhf::ads::SetLocalAddress(source);
        return std::make_unique<Connection>(controller, source, boot_tag, accept_sketch);
    }())
{}

OutputReceiver::~OutputReceiver()
{
    std::scoped_lock lock(ads_router_mutex);
    connection_.reset();
}

ReceiverStatus OutputReceiver::status() const
{
    std::scoped_lock lock(ads_router_mutex);
    return connection_->status();
}

ReceiverStatus OutputReceiver::send(std::chrono::milliseconds timeout, std::uint32_t outputs)
{
    if (timeout.count() < min_watchdog_ms || timeout.count() > max_watchdog_ms) {
        throw std::invalid_argument("Watchdog range is 100 to 86400000 ms");
    }
    std::scoped_lock lock(ads_router_mutex);
    const auto status = connection_->status();
    if (status.extended) throw std::runtime_error("Use a complete variable output image for this controller program");
    if (status.kind == ProgramKind::sketch) {
        throw std::runtime_error("A standalone program owns its outputs; I/O images cannot be sent to it");
    }
    auto sequence = status.acknowledged + 1U;
    if (!sequence) sequence = 1;
    const auto frame = make_output_frame(sequence, timeout.count(), outputs);
    Bytes bytes;
    bytes.reserve(sizeof(frame));
    for (auto word : {frame.sequence, frame.timeout_ms, frame.bits, frame.checksum}) append(bytes, word, 4);
    connection_->port.write(connection_->target, Connection::memory_group, Connection::mailbox_offset, bytes);
    return status;
}

ReceiverStatus OutputReceiver::send(std::chrono::milliseconds timeout, std::span<const std::uint8_t> outputs)
{
    if (timeout.count() < min_watchdog_ms || timeout.count() > max_watchdog_ms) {
        throw std::invalid_argument("Watchdog range is 100 to 86400000 ms");
    }
    std::scoped_lock lock(ads_router_mutex);
    const auto status = connection_->status();
    if (!status.extended || status.kind != ProgramKind::io) throw std::runtime_error("Variable output images require the extended I/O receiver");
    if (outputs.size() != status.output_image.size()) throw std::invalid_argument("Output image must contain every configured byte");
    auto sequence = status.acknowledged + 1U;
    if (!sequence) sequence = 1;
    Bytes frame;
    for (auto word : {sequence, std::uint32_t(timeout.count()), std::uint32_t(outputs.size()), 0U}) append(frame, word, 4);
    frame.insert(frame.end(), outputs.begin(), outputs.end());
    const auto crc = process_frame_checksum(sequence, timeout.count(), outputs);
    for (unsigned i = 0; i < 4; ++i) frame[12 + i] = std::uint8_t(crc >> (8 * i));
    for (unsigned at = 0; at < frame.size(); at += 4096) {
        connection_->port.write(connection_->target, Connection::memory_group, process_mailbox_address + at,
                               std::span<const std::uint8_t>(frame).subspan(at, std::min<std::size_t>(4096, frame.size() - at)));
    }
    return status;
}

ReceiverStatus OutputReceiver::set_sketch_running(bool running)
{
    {
        std::scoped_lock lock(ads_router_mutex);
        const auto state = connection_->status();
        if (state.kind != ProgramKind::sketch) throw std::runtime_error("The controller is not running a standalone sketch");
        if (running && state.fault) throw std::runtime_error("The standalone program has runtime fault " + std::to_string(state.fault));
        Bytes command;
        append(command, running ? 0U : 0x53544f50U, 4);
        connection_->port.write(connection_->target, Connection::memory_group, Connection::sketch_control_offset, command);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    do {
        const auto state = status();
        if (state.kind != ProgramKind::sketch) throw std::runtime_error("The controller program changed while setting the sketch state");
        if (running && state.fault) throw std::runtime_error("The standalone program has runtime fault " + std::to_string(state.fault));
        const bool zero = state.extended
            ? std::all_of(state.output_image.begin(), state.output_image.end(), [](auto byte) { return byte == 0; }) : !state.outputs;
        if (state.running == running && (running || zero)) return state;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("The standalone program did not acknowledge its requested running state");
}

ProgramDiagnostics OutputReceiver::diagnostics() const
{
    std::scoped_lock lock(ads_router_mutex);
    const auto initial = connection_->status();
    if (!initial.extended) throw std::runtime_error("Program diagnostics require the extended runtime");
    const auto read_text = [](std::span<const std::uint8_t> bytes) {
        const auto end = std::find(bytes.begin(), bytes.end(), 0);
        if (end == bytes.end()) throw std::runtime_error("Unterminated controller diagnostic name");
        return std::string(bytes.begin(), end);
    };
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        const auto planned=connection_->port.read(connection_->target,Connection::memory_group,process_image_control_address,sizeof(ProcessRuntimeStatus));
        Connection::validate_runtime(planned,initial.boot_tag,initial.kind==ProgramKind::sketch);
        const auto count=value(planned,84,4);
        if(count>process_variable_capacity)throw std::runtime_error("Invalid controller variable directory size");
        const auto input_bytes=value(planned,20,4),output_bytes=value(planned,24,4);
        const auto variable_bytes=static_cast<std::uint32_t>(count*sizeof(ProcessVariableValue));
        const auto log_bytes=static_cast<std::uint32_t>(process_log_capacity*sizeof(ProcessLogEntry));
        std::vector<MemoryRead> reads;
        for(const auto& [address,bytes] : {std::pair{process_input_snapshot_address,input_bytes},
            std::pair{process_output_snapshot_address,output_bytes},std::pair{process_variables_address,variable_bytes},
            std::pair{process_log_address,log_bytes}}) {
            for(unsigned at=0;at<bytes;at+=4096)reads.push_back({Connection::memory_group,address+at,std::min(4096U,bytes-at)});
        }
        const auto received=connection_->snapshot(reads,initial.boot_tag,initial.kind==ProgramKind::sketch);
        if(!received)continue;
        const auto& parts=*received;const auto& info=parts[1];
        if(value(info,84,4)!=count || value(info,20,4)!=input_bytes || value(info,24,4)!=output_bytes)continue;
        const auto newest=value(info,88,4);
        std::size_t part=2;
        const auto collect=[&](std::uint32_t extent) {
            Bytes bytes;bytes.reserve(extent);
            for(unsigned at=0;at<extent;at+=4096){bytes.insert(bytes.end(),parts[part].begin(),parts[part].end());++part;}
            return bytes;
        };
        auto input_image=collect(input_bytes),output_image=collect(output_bytes);
        const auto variables=collect(variable_bytes),entries=collect(log_bytes);
        ProgramDiagnostics result;
        result.state = initial;
        result.state.acknowledged=value(info,initial.kind==ProgramKind::sketch?40:108,4);
        result.state.input_image=std::move(input_image);result.state.output_image=std::move(output_image);
        result.state.inputs=result.state.outputs=0;
        for(unsigned i=0;i<4&&i<result.state.input_image.size();++i)result.state.inputs|=std::uint32_t(result.state.input_image[i])<<(8*i);
        for(unsigned i=0;i<4&&i<result.state.output_image.size();++i)result.state.outputs|=std::uint32_t(result.state.output_image[i])<<(8*i);
        result.state.running = value(info, 44, 4) == 1;
        result.state.fault = value(info, 48, 4);
        result.state.last_cycle_us = value(info, 60, 4) * 1000;
        result.state.max_cycle_us = value(info, 64, 4) * 1000;
        result.cycles = value(info, 40, 4); result.budget_ms = value(info, 68, 4); result.overruns = value(info, 72, 4);
        result.setup_count = value(info, 96, 4); result.features = value(info, 100, 4); result.log_overwrites = value(info, 92, 4);
        result.hard_watchdog_ms = value(info, 116, 4); result.native_service_error = value(info, 120, 4);
        result.native_watchdog_active = value(info, 124, 4);
        bool writing = false;
        for (unsigned i = 0; i < count; ++i) {
            const auto record = std::span<const std::uint8_t>(variables).subspan(i * sizeof(ProcessVariableValue), sizeof(ProcessVariableValue));
            if (value(record, 0, 4) & 1U) { writing = true; break; }
            const auto scalar = value(record, 4, 4), flags = value(record, 8, 4);
            if (scalar > unsigned(ProcessImageScalar::f64) || flags & ~process_variable_readonly) throw std::runtime_error("Invalid controller diagnostic variable");
            result.variables.push_back({i, read_text(record.subspan(24, 40)), ProcessImageScalar(scalar), bool(flags & process_variable_readonly),
                                       std::uint64_t(value(record, 16, 4)) | (std::uint64_t(value(record, 20, 4)) << 32)});
        }
        if (writing) continue;
        if (newest) {
            for (unsigned i = 0; i < process_log_capacity; ++i) {
                const auto record = std::span<const std::uint8_t>(entries).subspan(i * sizeof(ProcessLogEntry), sizeof(ProcessLogEntry));
                const auto log_sequence = value(record, 0, 4);
                if (!log_sequence || newest - log_sequence >= process_log_capacity) continue;
                result.log.push_back({log_sequence, value(record, 4, 4), read_text(record.subspan(24, 56)), value(record, 8, 4), value(record, 12, 4),
                                      std::uint64_t(value(record, 16, 4)) | (std::uint64_t(value(record, 20, 4)) << 32)});
            }
            std::sort(result.log.begin(), result.log.end(), [newest](const ProgramLog& a, const ProgramLog& b) { return newest - a.sequence > newest - b.sequence; });
        }
        return result;
    }
    throw std::runtime_error("Program diagnostics changed during every snapshot attempt");
}

RetainSnapshot OutputReceiver::retain_snapshot() const
{
    std::scoped_lock lock(ads_router_mutex);
    const auto initial = connection_->status();
    if (!initial.extended || initial.kind != ProgramKind::sketch || !initial.boot_tag)
        throw std::runtime_error("A native retain snapshot requires an extended standalone program");
    const auto runtime = connection_->port.read(connection_->target, Connection::memory_group,
        process_image_control_address, sizeof(ProcessRuntimeStatus));
    if (value(runtime, 0, 4) != process_wire_magic || value(runtime, 4, 4) != process_wire_version
        || value(runtime, 8, 4) != sizeof(ProcessRuntimeStatus) || value(runtime, 12, 4) != initial.boot_tag
        || value(runtime, 16, 4) != unsigned(ProcessProgramMode::sketch)
        || !(value(runtime, 100, 4) & process_feature_native_retain))
        throw std::runtime_error("The loaded program has no native retain reservation");
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        const auto info = connection_->port.read(connection_->target, Connection::memory_group,
            process_retain_metadata_address, sizeof(ProcessRetainMetadata));
        if (value(info, 12, 4) & 1U) continue;
        if (value(info, 0, 4) == process_retain_magic && value(info, 4, 4) == process_retain_version
            && value(info, 8, 4) == sizeof(ProcessRetainMetadata)
            && value(info, 48, 4) == unsigned(ProcessRetainState::fault) && value(info, 44, 4)) {
            throw std::runtime_error("Native retain storage is unavailable; native error " + std::to_string(value(info, 44, 4)));
        }
        if (value(info, 0, 4) != process_retain_magic || value(info, 4, 4) != process_retain_version
            || value(info, 8, 4) != sizeof(ProcessRetainMetadata)
            || value(info, 16, 4) != process_retain_physical_bytes
            || (value(info, 24, 4) & 0xffff0000U) != 0x03010000U
            || value(info, 28, 4) % 32 || value(info, 32, 4) < 128 || value(info, 32, 4) % 64
            || value(info, 28, 4) > process_retain_physical_bytes
            || value(info, 32, 4) > process_retain_physical_bytes - value(info, 28, 4)
            || !value(info, 36, 4) || value(info, 36, 4) > value(info, 32, 4) / 2 - 32
            || !value(info, 40, 4) || value(info, 48, 4) < unsigned(ProcessRetainState::awaiting_authorization)
            || value(info, 48, 4) > unsigned(ProcessRetainState::fault) || (value(info, 52, 4) & ~1U)
            || value(info, 56, 4) != process_retain_snapshot_address || value(info, 60, 4))
            throw std::runtime_error("Invalid native retain snapshot descriptor");
        const auto text = std::span<const std::uint8_t>(info).subspan(64, 64);
        const auto end = std::find(text.begin(), text.end(), 0);
        if (end == text.begin() || end == text.end()) throw std::runtime_error("Invalid native retain identity");
        std::uint32_t owner = 2166136261U;
        for (auto at = text.begin(); at != end; ++at) {
            if (*at < 0x20 || *at == 0x7f) throw std::runtime_error("Invalid native retain identity");
            owner = (owner ^ *at) * 16777619U;
        }
        if (owner != value(info, 40, 4)) throw std::runtime_error("Native retain identity and owner disagree");
        Bytes bytes;
        bytes.reserve(process_retain_physical_bytes);
        for (unsigned at = 0; at < process_retain_physical_bytes; at += 4096) {
            const auto chunk = connection_->port.read(connection_->target, Connection::memory_group,
                process_retain_snapshot_address + at, std::min(4096U, process_retain_physical_bytes - at));
            bytes.insert(bytes.end(), chunk.begin(), chunk.end());
        }
        const auto after = connection_->port.read(connection_->target, Connection::memory_group,
            process_retain_metadata_address, sizeof(ProcessRetainMetadata));
        if (info != after) continue;
        const auto program = connection_->port.read(connection_->target, Connection::memory_group,
            Connection::boot_tag_offset, 8);
        if (value(program, 0, 4) != initial.boot_tag || value(program, 4, 4) != process_sketch_signature)
            throw std::runtime_error("The controller program changed while reading its retain snapshot");
        auto crc = 0xffffffffU;
        for (const auto byte : bytes) crc = process_crc_byte(crc, byte);
        crc ^= 0xffffffffU;
        if (crc != value(info, 20, 4)) throw std::runtime_error("Native retain physical snapshot CRC mismatch");
        ProcessRetainMetadata metadata{};
        metadata.magic=value(info,0,4); metadata.version=value(info,4,4); metadata.header_bytes=value(info,8,4);
        metadata.sequence=value(info,12,4); metadata.physical_bytes=value(info,16,4); metadata.snapshot_crc=crc;
        metadata.object_id=value(info,24,4); metadata.reservation_offset=value(info,28,4);
        metadata.reservation_bytes=value(info,32,4); metadata.payload_bytes=value(info,36,4); metadata.owner_id=owner;
        metadata.native_error=value(info,44,4); metadata.state=ProcessRetainState(value(info,48,4));
        metadata.flags=value(info,52,4); metadata.snapshot_address=value(info,56,4);
        std::copy(text.begin(),text.end(),metadata.identity);
        return {initial,metadata,std::move(bytes)};
    }
    throw std::runtime_error("Native retain snapshot changed during every read attempt");
}

RetainSnapshot OutputReceiver::authorize_retain(const RetainSnapshot& backed_up)
{
    if (!backed_up.program.extended || backed_up.program.kind != ProgramKind::sketch
        || backed_up.metadata.state != ProcessRetainState::awaiting_authorization
        || backed_up.bytes.size() != process_retain_physical_bytes)
        throw std::invalid_argument("Retain authorization requires the complete awaiting physical snapshot");
    const auto current = retain_snapshot();
    if (current.program.boot_tag != backed_up.program.boot_tag
        || current.program.fault || current.bytes != backed_up.bytes
        || std::memcmp(&current.metadata,&backed_up.metadata,sizeof(ProcessRetainMetadata)))
        throw std::runtime_error("The native retain reservation or snapshot changed after its backup");
    const auto& m=current.metadata;
    command_for_program(ProcessCommandKind::authorize_retain,m.reservation_offset,m.reservation_bytes,
            std::uint64_t(m.owner_id)|(std::uint64_t(m.snapshot_crc)<<32),current.program.boot_tag);
    auto ready=retain_snapshot();
    if (ready.program.boot_tag != current.program.boot_tag || ready.metadata.state != ProcessRetainState::ready
        || ready.metadata.native_error || ready.metadata.object_id != m.object_id
        || ready.metadata.reservation_offset != m.reservation_offset || ready.metadata.reservation_bytes != m.reservation_bytes
        || ready.metadata.payload_bytes != m.payload_bytes || ready.metadata.owner_id != m.owner_id
        || std::strcmp(ready.metadata.identity,m.identity) || ready.metadata.snapshot_crc != m.snapshot_crc
        || ready.bytes != current.bytes)
        throw std::runtime_error("The controller did not confirm the authorized native retain reservation");
    return ready;
}

void OutputReceiver::command(ProcessCommandKind operation, std::uint32_t index, std::uint32_t scalar, std::uint64_t number)
{
    command_for_program(operation,index,scalar,number,std::nullopt);
}

void OutputReceiver::command_for_program(ProcessCommandKind operation, std::uint32_t index, std::uint32_t scalar,
                                         std::uint64_t number, std::optional<std::uint32_t> required_tag)
{
    std::uint32_t sequence, expected_tag;
    {
        std::scoped_lock lock(ads_router_mutex);
        const auto state = connection_->status();
        if (!state.extended || state.kind != ProgramKind::sketch) throw std::runtime_error("Select an extended standalone program before changing its variables");
        if(required_tag && state.boot_tag!=*required_tag) throw std::runtime_error("The controller program changed after its retain backup");
        const auto info = connection_->port.read(connection_->target, Connection::memory_group, process_image_control_address, sizeof(ProcessRuntimeStatus));
        expected_tag = state.boot_tag;
        sequence = value(info, 76, 4) + 1U;
        if (!sequence) sequence = 1;
        ProcessRuntimeCommand command{sequence, operation, index, scalar, std::uint32_t(number), std::uint32_t(number >> 32), state.boot_tag, 0};
        command.checksum = process_command_checksum(command);
        Bytes bytes;
        for (const auto word : {command.sequence, std::uint32_t(command.operation), command.index, command.scalar, command.value_low,
                               command.value_high, command.boot_tag, command.checksum}) append(bytes, word, 4);
        connection_->port.write(connection_->target, Connection::memory_group, process_command_address, bytes);
    }
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    do {
        {
            std::scoped_lock lock(ads_router_mutex);
            const auto received=connection_->snapshot({},expected_tag,true);
            if(received) {
                const auto& reply=(*received)[1];
                if(value(reply,76,4)==sequence) {
                    if(value(reply,80,4))throw std::runtime_error("Controller rejected program command ("+std::to_string(value(reply,80,4))+")");
                    return;
                }
            }
        }
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("The standalone program did not acknowledge the diagnostic command");
}
}
