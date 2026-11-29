#pragma once

#include "cx7000/gateway.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace cx7000 {
using NativeBytes = std::vector<std::uint8_t>;

struct NativePdoEntry {
    unsigned bit_offset{}, bit_length{}, index{}, subindex{};
    std::string name, data_type;
};
struct NativePdo {
    unsigned index{};
    std::string name;
    bool fixed{}, mandatory{}, output{};
    std::optional<unsigned> manager;
    std::vector<unsigned> excludes;
    std::vector<NativePdoEntry> entries;
};
struct NativeSyncManager {
    unsigned number{};
    std::string usage;
    unsigned start_address{}, control_byte{}, default_bytes{}, pdo_bits{};
    bool enabled{true}, op_only{};
    std::vector<NativePdo> pdos;
};
struct NativeFmmu { unsigned number{}; std::string usage; bool op_only{}; };
struct NativeCoeWrite {
    std::vector<std::string> transitions;
    unsigned index{}, subindex{};
    NativeBytes data;
    std::string comment;
    bool complete_access{}, adaptive{};
};
struct NativeMailbox {
    std::vector<std::string> protocols;
    std::map<std::string, std::string> coe_options;
    std::array<std::uint16_t, 4> bootstrap{};
    std::vector<NativeCoeWrite> writes;
    bool data_link_layer{}, diagnostics{};
};
struct NativeDcMode {
    std::string name;
    std::uint32_t assign_activate{}, cycle_time_sync0{}, shift_time_sync0{}, cycle_time_sync1{}, shift_time_sync1{};
    std::int32_t cycle_factor0{}, cycle_factor1{}, shift_factor0{}, shift_factor1{};
    std::uint32_t task_cycle_ns{};
    bool resolved{}, reference_clock{};
};
struct NativeProfileOptions {
    // Empty uses the explicit Sm attributes from the exact-revision ESI.
    std::map<unsigned, std::vector<unsigned>> pdo_assignment;
    std::string dc_mode; // Empty selects ordinary free-run operation.
    bool diagnostics{};
    bool description_only{}; // Metadata for selection UIs; cannot be compiled or synthesized.
};
struct NativeProfile {
    Identity identity;
    std::string model, physics, revision_check;
    std::vector<NativeSyncManager> sync_managers;
    std::vector<NativeFmmu> fmmus;
    std::vector<NativePdo> available_pdos;
    std::optional<NativeMailbox> mailbox;
    std::vector<NativeDcMode> dc_modes;
    std::optional<NativeDcMode> selected_dc;
    bool description_only{};
};
struct NativeSmRegister {
    unsigned sm_register{};
    std::array<std::uint8_t, 8> sm_data{};
    bool sm_op_only{};
};
struct NativeProcessRegion : NativeSmRegister {
    unsigned position{};
    std::string model, usage;
    unsigned logical_address{}, byte_length{}, bit_length{}, fmmu_register{};
    std::array<std::uint8_t, 16> fmmu_data{};
    bool fmmu_op_only{};
    std::vector<NativeSmRegister> additional_sync_managers;
    std::vector<NativePdo> pdos;
};

NativeProfile parse_native_profile(std::string_view esi_xml, const Identity& identity,
                                   const NativeProfileOptions& options = {});
NativeProfile load_native_profile(const std::filesystem::path& catalog, const Identity& identity,
                                  const NativeProfileOptions& options = {});
std::vector<NativeProfile> load_native_profiles(const std::filesystem::path& catalog,
                                               std::span<const Identity> identities,
                                               std::span<const NativeProfileOptions> options = {});
std::vector<Channel> native_profile_channels(std::span<const NativeProfile> profiles, bool with_onboard = true);
NativeDcMode resolve_native_dc_mode(const NativeDcMode& mode, std::uint32_t task_cycle_ns, bool reference_clock = false);
std::vector<NativeProcessRegion> native_process_map(std::span<const NativeProfile> profiles);
std::array<std::uint8_t, 8> native_sm_register(unsigned start, unsigned bytes, unsigned control, bool enabled = true);
std::array<std::uint8_t, 16> native_fmmu_register(unsigned logical_address, unsigned bits,
                                                unsigned physical_address, bool output = false, unsigned logical_bit = 0);

struct NativeStartupCommand {
    unsigned transition{}, station{}, register_address{}, irq{}, command_flags{}, command{}, address_field{};
    unsigned flags{}, timeout_ms{}, retries{}, reserved{};
    NativeBytes data, expected, mask;
    std::string comment;
};
std::vector<NativeStartupCommand> read_native_startup(std::span<const std::uint8_t> slave_payload);
NativeBytes replace_native_startup(std::span<const std::uint8_t> slave_payload,
                                   std::span<const NativeStartupCommand> commands);
NativeBytes encode_native_mailbox(const NativeProfile& profile, unsigned station);
// Templates supply platform startup framing, never terminal-specific PDO data.
NativeBytes synthesize_native_profile(std::span<const std::uint8_t> input_template,
                                     std::span<const std::uint8_t> output_template,
                                     const NativeProfile& profile,
                                     std::span<const NativeProcessRegion> regions);
}
