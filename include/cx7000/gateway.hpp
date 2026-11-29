#pragma once

#include "cx7000/ads.hpp"
#include "cx7000/watchdog.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>

namespace cx7000 {
enum class Type { boolean, i8, u8, i16, u16, i32, u32, i64, u64, f32, f64 };
enum class Area { coil, discrete, holding, input };
struct Channel {
    std::string id;
    std::string name;
    std::string terminal;
    bool output{};
    Type type{};
    unsigned station{};
    unsigned pdo{}, index{}, subindex{};
    unsigned bit_offset{}, bit_length{};
    Area area{};
    unsigned address{};
    std::optional<unsigned> receiver_bit;
};

struct View {
    Bus bus;
    std::vector<Channel> channels;
    bool simulated{}, active{}, simulated_link{true};
    bool standalone{}, program_running{};
    bool program_extended{};
    std::uint32_t program_fault{}, last_cycle_us{}, max_cycle_us{};
    std::chrono::milliseconds timeout{500};
    std::vector<std::uint64_t> values;
    std::vector<bool> overridden;
    std::vector<std::optional<std::uint64_t>> manual_values;
    std::string hardware_error;
};

inline bool channel_available(const View& view, const Channel& channel)
{
    return view.active && (view.simulated || channel.receiver_bit.has_value());
}

constexpr unsigned modbus_unit = 1;
constexpr auto output_image_period = std::chrono::milliseconds(50);
std::string_view type_name(Type type);
std::string_view area_name(Area area);
unsigned register_width(Type type);
std::string format_value(Type type, std::uint64_t raw);
std::uint64_t parse_value(Type type, std::string_view text);
std::string export_json(const View& state, std::string_view address, unsigned port);
std::string live_json(const View& state);
std::string export_cpp(const View& state);
std::vector<std::string> cpp_pin_names(const View& state);
std::string_view raw_range(Type type);
std::string raw_range(const Channel& channel);
std::string_view physical_signal(const Channel& channel);
std::string export_markdown(const View& state, std::string_view address, unsigned port);
std::vector<Channel> onboard_channels();
std::vector<Channel> catalog_channels(Bus& bus, const std::filesystem::path& catalog);

class ModbusError : public std::runtime_error {
public:
    ModbusError(unsigned code, const std::string& text) : std::runtime_error(text), code(code) {}
    unsigned code;
};

class Gateway {
public:
    using Clock = std::chrono::steady_clock;

    explicit Gateway(bool simulated);
    void select_simulator();
    void preview(Bus bus, std::vector<Channel> channels, bool simulated = false);
    void rename(const std::string& id, const std::string& name);
    void timeout(std::chrono::milliseconds timeout);
    void activate(std::optional<ProgramKind> expected = std::nullopt);
    void deactivate();
    void set_program_running(bool running);
    ProgramDiagnostics program_diagnostics();
    void set_program_variable(unsigned index, unsigned scalar, std::string_view value);
    void set_program_budget(std::chrono::milliseconds budget, bool hard = false);
    void clear_program_log();
    void set_simulated_link(bool connected);
    void cycle(Clock::time_point now = Clock::now());
    void set_override_enabled(const std::string& id, bool enabled);
    void set_override_value(const std::string& id, std::string_view value);
    View view();
    std::vector<std::uint16_t> read(Area area, unsigned address, unsigned count);
    void write(Area area, unsigned address, std::span<const std::uint16_t> values);

private:
    struct Output {
        std::uint64_t desired{};
        std::optional<Clock::time_point> written;
    };
    std::size_t channel(std::string_view id) const;
    std::size_t override_channel(std::string_view id) const;
    void require_active() const;
    void reset_outputs();
    std::uint64_t desired_value(std::size_t i, Clock::time_point now);
    void cycle_receiver(Clock::time_point now);
    void apply_receiver_status(const ReceiverStatus& status);
    std::mutex runtime_mutex_;
    std::mutex mutex_;
    View state_;
    std::vector<Output> outputs_;
    OutputWatchdog simulated_watchdog_;
    std::uint32_t sequence_{};
    std::unique_ptr<OutputReceiver> receiver_;
    std::uint32_t last_acknowledged_{};
    Clock::time_point last_acknowledgment_{};
    bool extended_receiver_{};
    std::size_t output_image_bytes_{};
};
}
