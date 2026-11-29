#pragma once

#include "cx7000/boot_deploy.hpp"

namespace cx7000::detail {
BootSnapshot read_boot_snapshot(BootTransport& transport);
// The public deployment API validates compatibility and persists a local backup
// before entering this transaction. Kept separate to test interrupted exchanges
// with synthetic files, without distributing a manufacturer's boot application.
void replace_boot(BootTransport& transport, const BootSnapshot& current,
                  const BootSnapshot& candidate, BootCheckpoint checkpoint = nullptr,
                  const std::string& staging_prefix = {});
}
