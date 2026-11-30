#pragma once

#include "cx7000/boot_deploy.hpp"

#include <optional>

namespace cx7000 {
// The target is a mounted CX7000 card with no Port_851 boot pair. The factory
// CurrentConfig.xml may be present. A missing file is distinct from an empty one.
std::optional<BootBytes> bootstrap_sd_configuration(const std::filesystem::path& sd_root);

void install_bootstrap_sd(const std::filesystem::path& sd_root, const BootSnapshot& candidate,
                          const std::filesystem::path& backup_directory,
                          const std::optional<BootBytes>* expected_configuration = nullptr,
                          BootCheckpoint checkpoint = nullptr);
void restore_bootstrap_sd(const std::filesystem::path& sd_root,
                          const std::filesystem::path& backup_directory,
                          BootCheckpoint checkpoint = nullptr);
}
