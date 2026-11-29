#pragma once

#include "cx7000/discovery.hpp"
#include "cx7000/process_wire.hpp"

#include <chrono>
#include <compare>
#include <cstdint>
#include <memory>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace cx7000 {
class BootTransport;
std::unique_ptr<BootTransport> connect_boot_transport(const Device& controller,
                                                      const std::string& local_net_id);

struct Identity {
    std::uint32_t vendor{}, product{}, revision{};
    auto operator<=>(const Identity&) const = default;
};

struct Terminal {
    unsigned position{};
    unsigned station{};
    Identity identity;
    std::uint32_t serial{};
    std::uint8_t state{};
    std::string model;
    std::map<unsigned, std::vector<unsigned>> pdo_assignment{};
    std::string dc_mode{};
};

struct Bus {
    Device controller;
    std::string master_net_id;
    std::optional<unsigned> physical_count;
    std::vector<Terminal> configured;
    std::string local_net_id;
};

Bus inspect_bus(const Device& controller, const std::string& local_net_id);

struct TerminalAlStatus {
    std::optional<std::uint16_t> status, code;
    std::string read_error;
    std::optional<std::uint8_t> master_status{}, link_status{};
    bool operational() const { return status && (*status & 0x1f) == 8; }
};

struct BusAlStatus {
    std::optional<unsigned> physical_count;
    std::vector<TerminalAlStatus> terminals; // Indexed by physical position, starting at position 1.
    std::string read_error;
};

BusAlStatus read_bus_al_status(const Bus& expected);
bool install_route(const Device& controller, const std::string& host,
                   const std::string& local_net_id, const std::string& username,
                   const std::string& password);

enum class ProgramKind { io, sketch };
inline constexpr std::uint32_t custom_sketch_signature = 0x43585301U;

struct ReceiverStatus {
    std::uint32_t acknowledged;
    std::uint32_t inputs;
    std::uint32_t outputs;
    std::uint32_t boot_tag;
    ProgramKind kind{ProgramKind::io};
    bool running{true};
    bool extended{};
    std::vector<std::uint8_t> input_image, output_image;
    std::uint32_t fault{}, last_cycle_us{}, max_cycle_us{};
};

struct ProgramVariable {
    std::uint32_t index;
    std::string name;
    ProcessImageScalar scalar;
    bool readonly;
    std::uint64_t value;
};
struct ProgramLog {
    std::uint32_t sequence, clock_ms;
    std::string message;
    std::uint32_t scalar, flags;
    std::uint64_t value;
};
struct ProgramDiagnostics {
    ReceiverStatus state;
    std::uint32_t cycles{}, budget_ms{}, overruns{}, setup_count{}, features{}, log_overwrites{};
    std::uint32_t hard_watchdog_ms{}, native_service_error{}, native_watchdog_active{};
    std::vector<ProgramVariable> variables;
    std::vector<ProgramLog> log;
};

struct RetainSnapshot {
    ReceiverStatus program;
    ProcessRetainMetadata metadata{};
    std::vector<std::uint8_t> bytes;
};

// Transport for the 32-bit process image in the supported PLC boot reference.
// The caller owns the mapping of channels into the bitmaps and is the sole writer.
class OutputReceiver {
public:
    OutputReceiver(const Device& controller, const std::string& local_net_id,
                   std::optional<std::uint32_t> boot_tag = std::nullopt, bool accept_sketch = false);
    ~OutputReceiver();

    ReceiverStatus status() const;
    ReceiverStatus send(std::chrono::milliseconds timeout, std::uint32_t outputs);
    ReceiverStatus send(std::chrono::milliseconds timeout, std::span<const std::uint8_t> outputs);
    ReceiverStatus set_sketch_running(bool running);
    ProgramDiagnostics diagnostics() const;
    // The immutable physical baseline is published before user constructors at
    // program startup. The installer must durably back it up before authorizing.
    RetainSnapshot retain_snapshot() const;
    RetainSnapshot authorize_retain(const RetainSnapshot& backed_up_snapshot);
    void command(ProcessCommandKind operation, std::uint32_t index = 0, std::uint32_t scalar = 0, std::uint64_t value = 0);

private:
    void command_for_program(ProcessCommandKind, std::uint32_t index, std::uint32_t scalar,
                             std::uint64_t value, std::optional<std::uint32_t> required_tag);
    struct Connection;
    std::unique_ptr<Connection> connection_;
};
}
