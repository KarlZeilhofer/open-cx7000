#pragma once

#include "cx7000/ads.hpp"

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
};

struct View {
    Bus bus;
    std::vector<Channel> channels;
    bool simulated{}, active{};
    std::chrono::milliseconds timeout{500};
    std::vector<std::uint64_t> values;
    std::vector<bool> overridden;
};

constexpr std::int64_t min_watchdog_ms = 100;
constexpr std::int64_t max_watchdog_ms = 86'400'000;
constexpr unsigned modbus_unit = 1;
std::string_view type_name(Type type);
std::string_view area_name(Area area);
unsigned register_width(Type type);
std::string format_value(Type type, std::uint64_t raw);
std::uint64_t parse_value(Type type, std::string_view text);
std::string export_json(const View& state, std::string_view address, unsigned port);
std::string export_cpp(const View& state);
std::vector<std::string> cpp_pin_names(const View& state);
std::string_view raw_range(Type type);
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
    explicit Gateway(bool simulated);
    void preview(Bus bus, std::vector<Channel> channels);
    void rename(const std::string& id, const std::string& name);
    void timeout(std::chrono::milliseconds timeout);
    void activate();
    void deactivate();
    void override_value(const std::string& id, const std::optional<std::string>& value);
    View view();
    std::vector<std::uint16_t> read(Area area, unsigned address, unsigned count);
    void write(Area area, unsigned address, std::span<const std::uint16_t> values);

private:
    using Clock = std::chrono::steady_clock;
    struct Output {
        std::uint64_t desired{};
        std::optional<std::uint64_t> forced;
        std::optional<Clock::time_point> written;
    };
    void update(Clock::time_point now);
    std::size_t channel(std::string_view id) const;
    void require_active() const;
    std::mutex mutex_;
    View state_;
    std::vector<Output> outputs_;
};
}
