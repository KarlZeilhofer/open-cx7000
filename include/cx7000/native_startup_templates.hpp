#pragma once
#include "cx7000/native_profile.hpp"

namespace cx7000 {
struct NativeStartupTemplates { NativeBytes input, output; };
// Derives reusable platform framing from existing startup records, including
// mailbox-only references. Terminal-specific PDO/mailbox/DC data is discarded.
NativeStartupTemplates derive_native_startup_templates(std::span<const NativeBytes> slave_payloads);
}
