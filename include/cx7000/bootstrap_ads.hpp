#pragma once

#include "cx7000/boot_deploy.hpp"

namespace cx7000 {
// Use the controller's ADS system service during commissioning. A backup can
// represent both existing files and files that did not exist on the device.
void install_master_seed_ads(BootTransport& transport, std::string_view target_ams,
                             const std::filesystem::path& backup, bool replace_project,
                             BootCheckpoint checkpoint = nullptr);
void install_generated_boot_ads(BootTransport& transport, std::string_view target_ams,
                                 const BootSnapshot& candidate, const std::filesystem::path& backup,
                                 BootCheckpoint checkpoint = nullptr);
void restore_bootstrap_ads(BootTransport& transport, std::string_view target_ams,
                           const std::filesystem::path& backup, BootCheckpoint checkpoint = nullptr);
}
