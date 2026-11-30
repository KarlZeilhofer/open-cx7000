#include "cx7000/ads.hpp"
#include "cx7000/boot_deploy.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <functional>
#include <iostream>
#include <netinet/in.h>
#include <stdexcept>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {
using Bytes = cx7000::BootBytes;

void check(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

unsigned little(const Bytes& bytes, std::size_t offset, unsigned size)
{
    check(offset + size <= bytes.size(), "Truncated fake ADS request");
    unsigned value = 0;
    for (unsigned i = 0; i < size; ++i) value |= unsigned(bytes[offset + i]) << (8 * i);
    return value;
}

void append(Bytes& bytes, unsigned value, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

Bytes text(const std::string& value) { return {value.begin(), value.end()}; }

bool receive_all(int socket, std::uint8_t* bytes, std::size_t size)
{
    std::size_t received = 0;
    while (received < size) {
        const auto count = ::recv(socket, bytes + received, size - received, 0);
        if (count < 0 && errno == EINTR) continue;
        if (!count && !received) return false;
        check(count > 0, "Fake ADS request was truncated or timed out");
        received += count;
    }
    return true;
}

void send_all(int socket, const Bytes& bytes)
{
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const auto count = ::send(socket, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        check(count > 0, "Cannot send fake ADS reply");
        sent += count;
    }
}

// Exercise actual AdsLib requests against a loopback-only ADS service. The
// expectations below specify the proven adstool wire format independently of
// the production adapter's enum expressions.
class Server {
public:
    using Expectation = std::function<Bytes(const Bytes&)>;

    explicit Server(std::vector<Expectation> requests, unsigned system_state = 5, bool expect_plc = true)
        : requests_(std::move(requests)), system_state_(system_state), expect_plc_(expect_plc)
    {
        listener_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        check(listener_ >= 0, "Cannot create fake ADS socket");
        const int reuse = 1;
        ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(48898);
        address.sin_addr.s_addr = htonl(0x7f000002); // 127.0.0.2 only
        if (::bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) || ::listen(listener_, 4)) {
            ::close(listener_);
            throw std::runtime_error("Cannot bind fake ADS service to 127.0.0.2:48898");
        }
        worker_ = std::thread([&] { serve(); });
    }

    ~Server() { stop(); }

    void finish()
    {
        stop();
        check(error_.empty(), error_);
        check(next_ == requests_.size(), "The ADS adapter did not issue all expected file requests");
        check(reset_connection_ != 0 && post_reset_connections_ > 0,
              "Reset did not close and recreate the ADS connection before polling");
    }

private:
    void stop()
    {
        if (!worker_.joinable()) return;
        stopping_ = true;
        ::shutdown(listener_, SHUT_RDWR);
        const int active = client_.load();
        if (active >= 0) ::shutdown(active, SHUT_RDWR);
        worker_.join();
        ::close(listener_);
    }

    void serve() noexcept
    {
        try {
            unsigned connection = 0;
            while (!stopping_) {
                const int accepted = ::accept4(listener_, nullptr, nullptr, SOCK_CLOEXEC);
                if (accepted < 0 && stopping_) break;
                check(accepted >= 0, "Cannot accept fake ADS connection");
                client_ = accepted;
                const timeval timeout{3, 0};
                ::setsockopt(accepted, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
                ++connection;
                try { serve_connection(accepted, connection); }
                catch (...) {
                    ::close(accepted);
                    client_ = -1;
                    throw;
                }
                ::close(accepted);
                client_ = -1;
            }
        } catch (const std::exception& error) {
            if (!stopping_) error_ = error.what();
        }
    }

    void serve_connection(int socket, unsigned connection)
    {
        for (;;) {
            Bytes tcp(6);
            if (!receive_all(socket, tcp.data(), tcp.size())) return;
            const auto length = little(tcp, 2, 4);
            check(little(tcp, 0, 2) == 0 && length >= 32 && length <= 65536, "Invalid ADS TCP framing");
            Bytes request(length);
            check(receive_all(socket, request.data(), request.size()), "Missing ADS request body");
            const auto command = little(request, 16, 2);
            const auto port = little(request, 6, 2);
            Bytes response;
            if (next_ < requests_.size()) {
                response = requests_[next_++](request);
            } else if (command == 4 && (port == 851 || port == 10000)) {
                check(port != 851 || expect_plc_, "System-only recovery polled the absent PLC");
                if (reset_connection_) {
                    check(connection != reset_connection_, "ADS polling reused the connection from before reset");
                    ++post_reset_connections_;
                }
                append(response, 0, 4);
                append(response, port == 10000 ? system_state_ : 5, 2);
                append(response, 7, 2); // device state preserved by reset
            } else if (command == 5 && port == 10000) {
                check(little(request, 32, 2) == 2 && little(request, 34, 2) == 7,
                      "Reset request changed the device state or used the wrong ADS state");
                reset_connection_ = connection;
                append(response, 0, 4);
            } else {
                throw std::runtime_error("Unexpected fake ADS request after file operations");
            }

            Bytes reply(request.begin(), request.begin() + 32);
            std::swap_ranges(reply.begin(), reply.begin() + 8, reply.begin() + 8);
            reply[18] = 5; // ADS command + response
            reply[19] = 0;
            for (unsigned i = 0; i < 4; ++i) reply[20 + i] = static_cast<std::uint8_t>(response.size() >> (8 * i));
            std::fill(reply.begin() + 24, reply.begin() + 28, 0);
            reply.insert(reply.end(), response.begin(), response.end());
            Bytes frame{0, 0};
            append(frame, reply.size(), 4);
            frame.insert(frame.end(), reply.begin(), reply.end());
            send_all(socket, frame);
        }
    }

    int listener_{-1};
    std::atomic<int> client_{-1};
    std::atomic<bool> stopping_{};
    std::thread worker_;
    std::vector<Expectation> requests_;
    unsigned system_state_;
    bool expect_plc_;
    std::size_t next_{};
    unsigned reset_connection_{}, post_reset_connections_{};
    std::string error_;
};

Server::Expectation file_request(unsigned group, unsigned flags_or_handle, unsigned read_size,
                                 Bytes data, Bytes result = {}, unsigned error = 0)
{
    return [=](const Bytes& request) {
        check(little(request, 16, 2) == 9 && little(request, 6, 2) == 10000, "File operation used the wrong ADS command or service port");
        check(little(request, 32, 4) == group, "Unexpected ADS file index group");
        check(little(request, 36, 4) == flags_or_handle, "ADS file operation used incorrect path/overwrite flags or handle");
        check(little(request, 40, 4) == read_size && little(request, 44, 4) == data.size(), "Incorrect ADS file request lengths");
        check(Bytes(request.begin() + 48, request.end()) == data, "ADS file path or write payload differs from the expected wire format");
        Bytes response;
        append(response, error, 4);
        append(response, result.size(), 4);
        response.insert(response.end(), result.begin(), result.end());
        return response;
    };
}

void test_file_operations_and_run()
{
    const auto rejects = [](auto action, const std::string& expected) {
        try { action(); }
        catch (const std::exception& error) {
            check(std::string(error.what()).find(expected) != std::string::npos, "ADS error omitted: " + expected);
            return;
        }
        throw std::runtime_error("Expected ADS failure: " + expected);
    };
    const std::string source = R"(TwinCAT\3.1\Boot\OpenCX-test.tmp)";
    const std::string target = R"(TwinCAT\3.1\Boot\Plc\Port_851.app)";
    const std::string missing = R"(TwinCAT\3.1\Boot\missing.tmp)";
    const Bytes content{1, 2, 3};
    auto rename_payload = text(source);
    rename_payload.push_back(0);
    const auto destination = text(target);
    rename_payload.insert(rename_payload.end(), destination.begin(), destination.end());
    rename_payload.push_back(0);
    const auto rename_request = file_request(132, 0x10180, 0, rename_payload);
    Server server({
        file_request(120, 81, 4, text(source), {1, 0, 0, 0}), // READ|BINARY|ENSURE_DIR
        file_request(122, 1, 2048, {}, content),
        file_request(122, 1, 2048, {}),
        file_request(121, 1, 0, {}),
        file_request(120, 90, 4, text(source), {2, 0, 0, 0}), // WRITE|PLUS|BINARY|ENSURE_DIR
        file_request(123, 2, 0, content),
        file_request(121, 2, 0, {}),
        [=](const Bytes& request) {
            // SD overwrite renames can take longer than a 500 ms state poll.
            std::this_thread::sleep_for(std::chrono::milliseconds(650));
            return rename_request(request); // generic path + directory + overwrite
        },
        file_request(131, 129, 0, text(source)),       // READ|ENABLE_DIR
        file_request(120, 81, 4, text(missing), {}, 1804),
        file_request(120, 81, 4, text(missing), {}, 1804),
        file_request(120, 81, 4, text(source), {3, 0, 0, 0}),
        file_request(122, 3, 2048, {}),
        file_request(121, 3, 0, {}),
        file_request(120, 81, 4, text(source), {}, 1827), // ACCESSDENIED
        file_request(120, 81, 4, text(source), {4, 0, 0, 0}),
        file_request(122, 4, 2048, {}, {}, 1804),      // read error, not file absence
        file_request(121, 4, 0, {})
    });
    {
        auto transport = cx7000::connect_boot_transport({"127.0.0.2", "1.2.3.4.5.6", "Fake ADS controller"}, "192.0.2.10.1.1");
        check(transport->read(source) == content, "ADS file content was not returned");
        transport->write(source, content);
        transport->rename(source, target);
        transport->remove(source);
        rejects([&] { transport->read(missing); }, missing);
        check(!transport->read_if_exists(missing), "A missing remote file appeared to exist");
        check(transport->read_if_exists(source) == Bytes{}, "An empty remote file appeared to be missing");
        rejects([&] { transport->read_if_exists(source); }, "ADS 0x723");
        rejects([&] { transport->read_if_exists(source); }, "ADS 0x70c");
        transport->require_run();
        transport->restart_and_wait_run();
    }
    server.finish();
}

void test_config_restart_without_plc()
{
    Server server({}, 15, false); // ADSSTATE_CONFIG on system port, no PLC task.
    {
        auto transport = cx7000::connect_boot_transport({"127.0.0.2", "1.2.3.4.5.6", "Fake ADS controller"}, "192.0.2.10.1.1");
        transport->restart_and_wait_system();
    }
    server.finish();
}

}

int main()
{
    try {
        test_file_operations_and_run();
        test_config_restart_without_plc();
        std::cout << "ADS boot transport protocol tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
