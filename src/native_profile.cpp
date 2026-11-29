#include "cx7000/native_profile.hpp"

#include <tinyxml2.h>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>

namespace cx7000 {
namespace {
using tinyxml2::XMLElement;
using Span = std::span<const std::uint8_t>;
[[noreturn]] void invalid(std::string message) { throw std::runtime_error("CX7000 native profile: " + message); }
std::string_view trim(std::string_view value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}
std::string_view content(const XMLElement* node) { return node && node->GetText() ? trim(node->GetText()) : std::string_view{}; }
std::string_view text(const XMLElement* node, const char* name) { return content(node ? node->FirstChildElement(name) : nullptr); }
std::string_view attr(const XMLElement* node, const char* name)
{
    const auto* value = node ? node->Attribute(name) : nullptr;
    return value ? trim(value) : std::string_view{};
}
unsigned number(std::string_view value)
{
    value = trim(value);
    unsigned base = 10;
    if (value.starts_with("#x") || value.starts_with("0x")) { base = 16; value.remove_prefix(2); }
    std::int64_t result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result, base);
    if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()
        || result < INT32_MIN || result > UINT32_MAX) invalid("invalid ESI integer");
    return static_cast<unsigned>(result);
}
unsigned attribute_number(const XMLElement* node, const char* name, unsigned fallback = 0)
{
    const auto value = attr(node, name);
    return value.empty() ? fallback : number(value);
}
bool flag(const XMLElement* node, const char* name, bool fallback = false)
{
    const auto value = attr(node, name);
    if (value.empty()) return fallback;
    if (value == "1" || value == "true") return true;
    if (value == "0" || value == "false") return false;
    invalid("invalid ESI boolean attribute");
}
Span part(Span bytes, std::size_t offset, std::size_t count)
{
    if (offset > bytes.size() || count > bytes.size() - offset) invalid("truncated binary startup record");
    return bytes.subspan(offset, count);
}
unsigned le(Span bytes, std::size_t offset, unsigned width = 4)
{
    unsigned value = 0;
    for (unsigned i = 0; i < width; ++i) value |= unsigned(part(bytes, offset, width)[i]) << (8 * i);
    return value;
}
void put(NativeBytes& bytes, unsigned value, unsigned width = 4)
{
    for (unsigned i = 0; i < width; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
void patch(NativeBytes& bytes, std::size_t offset, unsigned value, unsigned width = 4)
{
    part(bytes, offset, width);
    for (unsigned i = 0; i < width; ++i) bytes[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
}
NativeBytes unhex(std::string_view value)
{
    NativeBytes bytes;
    std::string compact;
    for (const auto ch : value) if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') compact += ch;
    if (compact.size() % 2) invalid("odd-length ESI binary data");
    for (std::size_t i = 0; i < compact.size(); i += 2) {
        unsigned byte{};
        const auto parsed = std::from_chars(compact.data() + i, compact.data() + i + 2, byte, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != compact.data() + i + 2) invalid("invalid ESI binary data");
        bytes.push_back(static_cast<std::uint8_t>(byte));
    }
    return bytes;
}
unsigned transition(std::string_view value)
{
    static const std::map<std::string_view, unsigned> values{{"IP",0x4000},{"PS",2},{"SO",16},{"SP",8},{"OP",128},{"OS",32},{"PI",4},{"SI",64},{"OI",256},{"IB",512},{"BI",1024}};
    const auto found = values.find(value);
    if (found == values.end()) invalid("unsupported ESI state transition " + std::string(value));
    return found->second;
}
NativeProfile parse_device(const XMLElement* device, Identity identity, const NativeProfileOptions& options)
{
    NativeProfile profile;
    profile.identity = identity;
    profile.description_only = options.description_only;
    profile.model = text(device, "Type");
    profile.physics = attr(device, "Physics");
    profile.revision_check = attr(device->FirstChildElement("Type"), "CheckRevisionNo");
    if (profile.model.empty() || profile.model.size() >= 32 || profile.model.find('\0') != std::string::npos) invalid("terminal name does not fit the native identity field");
    for (auto* sm = device->FirstChildElement("Sm"); sm; sm = sm->NextSiblingElement("Sm")) {
        NativeSyncManager manager;
        manager.number = profile.sync_managers.size();
        manager.usage = content(sm);
        manager.start_address = attribute_number(sm, "StartAddress", UINT32_MAX);
        manager.control_byte = attribute_number(sm, "ControlByte", UINT32_MAX);
        manager.default_bytes = attribute_number(sm, "DefaultSize", UINT32_MAX);
        manager.enabled = flag(sm, "Enable", true);
        manager.op_only = flag(sm, "OpOnly");
        if (manager.number >= 16) invalid("more than 16 SyncManagers are not supported by the ESC format");
        profile.sync_managers.push_back(std::move(manager));
    }
    for (auto* fmmu = device->FirstChildElement("Fmmu"); fmmu; fmmu = fmmu->NextSiblingElement("Fmmu")) {
        if (profile.fmmus.size() >= 16) invalid("more than 16 FMMUs are not supported by the ESC format");
        profile.fmmus.push_back({static_cast<unsigned>(profile.fmmus.size()), std::string(content(fmmu)), flag(fmmu, "OpOnly")});
    }
    std::set<std::pair<bool, unsigned>> pdo_ids;
    for (auto* node = device->FirstChildElement(); node; node = node->NextSiblingElement()) {
        const std::string_view tag = node->Name();
        if (tag != "TxPdo" && tag != "RxPdo") continue;
        NativePdo pdo;
        pdo.output = tag == "RxPdo";
        pdo.index = number(text(node, "Index"));
        if (pdo.index > 0xffff || !pdo_ids.emplace(pdo.output, pdo.index).second) invalid("invalid or duplicate PDO index");
        pdo.name = text(node, "Name"); pdo.fixed = flag(node, "Fixed"); pdo.mandatory = flag(node, "Mandatory");
        if (!attr(node, "Sm").empty()) pdo.manager = number(attr(node, "Sm"));
        if (flag(node, "Virtual")) {
            if (pdo.manager && !options.description_only) invalid("virtual default PDO requires an explicit device configuration");
            continue;
        }
        for (auto* exclude = node->FirstChildElement("Exclude"); exclude; exclude = exclude->NextSiblingElement("Exclude")) pdo.excludes.push_back(number(content(exclude)));
        unsigned bits = 0;
        for (auto* entry = node->FirstChildElement("Entry"); entry; entry = entry->NextSiblingElement("Entry")) {
            const auto width = number(text(entry, "BitLen")), index = number(text(entry, "Index"));
            const auto sub = text(entry, "SubIndex").empty() ? 0 : number(text(entry, "SubIndex"));
            if (!width || width > 0xffff || index > 0xffff || sub > 255 || bits > 0xffff * 8U - width) invalid("invalid PDO entry extent");
            pdo.entries.push_back({bits, width, index, sub, std::string(text(entry, "Name")), std::string(text(entry, "DataType"))});
            bits += width;
        }
        if (pdo.entries.empty()) invalid("PDO has no literal entries");
        profile.available_pdos.push_back(std::move(pdo));
    }
    if (!options.description_only) {
    std::map<unsigned,std::vector<unsigned>> mode_assignment;
    if (!options.dc_mode.empty()) {
        const auto* dc=device->FirstChildElement("Dc");
        const XMLElement* selected_mode=nullptr;
        for(auto* mode=dc?dc->FirstChildElement("OpMode"):nullptr;mode;mode=mode->NextSiblingElement("OpMode")) {
            if(text(mode,"Name")==options.dc_mode){selected_mode=mode;break;}
        }
        if(!selected_mode)invalid("selected distributed-clock mode is absent from the ESI");
        if(selected_mode->FirstChildElement("VendorSpecific"))invalid("selected DC mode requires unsupported vendor-specific PDO generation");
        for(auto* sm=selected_mode->FirstChildElement("Sm");sm;sm=sm->NextSiblingElement("Sm")){
            const auto manager=attribute_number(sm,"No",UINT32_MAX);
            if(manager>=profile.sync_managers.size())invalid("DC mode refers to an invalid SyncManager");
            auto& indexes=mode_assignment[manager];
            for(auto* pdo=sm->FirstChildElement("Pdo");pdo;pdo=pdo->NextSiblingElement("Pdo")){
                if(attribute_number(pdo,"OSFac",1)!=1)invalid("oversampled PDO arrays require an explicit scalar process profile");
                indexes.push_back(number(content(pdo)));
            }
        }
    }
    std::set<std::pair<bool, unsigned>> selected;
    for (auto& manager : profile.sync_managers) {
        if (manager.usage != "Inputs" && manager.usage != "Outputs") continue;
        const auto configured = options.pdo_assignment.find(manager.number);
        std::vector<unsigned> desired;
        if (configured != options.pdo_assignment.end()) desired = configured->second;
        else if(mode_assignment.contains(manager.number))desired=mode_assignment.at(manager.number);
        else for (const auto& pdo : profile.available_pdos) if (pdo.manager == manager.number) desired.push_back(pdo.index);
        const bool explicit_selection=configured!=options.pdo_assignment.end()||mode_assignment.contains(manager.number);
        if(explicit_selection)manager.enabled=!desired.empty();
        for (const auto index : desired) {
            const auto found = std::find_if(profile.available_pdos.begin(), profile.available_pdos.end(), [&](const auto& pdo) {
                return pdo.index == index && pdo.output == (manager.usage == "Outputs");
            });
            if (found == profile.available_pdos.end() || !selected.emplace(found->output, index).second) invalid("invalid or duplicate selected PDO");
            auto pdo = *found;
            pdo.manager = manager.number;
            for (auto& entry : pdo.entries) { entry.bit_offset += manager.pdo_bits; }
            for (const auto& entry : found->entries) manager.pdo_bits += entry.bit_length;
            manager.pdos.push_back(std::move(pdo));
        }
        if (manager.pdo_bits && (!manager.enabled || manager.start_address > 0xffff || manager.control_byte > 255
            || (manager.default_bytes != UINT32_MAX && manager.default_bytes != (manager.pdo_bits + 7) / 8))) {
            // Explicit PDO assignment is allowed to change the process length.
            if (!explicit_selection || !manager.enabled || manager.start_address > 0xffff || manager.control_byte > 255) invalid("ambiguous or disabled process SyncManager settings");
        }
    }
    for (const auto& [manager, pdos] : options.pdo_assignment) {
        if (manager >= profile.sync_managers.size() || (profile.sync_managers[manager].usage != "Inputs" && profile.sync_managers[manager].usage != "Outputs")) invalid("PDO selection refers to an invalid process SyncManager");
    }
    for (const auto& pdo : profile.available_pdos) {
        const bool included = selected.contains({pdo.output, pdo.index});
        if (pdo.mandatory && !included) invalid("mandatory PDO is absent from the selected assignment");
        if (included) for (const auto excluded : pdo.excludes) if (selected.contains({pdo.output, excluded})) invalid("selected PDOs exclude each other");
    }
    if (selected.empty() && !profile.available_pdos.empty()) invalid("ESI has no unambiguous default PDO assignment; select PDOs explicitly");
    }
    if (const auto* mailbox = device->FirstChildElement("Mailbox")) {
        NativeMailbox box;
        box.data_link_layer = flag(mailbox, "DataLinkLayer"); box.diagnostics = options.diagnostics;
        for (auto* protocol = mailbox->FirstChildElement(); protocol; protocol = protocol->NextSiblingElement()) box.protocols.emplace_back(protocol->Name());
        const auto* coe = mailbox->FirstChildElement("CoE");
        for (auto* option = coe ? coe->FirstAttribute() : nullptr; option; option = option->Next()) box.coe_options.emplace(option->Name(), option->Value());
        for (auto* command = coe ? coe->FirstChildElement("InitCmd") : nullptr; command; command = command->NextSiblingElement("InitCmd")) {
            NativeCoeWrite write;
            write.index = number(text(command, "Index")); write.subindex = number(text(command, "SubIndex"));
            write.complete_access = flag(command, "CompleteAccess");
            const auto* data = command->FirstChildElement("Data");
            if (!data || write.index > 0xffff || write.subindex > 255) invalid("invalid literal CoE startup download");
            write.adaptive = flag(data, "AdaptAutomatically"); write.data = unhex(content(data)); write.comment = text(command, "Comment");
            for (auto* state = command->FirstChildElement("Transition"); state; state = state->NextSiblingElement("Transition")) {
                transition(content(state)); write.transitions.emplace_back(content(state));
            }
            if (write.transitions.empty()) invalid("CoE startup download has no transition");
            for (auto* field = command->FirstChildElement(); field; field = field->NextSiblingElement()) {
                const std::string_view name = field->Name();
                if (name != "Transition" && name != "Index" && name != "SubIndex" && name != "Data" && name != "Comment") invalid("CoE startup command contains an unsupported dynamic field");
            }
            box.writes.push_back(std::move(write));
        }
        const auto bootstrap = unhex(text(device->FirstChildElement("Eeprom"), "BootStrap"));
        if (!bootstrap.empty() && bootstrap.size() != 8) invalid("invalid bootstrap mailbox settings");
        for (unsigned i = 0; i < bootstrap.size() / 2; ++i) box.bootstrap[i] = static_cast<std::uint16_t>(le(bootstrap, i * 2, 2));
        profile.mailbox = std::move(box);
    }
    if(!options.description_only){
        for(const auto& manager:profile.sync_managers){
            if(manager.usage!="Inputs"&&manager.usage!="Outputs")continue;
            std::vector<unsigned> original,configured;
            for(const auto& pdo:profile.available_pdos)if(pdo.manager==manager.number)original.push_back(pdo.index);
            for(const auto& pdo:manager.pdos)configured.push_back(pdo.index);
            if(original!=configured){
                bool assignable=false;
                if(profile.mailbox){const auto found=profile.mailbox->coe_options.find("PdoAssign");assignable=found!=profile.mailbox->coe_options.end()&&(found->second=="1"||found->second=="true");}
                if(!assignable)invalid("selected PDO assignment differs from a fixed or non-configurable device profile");
            }
        }
    }
    if (const auto* dc = device->FirstChildElement("Dc")) {
        for (auto* mode = dc->FirstChildElement("OpMode"); mode; mode = mode->NextSiblingElement("OpMode")) {
            const auto value = [&](const char* key) { return text(mode, key).empty() ? 0 : number(text(mode, key)); };
            NativeDcMode parsed{std::string(text(mode,"Name")),value("AssignActivate"),value("CycleTimeSync0"),value("ShiftTimeSync0"),value("CycleTimeSync1"),value("ShiftTimeSync1")};
            parsed.cycle_factor0=static_cast<std::int32_t>(attribute_number(mode->FirstChildElement("CycleTimeSync0"),"Factor"));
            parsed.cycle_factor1=static_cast<std::int32_t>(attribute_number(mode->FirstChildElement("CycleTimeSync1"),"Factor"));
            parsed.shift_factor0=static_cast<std::int32_t>(attribute_number(mode->FirstChildElement("ShiftTimeSync0"),"Factor"));
            parsed.shift_factor1=static_cast<std::int32_t>(attribute_number(mode->FirstChildElement("ShiftTimeSync1"),"Factor"));
            profile.dc_modes.push_back(std::move(parsed));
        }
    }
    if (!options.dc_mode.empty()) {
        const auto mode = std::find_if(profile.dc_modes.begin(), profile.dc_modes.end(), [&](const auto& dc) { return dc.name == options.dc_mode; });
        if (mode == profile.dc_modes.end()) invalid("selected distributed-clock mode is absent from the ESI");
        profile.selected_dc = *mode;
    }
    return profile;
}
const XMLElement* find_device(tinyxml2::XMLDocument& doc, std::string_view xml, const Identity& identity)
{
    if (doc.Parse(xml.data(), xml.size()) != tinyxml2::XML_SUCCESS) invalid("malformed ESI XML");
    const auto* root = doc.FirstChildElement("EtherCATInfo");
    if (!root || number(text(root->FirstChildElement("Vendor"),"Id")) != identity.vendor) return nullptr;
    const auto* descriptions = root->FirstChildElement("Descriptions");
    const auto* devices = descriptions ? descriptions->FirstChildElement("Devices") : nullptr;
    for (const auto* device = devices ? devices->FirstChildElement("Device") : nullptr; device; device = device->NextSiblingElement("Device")) {
        const auto* type = device->FirstChildElement("Type");
        if (attr(type,"ProductCode").empty() || attr(type,"RevisionNo").empty()) continue;
        if (number(attr(type,"ProductCode")) == identity.product && number(attr(type,"RevisionNo")) == identity.revision) return device;
    }
    return nullptr;
}
}

NativeProfile parse_native_profile(std::string_view xml, const Identity& identity, const NativeProfileOptions& options)
{
    tinyxml2::XMLDocument doc;
    const auto* device = find_device(doc,xml,identity);
    if (!device) invalid("exact terminal identity/revision is absent from the ESI");
    return parse_device(device,identity,options);
}

NativeProfile load_native_profile(const std::filesystem::path& catalog, const Identity& identity, const NativeProfileOptions& options)
{
    std::vector<std::filesystem::path> files;
    if (std::filesystem::is_regular_file(catalog)) files.push_back(catalog);
    else for (const auto& entry : std::filesystem::directory_iterator(catalog)) if (entry.is_regular_file() && entry.path().extension() == ".xml") files.push_back(entry.path());
    std::sort(files.begin(),files.end());
    for (const auto& file : files) {
        std::ifstream input(file, std::ios::binary);
        if (!input) invalid("could not read ESI catalog file");
        const std::string xml(std::istreambuf_iterator<char>{input},{});
        tinyxml2::XMLDocument doc;
        if (const auto* device = find_device(doc,xml,identity)) return parse_device(device,identity,options);
    }
    invalid("exact terminal identity/revision is absent from the ESI catalog");
}
std::vector<NativeProfile> load_native_profiles(const std::filesystem::path& catalog, std::span<const Identity> identities,
                                               std::span<const NativeProfileOptions> options)
{
    if (!options.empty() && options.size() != identities.size()) invalid("profile options must contain one entry per terminal position");
    std::vector<std::optional<NativeProfile>> resolved(identities.size());
    std::size_t remaining = identities.size();
    std::vector<std::filesystem::path> files;
    if (std::filesystem::is_regular_file(catalog)) files.push_back(catalog);
    else for (const auto& entry : std::filesystem::directory_iterator(catalog)) if (entry.is_regular_file() && entry.path().extension() == ".xml") files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    for (const auto& file : files) {
        if (!remaining) break;
        tinyxml2::XMLDocument doc;
        if (doc.LoadFile(file.c_str()) != tinyxml2::XML_SUCCESS) invalid("could not parse ESI catalog file " + file.filename().string());
        const auto* root = doc.FirstChildElement("EtherCATInfo");
        if (!root) continue;
        const auto vendor = number(text(root->FirstChildElement("Vendor"), "Id"));
        const auto* descriptions = root->FirstChildElement("Descriptions");
        const auto* devices = descriptions ? descriptions->FirstChildElement("Devices") : nullptr;
        for (auto* device = devices ? devices->FirstChildElement("Device") : nullptr; device; device = device->NextSiblingElement("Device")) {
            const auto* type = device->FirstChildElement("Type");
            if (attr(type, "ProductCode").empty() || attr(type, "RevisionNo").empty()) continue;
            const Identity identity{vendor, number(attr(type, "ProductCode")), number(attr(type, "RevisionNo"))};
            for (std::size_t i = 0; i < identities.size(); ++i) {
                if (resolved[i] || identities[i] != identity) continue;
                resolved[i] = parse_device(device, identity, options.empty() ? NativeProfileOptions{} : options[i]);
                --remaining;
            }
        }
    }
    if (remaining) invalid("at least one exact terminal identity/revision is absent from the ESI catalog");
    std::vector<NativeProfile> result;
    result.reserve(resolved.size());
    for (auto& profile : resolved) result.push_back(std::move(*profile));
    return result;
}

std::vector<Channel> native_profile_channels(std::span<const NativeProfile> profiles, bool with_onboard)
{
    auto channels = with_onboard ? onboard_channels() : std::vector<Channel>{};
    const auto scalar = [](std::string_view name, unsigned bits) -> Type {
        if ((name == "BOOL" || name == "BIT") && bits == 1) return Type::boolean;
        static const std::map<std::string_view, std::pair<Type, unsigned>> types{
            {"SINT",{Type::i8,8}},{"USINT",{Type::u8,8}},{"BYTE",{Type::u8,8}},
            {"INT",{Type::i16,16}},{"UINT",{Type::u16,16}},{"WORD",{Type::u16,16}},
            {"DINT",{Type::i32,32}},{"UDINT",{Type::u32,32}},{"DWORD",{Type::u32,32}},
            {"LINT",{Type::i64,64}},{"ULINT",{Type::u64,64}},{"LWORD",{Type::u64,64}},
            {"REAL",{Type::f32,32}},{"LREAL",{Type::f64,64}}
        };
        if (const auto found = types.find(name); found != types.end()) {
            const auto [type, width] = found->second;
            const bool integer_type = type != Type::f32 && type != Type::f64;
            if (bits == width || (integer_type && bits && bits <= width)) return type;
        }
        if ((name.starts_with("BIT") || name.empty()) && bits && bits <= 64) {
            return bits == 1 ? Type::boolean : bits <= 8 ? Type::u8 : bits <= 16 ? Type::u16 : bits <= 32 ? Type::u32 : Type::u64;
        }
        invalid("selected PDO contains a non-scalar or incompatible entry type " + std::string(name));
    };
    std::set<std::string> ids;
    for (unsigned i = 0; i < profiles.size(); ++i) {
        const auto& profile = profiles[i];
        if (profile.description_only) invalid("description-only profile cannot generate channels");
        for (bool output : {false, true}) for (const auto& manager : profile.sync_managers) {
            if (manager.usage != (output ? "Outputs" : "Inputs")) continue;
            for (const auto& pdo : manager.pdos) for (const auto& entry : pdo.entries) {
                if (!entry.index) continue;
                Channel channel;
                channel.id = "ebus." + std::to_string(i + 1) + (output ? ".rx." : ".tx.") + std::to_string(pdo.index)
                    + "." + std::to_string(entry.index) + "." + std::to_string(entry.subindex);
                if (!ids.insert(channel.id).second) invalid("selected PDO set repeats a channel identity");
                channel.name = pdo.name;
                if (!channel.name.empty() && !entry.name.empty()) channel.name += " / ";
                channel.name += entry.name;
                if (channel.name.empty()) channel.name = channel.id;
                channel.terminal = profile.model; channel.station = i + 1; channel.output = output;
                channel.type = scalar(entry.data_type, entry.bit_length); channel.pdo = pdo.index;
                channel.index = entry.index; channel.subindex = entry.subindex;
                channel.bit_offset = entry.bit_offset; channel.bit_length = entry.bit_length;
                channels.push_back(std::move(channel));
            }
        }
    }
    return channels;
}

std::array<std::uint8_t,8> native_sm_register(unsigned start, unsigned bytes, unsigned control, bool enabled)
{
    if (start > 0xffff || (!bytes && enabled) || bytes > 0xffff || bytes > 0x10000U - start || control > 255) invalid("SyncManager register values exceed ESC bounds");
    return {std::uint8_t(start),std::uint8_t(start>>8),std::uint8_t(bytes),std::uint8_t(bytes>>8),std::uint8_t(control),0,std::uint8_t(enabled),0};
}
std::array<std::uint8_t,16> native_fmmu_register(unsigned logical, unsigned bits, unsigned physical, bool output, unsigned logical_bit)
{
    if (logical_bit >= 8 || !bits || bits > 0xffffU * 8 - logical_bit || physical > 0xffff || (bits + 7) / 8 > 0x10000U - physical
        || std::uint64_t(logical) + (logical_bit + bits + 7) / 8 > (std::uint64_t{1} << 32)) invalid("FMMU register values exceed ESC bounds");
    const auto bytes = (logical_bit + bits + 7) / 8;
    return {std::uint8_t(logical),std::uint8_t(logical>>8),std::uint8_t(logical>>16),std::uint8_t(logical>>24),
        std::uint8_t(bytes),std::uint8_t(bytes>>8),std::uint8_t(logical_bit),std::uint8_t((logical_bit+bits-1)%8),
        std::uint8_t(physical),std::uint8_t(physical>>8),0,std::uint8_t(output?2:1),1,0,0,0};
}
NativeDcMode resolve_native_dc_mode(const NativeDcMode& source,std::uint32_t task_cycle_ns,bool reference_clock)
{
    if(!task_cycle_ns)invalid("distributed clocks require a nonzero master task period");
    auto mode=source;
    if(source.resolved){
        if(source.task_cycle_ns!=task_cycle_ns)invalid("resolved DC mode cannot be rebound to another task period");
        mode.reference_clock=reference_clock;return mode;
    }
    if(source.assign_activate>0xffff)invalid("DC activation exceeds the ESC register width");
    const auto cycle=[&](std::uint32_t literal,std::int32_t factor){
        const auto value=factor<0?std::uint64_t(task_cycle_ns)/std::uint64_t(-std::int64_t(factor))
            :factor>0?std::uint64_t(task_cycle_ns)*std::uint32_t(factor):0;
        if(value+literal>UINT32_MAX)invalid("distributed-clock cycle exceeds 32-bit ESC timing");
        return static_cast<std::uint32_t>(value+literal);
    };
    mode.cycle_time_sync0=cycle(source.cycle_time_sync0,source.cycle_factor0);
    if(mode.assign_activate&&!mode.cycle_time_sync0)invalid("activated distributed clock has no Sync0 cycle");
    const auto shift=[&](std::uint32_t literal,std::int32_t factor){
        const auto value=std::int64_t(static_cast<std::int32_t>(literal))+std::int64_t(factor)*mode.cycle_time_sync0;
        if(value<INT32_MIN||value>INT32_MAX)invalid("distributed-clock shift exceeds native signed timing bounds");
        return static_cast<std::int32_t>(value);
    };
    const auto shift0=shift(source.shift_time_sync0,source.shift_factor0),shift1=shift(source.shift_time_sync1,source.shift_factor1);
    mode.shift_time_sync0=static_cast<std::uint32_t>(shift0);
    mode.shift_time_sync1=static_cast<std::uint32_t>(shift1);
    if(source.cycle_factor1||source.cycle_time_sync1||source.shift_time_sync1||source.shift_factor1){
        const auto sync1=std::int64_t(cycle(source.cycle_time_sync1,source.cycle_factor1))
            +shift1-mode.cycle_time_sync0;
        if(sync1<0||sync1>UINT32_MAX)invalid("Sync1 delay is outside ESC timing bounds");
        mode.cycle_time_sync1=static_cast<std::uint32_t>(sync1);
    }else mode.cycle_time_sync1=0;
    mode.task_cycle_ns=task_cycle_ns;mode.resolved=true;mode.reference_clock=reference_clock;
    return mode;
}

std::vector<NativeProcessRegion> native_process_map(std::span<const NativeProfile> profiles)
{
    std::vector<NativeProcessRegion> regions;
    unsigned logical = 0;
    for (const std::string usage : {"Outputs","Inputs"}) {
        for (unsigned position = 0; position < profiles.size(); ++position) {
            const auto& profile = profiles[position];
            if (profile.description_only) invalid("description-only profile cannot generate process regions");
            std::vector<const NativeSyncManager*> managers;
            std::vector<const NativeFmmu*> units;
            for (const auto& sm : profile.sync_managers) if (sm.usage == usage && sm.pdo_bits) managers.push_back(&sm);
            for (const auto& unit : profile.fmmus) if (unit.usage == usage) units.push_back(&unit);
            if (managers.empty()) continue;
            if (units.empty() || (units.size() < managers.size() && units.size() != 1)) invalid("ESI does not provide enough process FMMUs");
            unsigned previous_bits = 0;
            for (std::size_t first = 0, group = 0; first < managers.size(); ++group) {
                const auto count = units.size() == 1 ? managers.size() : 1;
                const auto& unit = *units[group];
                const auto base = managers[first]->start_address;
                NativeProcessRegion region;
                region.position = position + 1; region.model = profile.model; region.usage = usage; region.logical_address = logical;
                region.fmmu_register = 0x600 + 16 * unit.number; region.fmmu_op_only = unit.op_only;
                for (std::size_t i = first; i < first + count; ++i) {
                    const auto& sm = *managers[i];
                    if (!sm.enabled || region.bit_length % 8 || sm.start_address != base + region.bit_length / 8 || sm.op_only != managers[first]->op_only) invalid("noncontiguous SyncManagers cannot share an FMMU");
                    NativeSmRegister registers{0x800 + 8 * sm.number,native_sm_register(sm.start_address,(sm.pdo_bits+7)/8,sm.control_byte),sm.op_only};
                    if (i == first) static_cast<NativeSmRegister&>(region) = registers;
                    else region.additional_sync_managers.push_back(registers);
                    for (auto pdo : sm.pdos) {
                        for (auto& entry : pdo.entries) entry.bit_offset += region.bit_length;
                        region.pdos.push_back(std::move(pdo));
                    }
                    region.bit_length += sm.pdo_bits;
                }
                region.byte_length = (region.bit_length+7)/8;
                if (previous_bits && (previous_bits%8 || region.bit_length%8)) logical += 3;
                region.logical_address = logical;
                region.fmmu_data = native_fmmu_register(logical,region.bit_length,base,usage=="Outputs");
                if (logical > UINT32_MAX - region.byte_length) invalid("logical EtherCAT process address overflow");
                logical += region.byte_length; previous_bits = region.bit_length;
                regions.push_back(std::move(region)); first += count;
            }
        }
    }
    return regions;
}

namespace {
NativeBytes encode_startup_command(const NativeStartupCommand& c)
{
    for (const auto value : {c.transition,c.station,c.register_address,c.irq,c.address_field,c.flags,c.timeout_ms,c.retries,c.reserved}) {
        if (value > 0xffff) invalid("startup command field exceeds 16 bits");
    }
    if (c.data.size() > 0xffff || c.comment.size() > 0xffff || c.command_flags > 255 || c.command > 255
        || c.comment.find('\0') != std::string::npos || c.expected.size() != ((c.flags & 4) ? c.data.size() : 0)
        || c.mask.size() != ((c.flags & 8) ? c.data.size() : 0)) invalid("invalid startup command payload");
    NativeBytes bytes;
    for (const auto value : {c.transition,c.station,c.register_address,static_cast<unsigned>(c.data.size()),c.irq}) put(bytes,value,2);
    put(bytes,c.command_flags,1); put(bytes,c.command,1);
    for (const auto value : {c.address_field,static_cast<unsigned>(c.comment.size()),c.flags,c.timeout_ms,c.retries,c.reserved}) put(bytes,value,2);
    for (const auto* part : {&c.data,&c.expected,&c.mask}) bytes.insert(bytes.end(),part->begin(),part->end());
    bytes.insert(bytes.end(),c.comment.begin(),c.comment.end()); bytes.push_back(0);
    return bytes;
}
}
std::vector<NativeStartupCommand> read_native_startup(Span payload)
{
    const auto start=le(payload,0x40,2), count=le(payload,0x42,2), size=le(payload,0x44);
    if (start!=0x68 || le(payload,0)!=payload.size() || le(payload,4)!=std::uint64_t(start)+size) invalid("unsupported slave startup table descriptor");
    part(payload,start,size);
    const auto end=start+size;
    std::size_t cursor=start;
    std::vector<NativeStartupCommand> commands;
    for (unsigned i=0;i<count;++i) {
        const auto header=part(payload,cursor,24);
        NativeStartupCommand c;
        c.transition=le(header,0,2);c.station=le(header,2,2);c.register_address=le(header,4,2);
        const auto length=le(header,6,2);c.irq=le(header,8,2);c.command_flags=le(header,10,1);c.command=le(header,11,1);
        c.address_field=le(header,12,2);const auto comment_size=le(header,14,2);c.flags=le(header,16,2);
        c.timeout_ms=le(header,18,2);c.retries=le(header,20,2);c.reserved=le(header,22,2);cursor+=24;
        const auto take=[&](std::size_t bytes) {
            if (cursor>end || bytes>end-cursor) invalid("startup command exceeds its table");
            const auto span=part(payload,cursor,bytes);cursor+=bytes;return NativeBytes(span.begin(),span.end());
        };
        c.data=take(length); if(c.flags&4)c.expected=take(length);if(c.flags&8)c.mask=take(length);
        const auto comment=take(comment_size+1);
        if (comment.back()!=0 || std::find(comment.begin(),comment.end()-1,0)!=comment.end()-1) invalid("unterminated startup command comment");
        c.comment.assign(comment.begin(),comment.end()-1);commands.push_back(std::move(c));
    }
    if(cursor!=end)invalid("unparsed slave startup command bytes");
    return commands;
}
NativeBytes replace_native_startup(Span payload, std::span<const NativeStartupCommand> commands)
{
    read_native_startup(payload);
    if(commands.size()>0xffff)invalid("too many slave startup commands");
    const auto start=le(payload,0x40,2),old_size=le(payload,0x44);
    NativeBytes table;
    for(const auto& command:commands){const auto bytes=encode_startup_command(command);table.insert(table.end(),bytes.begin(),bytes.end());}
    if(table.size()>UINT32_MAX-start || table.size()>UINT32_MAX-payload.size()+old_size)invalid("startup table exceeds native record capacity");
    NativeBytes output(payload.begin(),payload.begin()+start);
    output.insert(output.end(),table.begin(),table.end());output.insert(output.end(),payload.begin()+start+old_size,payload.end());
    patch(output,0,output.size());patch(output,4,start+table.size());patch(output,0x42,commands.size(),2);patch(output,0x44,table.size());
    return output;
}

NativeBytes encode_native_mailbox(const NativeProfile& profile,unsigned station)
{
    if(profile.description_only)invalid("description-only profile cannot encode a mailbox");
    if(!profile.mailbox || station>0xffff)invalid("missing mailbox profile or invalid station");
    const auto& box=*profile.mailbox;
    if(!box.data_link_layer || profile.sync_managers.size()<2 || profile.sync_managers[0].usage!="MBoxOut" || profile.sync_managers[1].usage!="MBoxIn")invalid("mailbox requires explicit normal SyncManagers 0 and 1 and data-link mode");
    unsigned protocols=0;
    for(const auto& protocol:box.protocols){if(protocol=="CoE")protocols|=4;else if(protocol=="FoE")protocols|=8;else invalid("unsupported native mailbox protocol "+protocol);}
    const auto option=[&](const char* key){const auto it=box.coe_options.find(key);return it!=box.coe_options.end()&&(it->second=="1"||it->second=="true");};
    if(box.diagnostics&&!option("DiagHistory"))invalid("ESI does not support diagnostic history");
    const auto& send=profile.sync_managers[0];const auto& receive=profile.sync_managers[1];
    for(const auto* sm:{&send,&receive})if(!sm->enabled||sm->op_only||sm->default_bytes<6||sm->default_bytes>0xffff||sm->start_address>0xffff||sm->default_bytes>0x10000U-sm->start_address)invalid("invalid normal mailbox SyncManager extent");
    if(std::max(send.start_address,receive.start_address)<std::min(send.start_address+send.default_bytes,receive.start_address+receive.default_bytes))invalid("overlapping normal mailbox buffers");
    NativeBytes table;unsigned count=0;
    const auto append=[&](unsigned state,unsigned index,unsigned subindex,Span data,bool complete,bool adaptive,std::string_view comment){
        if(!(protocols&4)||index>0xffff||subindex>255||data.size()>0xffff||comment.size()>0xffff||comment.find('\0')!=comment.npos)invalid("invalid CoE startup download");
        NativeBytes request;put(request,complete?0x30:0x20,1);put(request,index,2);put(request,subindex,1);put(request,data.size());request.insert(request.end(),data.begin(),data.end());
        put(table,state,2);put(table,3,2);put(table,request.size());put(table,comment.size());put(table,3U|(adaptive?0x00100000U:0));table.resize(table.size()+16,0);
        table.insert(table.end(),request.begin(),request.end());table.insert(table.end(),comment.begin(),comment.end());table.push_back(0);++count;
    };
    if(option("PdoAssign")&&option("PdoConfig"))for(const auto& sm:profile.sync_managers)if(sm.usage=="Inputs"||sm.usage=="Outputs"){
        if (sm.pdos.empty()) continue;
        const NativeBytes zero{0};append(2,0x1c10+sm.number,0,zero,false,false,"disable assignment before PDO remapping");
    }
    if(option("PdoConfig"))for(const auto& sm:profile.sync_managers)for(const auto& pdo:sm.pdos)if(!pdo.fixed){
        if(pdo.entries.size()>255)invalid("too many entries in a configurable PDO");
        const NativeBytes zero{0};append(2,pdo.index,0,zero,false,false,"clear PDO mapping");
        unsigned sub=1;
        for(const auto& entry:pdo.entries){
            if(entry.bit_length>255)invalid("PDO entry is too wide for a standard CoE mapping descriptor");
            NativeBytes value;put(value,(entry.index<<16)|(entry.subindex<<8)|entry.bit_length);
            append(2,pdo.index,sub++,value,false,false,"map PDO entry");
        }
        const NativeBytes count{static_cast<std::uint8_t>(pdo.entries.size())};append(2,pdo.index,0,count,false,false,"enable PDO mapping");
    }
    // A non-Complete-Access device uses the standard subindex-zero disable,
    // assignment entries, and final subindex-zero count sequence.
    if(option("PdoAssign"))for(const auto& sm:profile.sync_managers)if(sm.usage=="Inputs"||sm.usage=="Outputs"){
        const auto index=0x1c10+sm.number;
        if(sm.pdos.size()>255)invalid("too many PDO assignments for one SyncManager");
        if(option("CompleteAccess")){
            NativeBytes value;put(value,sm.pdos.size(),2);for(const auto& pdo:sm.pdos)put(value,pdo.index,2);
            append(2,index,0,value,true,false,"download PDO assignment");
        }else{
            const NativeBytes zero{0};append(2,index,0,zero,false,false,"clear PDO assignment");
            // An empty assignment is complete after the clear. TwinCAT emits
            // one write for the disabled output SyncManager on EL3174.
            if (sm.pdos.empty()) continue;
            unsigned sub=1;for(const auto& pdo:sm.pdos){NativeBytes value;put(value,pdo.index,2);append(2,index,sub++,value,false,false,"assign PDO");}
            const NativeBytes size{static_cast<std::uint8_t>(sm.pdos.size())};append(2,index,0,size,false,false,"enable PDO assignment");
        }
    }
    for(const auto& write:box.writes){
        auto value=write.data;
        if(write.adaptive){
            if(write.index!=0x10f3||write.subindex!=5||value!=NativeBytes({0,0})||write.complete_access)invalid("unsupported automatically adapted CoE value; supply an explicit value");
            value={static_cast<std::uint8_t>(box.diagnostics),0};
        }
        for(const auto& state:write.transitions)append(transition(state),write.index,write.subindex,value,write.complete_access,write.adaptive,write.comment);
    }
    if(table.size()>0xffff||count>0xffff)invalid("native mailbox startup table exceeds 16-bit bounds");
    NativeBytes header(86,0);patch(header,0,header.size()+table.size());patch(header,4,1);
    const std::array<unsigned,8> buffers{send.start_address,box.bootstrap[0],send.default_bytes,box.bootstrap[1],receive.start_address,box.bootstrap[2],receive.default_bytes,box.bootstrap[3]};
    for(unsigned i=0;i<buffers.size();++i)patch(header,8+i*2,buffers[i],2);
    patch(header,0x18,86,2);patch(header,0x1a,count,2);patch(header,0x1c,table.size(),2);
    header[0x1e]=header[0x1f]=static_cast<std::uint8_t>(protocols);patch(header,0x2a,station,2);patch(header,0x36,100,2);patch(header,0x38,2000,2);
    header.insert(header.end(),table.begin(),table.end());return header;
}

NativeBytes synthesize_native_profile(Span input_template,Span output_template,const NativeProfile& profile,std::span<const NativeProcessRegion> regions)
{
    if(profile.description_only)invalid("description-only profile cannot synthesize startup");
    if(profile.physics!="KK")invalid("selected device does not describe an E-bus KK physical interface");
    if(profile.selected_dc&&profile.selected_dc->assign_activate&&!profile.selected_dc->resolved)invalid("selected distributed-clock mode needs a resolved master task cycle");
    if(profile.revision_check!=""&&profile.revision_check!="LW_EQ")invalid("selected ESI revision-check mode is not representable by the validated startup template");
    if(regions.empty())invalid("terminal has no selected process regions");
    const auto input_commands=read_native_startup(input_template),output_commands=read_native_startup(output_template);
    const bool only_output=std::all_of(regions.begin(),regions.end(),[](const auto& region){return region.usage=="Outputs";});
    const auto base=only_output?output_template:input_template;
    auto commands=only_output?output_commands:input_commands;
    const auto station=le(base,0x3a,2),automatic=le(base,0x38,2);
    const auto find=[&](const auto& list,const auto& predicate,const char* description){
        const auto found=std::find_if(list.begin(),list.end(),predicate);
        if(found==list.end())invalid(std::string("startup template lacks ")+description);
        return static_cast<std::size_t>(found-list.begin());
    };
    const auto named=[&](const auto& list,std::string_view name){return find(list,[&](const auto& c){return c.comment==name;},std::string(name).c_str());};
    const auto sample=[&](bool op_only,bool fmmu){
        const auto& list=op_only?output_commands:input_commands;
        const auto prefix=fmmu?"set fmmu ":"set sm ";
        return list[find(list,[&](const auto& c){return c.comment.starts_with(prefix)&&c.data.size()==(fmmu?16U:8U);},fmmu?"process FMMU write":"process SM write")];
    };
    const auto product=find(commands,[](const auto& c){return c.comment=="check product code"&&c.register_address==0x508;},"product identity validation");
    const auto address=named(commands,"set physical address");
    if(product>=address)invalid("invalid identity-check command ordering");
    for(auto& command:commands){
        if(command.comment=="check vendor id"&&command.register_address==0x508){command.expected.clear();put(command.expected,profile.identity.vendor);}
        if(command.comment=="check product code"&&command.register_address==0x508){command.expected.clear();put(command.expected,profile.identity.product);}
    }
    for(auto i=product+1;i<address;++i)if(commands[i].comment!="check revision number (lo word)")invalid("unrecognized commands in the reference revision checks");
    std::vector<NativeStartupCommand> revision;
    if(profile.revision_check=="LW_EQ"){
        for(const auto& c:input_commands)if(c.comment=="check revision number (lo word)")revision.push_back(c);
        if(revision.size()!=2)invalid("startup template lacks low-word revision validation");
        for(auto& c:revision)c.station=automatic;
        revision[1].expected.clear();put(revision[1].expected,profile.identity.revision&0xffff,2);
    }
    commands.erase(commands.begin()+product+1,commands.begin()+address);
    commands.insert(commands.begin()+product+1,revision.begin(),revision.end());
    const auto clear=named(commands,"clear sms");
    const auto safe=find(commands,[&](const auto& c){return &c>&commands[clear]&&c.comment=="set device state to SAFEOP";},"post-process SAFEOP transition");
    if(safe<=clear)invalid("invalid startup process command ordering");
    for(auto i=clear+1;i<safe;++i)if(!commands[i].comment.starts_with("clear output sm")&&!commands[i].comment.starts_with("set sm ")&&!commands[i].comment.starts_with("set fmmu "))invalid("unrecognized process startup block");
    std::vector<NativeStartupCommand> process;
    const auto append_sm=[&](const NativeSyncManager& sm){
        if(profile.mailbox&&sm.number<2)return;
        auto command=sample(sm.op_only,false);command.station=station;command.register_address=0x800+sm.number*8;
        const auto length=sm.pdo_bits?(sm.pdo_bits+7)/8:0;
        const auto registers=native_sm_register(sm.start_address,length,sm.control_byte,sm.enabled&&length);
        command.command_flags=sm.op_only?16:2;command.command=0;
        command.data.assign(registers.begin(),registers.end());command.comment="set sm "+std::to_string(sm.number)+" ("+(sm.usage=="Outputs"?"outputs":"inputs")+")";
        if(sm.op_only){
            auto disable=output_commands[find(output_commands,[](const auto& c){return c.comment=="clear output sm";},"output SM disable")];
            disable.station=station;disable.register_address=command.register_address;process.push_back(std::move(disable));
        }
        process.push_back(std::move(command));
    };
    for(const auto& sm:profile.sync_managers)append_sm(sm);
    std::set<unsigned> fmmu_registers;
    for(const auto& region:regions){
        auto command=sample(region.fmmu_op_only,true);command.station=station;command.register_address=region.fmmu_register;
        command.command_flags=region.fmmu_op_only?16:2;command.command=0;
        command.data.assign(region.fmmu_data.begin(),region.fmmu_data.end());command.comment="set fmmu "+std::to_string((region.fmmu_register-0x600)/16)+" ("+(region.usage=="Outputs"?"outputs":"inputs")+")";
        if(!fmmu_registers.insert(command.register_address).second)invalid("duplicate process FMMU register");
        process.push_back(std::move(command));
    }
    if(profile.mailbox){
        const auto state=std::find_if(profile.fmmus.begin(),profile.fmmus.end(),[](const auto& f){return f.usage=="MBoxState";});
        if(state==profile.fmmus.end())invalid("mailbox profile has no status FMMU");
        auto command=sample(false,true);command.station=station;command.command_flags=1;command.command=2;command.register_address=0x600+state->number*16;
        const auto data=native_fmmu_register(0x09000000,1,0x080d);command.data.assign(data.begin(),data.end());command.comment="set fmmu "+std::to_string(state->number)+" (mailbox state)";
        if(!fmmu_registers.insert(command.register_address).second)invalid("mailbox status FMMU overlaps process FMMU");
        process.push_back(std::move(command));
    }
    commands[clear].register_address=profile.mailbox?0x810:0x800;
    if(profile.mailbox)commands[clear].command=1;
    const auto process_sms=profile.sync_managers.size()-(profile.mailbox?2:0);
    commands[clear].data.assign(process_sms*8,0);
    commands.erase(commands.begin()+clear+1,commands.begin()+safe);
    commands.insert(commands.begin()+clear+1,process.begin(),process.end());
    const auto clear_fmmu=named(commands,"clear fmmu 0");
    const auto original_clear=commands[clear_fmmu];
    auto clear_end=clear_fmmu;
    while(clear_end<commands.size()&&commands[clear_end].comment.starts_with("clear fmmu "))++clear_end;
    std::vector<NativeStartupCommand> resets;
    for(const auto reg:fmmu_registers){
        auto reset=original_clear;reset.station=station;reset.register_address=reg;reset.comment="clear fmmu "+std::to_string((reg-0x600)/16);
        if(profile.mailbox){reset.command=1;const auto state=std::find_if(profile.fmmus.begin(),profile.fmmus.end(),[&](const auto& f){return f.usage=="MBoxState"&&0x600+f.number*16==reg;});if(state!=profile.fmmus.end()){reset.command_flags=36;reset.command=5;}}
        resets.push_back(std::move(reset));
    }
    commands.erase(commands.begin()+clear_fmmu,commands.begin()+clear_end);commands.insert(commands.begin()+clear_fmmu,resets.begin(),resets.end());
    if(profile.mailbox){
        const auto mailbox=encode_native_mailbox(profile,station); // Validate before composing commands.
        (void)mailbox;
        std::vector<NativeStartupCommand> setup;
        NativeStartupCommand reset;
        reset.transition=5;reset.station=station;reset.register_address=0x800;reset.command_flags=37;reset.command=3;reset.address_field=0xffff;reset.retries=3;reset.data.assign(16,0);reset.comment="clear sm 0/1 (mailbox out/in)";
        setup.push_back(reset);reset.transition=2;reset.station=automatic;reset.command_flags=0;reset.command=4;setup.push_back(reset);
        for(unsigned i=0;i<2;++i){
            auto command=sample(false,false);const auto& sm=profile.sync_managers[i];command.station=station;command.command_flags=1;command.command=0;command.register_address=0x800+i*8;
            const auto data=native_sm_register(sm.start_address,sm.default_bytes,sm.control_byte);command.data.assign(data.begin(),data.end());command.comment="set sm "+std::to_string(i)+(i?" (mailbox in)":" (mailbox out)");setup.push_back(command);
        }
        for(unsigned i=0;i<2;++i){
            const auto& sm=profile.sync_managers[i];const auto& bootstrap=profile.mailbox->bootstrap;
            if(!bootstrap[i*2+1])continue;
            auto command=sample(false,false);command.station=station;command.command_flags=0;command.command=2;command.register_address=0x800+i*8;
            const auto data=native_sm_register(bootstrap[i*2],bootstrap[i*2+1],sm.control_byte);command.data.assign(data.begin(),data.end());command.comment="set sm "+std::to_string(i)+(i?" (bootstrap in)":" (bootstrap out)");setup.push_back(std::move(command));
        }
        const auto preop=named(commands,"set device state to PREOP");commands.insert(commands.begin()+preop,setup.begin(),setup.end());
        for(auto& command:commands)if(command.comment=="set device state to PREOP"||command.comment=="set device state to INIT"||command.comment=="set device state to BOOT"){
            if(command.data.size()!=2)invalid("unsupported mailbox AL-state write");
            command.data[0]|=0x10;
        }
    }
    if(profile.selected_dc&&profile.selected_dc->assign_activate){
        const auto& dc=*profile.selected_dc;
        const auto dc_command=[&](unsigned register_address,NativeBytes data,std::string comment,unsigned low=2,unsigned high=0,unsigned address_field=1){
            NativeStartupCommand command;command.transition=5;command.station=station;command.register_address=register_address;
            command.command_flags=low;command.command=high;command.address_field=address_field;command.flags=1;command.retries=3;
            command.data=std::move(data);command.comment=std::move(comment);return command;
        };
        auto initial=dc_command(0x980,{0,0},"clear DC activation",32,1,0xffff);initial.transition=2;initial.station=automatic;
        commands.insert(commands.begin()+1,std::move(initial));
        NativeBytes cycle;put(cycle,dc.cycle_time_sync0);put(cycle,dc.cycle_time_sync1);
        const auto start=std::int64_t(dc.task_cycle_ns)-dc.cycle_time_sync0+static_cast<std::int32_t>(dc.shift_time_sync0);
        NativeBytes start_bytes;for(unsigned i=0;i<8;++i)start_bytes.push_back(static_cast<std::uint8_t>(std::uint64_t(start)>>(8*i)));
        NativeBytes activation;put(activation,dc.assign_activate,2);
        std::vector<NativeStartupCommand> setup;
        setup.push_back(dc_command(0x9a0,std::move(cycle),"set DC cycle time"));
        setup.push_back(dc_command(0x990,std::move(start_bytes),"set DC start time"));
        setup.push_back(dc_command(0x980,std::move(activation),"set DC activation"));
        setup.push_back(dc_command(0x9a8,{0},"set DC latch0 cfg"));
        setup.push_back(dc_command(0x980,{0,0},"clear DC activation",1,16,0xffff));
        const auto preop=named(commands,"set device state to PREOP");commands.insert(commands.begin()+preop,setup.begin(),setup.end());
        const auto check_preop=named(commands,"check device state for PREOP");
        commands.insert(commands.begin()+check_preop,dc_command(0x980,{0,0},"clear DC activation",136,0,0xffff));
    }
    auto payload=replace_native_startup(base,commands);
    const auto extension=le(payload,4);
    if(le(payload,extension)!=12||le(payload,extension+4)!=4)invalid("unsupported slave process extension prefix");
    auto identity=extension+12;
    if(le(payload,identity)!=40||le(payload,identity+4)!=6)invalid("reference template already has a mailbox extension");
    if(profile.mailbox){const auto mailbox=encode_native_mailbox(profile,station);payload.insert(payload.begin()+identity,mailbox.begin(),mailbox.end());identity+=mailbox.size();patch(payload,0x3c,2,2);}
    if(profile.selected_dc&&profile.selected_dc->assign_activate){
        const auto& dc=*profile.selected_dc;NativeBytes timing(56,0);
        patch(timing,0,56);patch(timing,4,2);patch(timing,8,dc.cycle_time_sync0);patch(timing,12,dc.shift_time_sync0);patch(timing,16,dc.cycle_time_sync1);patch(timing,20,dc.reference_clock);
        payload.insert(payload.begin()+identity+40,timing.begin(),timing.end());
    }
    const bool has_outputs=std::any_of(profile.sync_managers.begin(),profile.sync_managers.end(),[](const auto& sm){return sm.usage=="Outputs"&&sm.pdo_bits;});
    patch(payload,0x3e,(le(payload,0x3e,2)&~0x200U)|(has_outputs?0x200U:0U),2);
    const auto label=[&](std::size_t offset){part(payload,offset,32);std::fill(payload.begin()+offset,payload.begin()+offset+32,0);std::copy(profile.model.begin(),profile.model.end(),payload.begin()+offset);};
    label(8);label(identity+8);patch(payload,0x28,profile.identity.vendor);patch(payload,0x2c,profile.identity.product);patch(payload,0x30,profile.identity.revision);patch(payload,0,payload.size());
    return payload;
}
}
