#pragma once
#include <algorithm>
#include <array>
#include <cx7000/boot_image.hpp>
#include <cx7000/retain.hpp>
#include <cx7000/sketch_runtime.hpp>
namespace cx7000::test
{
// Invented executable and retain descriptor, never vendor firmware. It is
// packed onto an independently supplied local native fixture for positive tests.
inline BootBytes retained_module(unsigned extra_bss = 0)
{
    const unsigned data = 84, bss = 164, pristine = 164 + extra_bss, extension = 244 + extra_bss;
    BootBytes bytes(extension + 128);
    const auto put = [&](unsigned at, unsigned value)
    {
        for (unsigned i = 0; i < 4; ++i)
            bytes[at + i] = value >> (i * 8);
    };
    constexpr char magic[] = "CX7MOD01";
    std::copy_n(magic, 8, bytes.begin());
    const std::array<unsigned, 18> header{80,        static_cast<unsigned>(bytes.size()),
                                          80,        data,
                                          80,        pristine,
                                          bss,       extra_bss,
                                          extension, 0,
                                          data,      0,
                                          123,       0,
                                          0,         extension,
                                          128,       2};
    for (unsigned i = 0; i < header.size(); ++i)
        put(8 + i * 4, header[i]);
    bytes[80] = 0x70;
    bytes[81] = 0x47;
    bytes[82] = 0;
    bytes[83] = 0xbf;
    constexpr auto request = detail::make_retain_request(128, "boot-test/v1");
    put(data, request.magic);
    put(data + 4, request.payload_bytes);
    put(data + 8, request.owner_id);
    std::copy_n(request.identity, 64, bytes.begin() + data + 16);
    std::copy_n(bytes.begin() + data, 80, bytes.begin() + pristine);
    const std::array<unsigned, 32> fields{sketch_extension_magic,
                                          2,
                                          128,
                                          1,
                                          process_image_input_address,
                                          0,
                                          process_image_output_address,
                                          0,
                                          process_image_control_address,
                                          process_mailbox_address,
                                          bss,
                                          0,
                                          0,
                                          23,
                                          0,
                                          0,
                                          0,
                                          0,
                                          128,
                                          0,
                                          0x03010002,
                                          0,
                                          320,
                                          request.owner_id,
                                          0,
                                          process_retain_snapshot_address,
                                          process_retain_metadata_address,
                                          0,
                                          data,
                                          0,
                                          0,
                                          0};
    for (unsigned i = 0; i < fields.size(); ++i)
        put(extension + i * 4, fields[i]);
    return bytes;
}
} // namespace cx7000::test
