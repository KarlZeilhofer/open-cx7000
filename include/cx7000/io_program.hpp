#pragma once

#include "cx7000/gateway.hpp"

namespace cx7000 {
struct BootSnapshot;
struct IoProgramStatus {
    std::string phase, message, build_id;
    unsigned inputs{}, outputs{};
    bool can_compile{}, can_upload{};
    std::string kind{"io"};
    unsigned code_bytes{}, data_bytes{}, bss_bytes{}, module_bytes{};
    std::string ebus_report{};
};

class IoProgram {
public:
    explicit IoProgram(std::filesystem::path workspace = {}, std::filesystem::path catalog = {});
    ~IoProgram();
    IoProgramStatus status(const View& view) const;
    void compile(const View& view, std::string_view modbus_address = "127.0.0.1", unsigned modbus_port = 1502);
    void compile_sketch(const View& view, std::string_view source,
                        std::string_view modbus_address = "127.0.0.1", unsigned modbus_port = 1502);
    void compile_from_reference(const View& plan, const BootSnapshot& reference, std::optional<std::string_view> source,
                                std::string_view modbus_address = "127.0.0.1", unsigned modbus_port = 1502);
    // Experimental self-contained project. Its upload is limited to the
    // explicit SD commissioning command until tested on the CX7000.
    void compile_from_seed(const View& plan, std::optional<std::string_view> source = std::nullopt);
    void upload(Gateway& gateway, std::optional<std::string_view> expected_source = std::nullopt);
    void invalidate();
    void request_stop();

private:
    struct State;
    std::unique_ptr<State> state_;
    void compile_program(const View& view, std::optional<std::string_view> source,
                         std::string_view modbus_address, unsigned modbus_port,
                         const BootSnapshot* reference = nullptr, bool use_seed = false);
};
}
