#include <utility>
#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace {
namespace net = boost::asio;
namespace http = boost::beast::http;
using tcp = net::ip::tcp;
using namespace std::chrono_literals;

void require(bool ok, const std::string& message)
{
    if (!ok) throw std::runtime_error(message);
}

class ServerProcess {
public:
    ServerProcess(const char* executable, unsigned web_port, unsigned modbus_port)
    {
        const auto web = std::to_string(web_port);
        const auto modbus = std::to_string(modbus_port);
        pid_ = fork();
        if (pid_ < 0) throw std::runtime_error("Could not start the server");
        if (pid_ == 0) {
            execl(executable, executable, "serve", "--simulate", "--http-port", web.c_str(),
                  "--modbus-port", modbus.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
    }

    ServerProcess(const ServerProcess&) = delete;
    ~ServerProcess()
    {
        if (pid_ <= 0) return;
        kill(pid_, SIGTERM);
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto waited = waitpid(pid_, nullptr, WNOHANG);
            if (waited == pid_ || (waited < 0 && errno == ECHILD)) return;
            std::this_thread::sleep_for(10ms);
        }
        kill(pid_, SIGKILL);
        while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
    }

    void stop(int signal)
    {
        require(kill(pid_, signal) == 0, "Could not signal the test server");
        int status = 0;
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        for (;;) {
            const auto waited = waitpid(pid_, &status, WNOHANG);
            if (waited == pid_) {
                pid_ = -1;
                require(WIFEXITED(status) && WEXITSTATUS(status) == 0,
                        "Server did not exit cleanly after signal " + std::to_string(signal));
                return;
            }
            require(waited >= 0 || errno == EINTR, "Cannot wait for the test server");
            require(std::chrono::steady_clock::now() < deadline,
                    "Server hung with idle clients after signal " + std::to_string(signal));
            std::this_thread::sleep_for(10ms);
        }
    }

private:
    pid_t pid_;
};

void verify_port_change(const char* executable)
{
    net::io_context context;
    const auto loopback = net::ip::address_v4::loopback();
    tcp::acceptor web(context, {loopback, 0}), original(context, {loopback, 0}), replacement(context, {loopback, 0});
    const auto web_endpoint = web.local_endpoint();
    const auto original_endpoint = original.local_endpoint();
    const auto replacement_endpoint = replacement.local_endpoint();
    web.close();
    original.close();
    replacement.close();
    const ServerProcess server(executable, web_endpoint.port(), original_endpoint.port());

    for (const auto deadline = std::chrono::steady_clock::now() + 3s;;) {
        tcp::socket probe(context);
        boost::system::error_code error;
        probe.connect(web_endpoint, error);
        if (!error) break;
        require(std::chrono::steady_clock::now() < deadline, "Web server failed to start: " + error.message());
        std::this_thread::sleep_for(20ms);
    }

    auto request = [&](http::verb method, const char* path, std::string body = {}) {
        tcp::socket socket(context);
        socket.connect(web_endpoint);
        http::request<http::string_body> message{method, path, 11};
        message.set(http::field::host, "127.0.0.1:" + std::to_string(web_endpoint.port()));
        message.set(http::field::accept, "application/json");
        message.body() = std::move(body);
        message.prepare_payload();
        http::write(socket, message);
        http::response<http::string_body> answer;
        boost::beast::flat_buffer buffer;
        http::read(socket, buffer, answer);
        return answer;
    };

    const auto page = request(http::verb::get, "/");
    constexpr std::string_view marker = "name=token value=\"";
    const auto token_marker = page.body().find(marker);
    require(token_marker != std::string::npos, "Port settings form token missing");
    const auto token_start = token_marker + marker.size();
    const auto token_end = page.body().find('"', token_start);
    require(token_end != std::string::npos, "Port settings form token is incomplete");
    const auto token = page.body().substr(token_start, token_end - token_start);

    const auto program = request(http::verb::get, "/io-program.json");
    require(program.result() == http::status::ok, "I/O program status endpoint failed: " + program.body());
    boost::property_tree::ptree program_status;
    std::istringstream program_json(program.body());
    boost::property_tree::read_json(program_json, program_status);
    require(program_status.get<std::string>("phase") == "unavailable"
            && !program_status.get<bool>("can_compile") && !program_status.get<bool>("can_upload"),
            "Simulator incorrectly offered hardware compilation or upload");
    require(program_status.get<unsigned>("inputs") == 8 && program_status.get<unsigned>("outputs") == 4,
            "Program status did not describe the selected simulator channels");
    require(program_status.get<std::string>("kind") == "io"
            && program_status.get<unsigned>("code_bytes") == 0 && program_status.get<unsigned>("data_bytes") == 0
            && program_status.get<unsigned>("bss_bytes") == 0 && program_status.get<unsigned>("module_bytes") == 0,
            "Program status did not expose the expected I/O/sketch size contract");
    require(page.body().find("action=\"/io-upload\"") == std::string::npos,
            "Hardware upload controls appeared in the simulator");
    require(page.body().find("data-sketch-source") == std::string::npos
            && page.body().find("action=\"/sketch-compile\"") == std::string::npos,
            "Custom hardware sketch controls appeared in the simulator");
    for (const auto* action : {"/io-compile", "/io-upload"}) {
        const auto unauthenticated = request(http::verb::post, action);
        require(unauthenticated.result() == http::status::forbidden,
                std::string(action) + " accepted a request without a CSRF token");
        const auto invalid_token = request(http::verb::post, action, "token=incorrect");
        require(invalid_token.result() == http::status::forbidden,
                std::string(action) + " accepted an invalid CSRF token");
        const auto rejected = request(http::verb::post, action, "token=" + token);
        require(rejected.result() == http::status::bad_request && rejected.body().find("CX7000") != std::string::npos,
                std::string(action) + " did not reject the simulator before hardware access: " + rejected.body());
    }
    for (const auto* action : {"/sketch-compile", "/sketch-start", "/sketch-stop"}) {
        const auto missing_token = request(http::verb::post, action, "source=void+setup%28%29%7B%7D%0Avoid+loop%28%29%7B%7D");
        require(missing_token.result() == http::status::forbidden,
                std::string(action) + " accepted a sketch command without a CSRF token");
        const auto wrong_token = request(http::verb::post, action, "token=incorrect&source=void+loop%28%29%7B%7D");
        require(wrong_token.result() == http::status::forbidden,
                std::string(action) + " accepted a sketch command with an invalid token");
        const auto hardware_guard = request(http::verb::post, action,
            "token=" + token + "&source=void+setup%28%29%7B%7D%0Avoid+loop%28%29%7B%7D");
        require(hardware_guard.result() == http::status::bad_request
                && (hardware_guard.body().find("CX7000") != std::string::npos
                    || hardware_guard.body().find("hardware controller") != std::string::npos),
                std::string(action) + " did not reject simulator control before hardware access: " + hardware_guard.body());
    }
    for (const auto& source : {std::string{}, std::string(65537, 'a')}) {
        const auto invalid_source = request(http::verb::post, "/sketch-compile", "token=" + token + "&source=" + source);
        require(invalid_source.result() == http::status::bad_request
                && invalid_source.body().find("Sketch source") != std::string::npos,
                "Empty or oversized sketch source reached hardware compilation: " + invalid_source.body());
    }
    const auto missing_source = request(http::verb::post, "/sketch-compile", "token=" + token);
    require(missing_source.result() == http::status::bad_request && missing_source.body().find("Sketch source") != std::string::npos,
            "Sketch compilation accepted a missing source form field");
    const auto null_source = request(http::verb::post, "/sketch-compile", "token=" + token + "&source=void%00loop");
    require(null_source.result() == http::status::bad_request && null_source.body().find("null bytes") != std::string::npos,
            "Sketch compilation did not explain its rejection of encoded null bytes: " + null_source.body());
    const auto raw_null_source = request(http::verb::post, "/sketch-compile",
        "token=" + token + "&source=" + std::string("void\0loop", 9));
    require(raw_null_source.result() == http::status::bad_request
            && raw_null_source.body().find("null bytes") != std::string::npos,
            "Sketch compilation did not reject literal null bytes: " + raw_null_source.body());

    for (const auto* target : {"/pdo-options?position=1", "/pdo-options?position=invalid"}) {
        require(request(http::verb::get, target).result() == http::status::bad_request,
                "PDO form did not reject simulator or malformed positions");
    }
    for (const auto& prefix : {std::string{}, std::string("token=incorrect&")}) {
        require(request(http::verb::post, "/pdo-configuration", prefix + "position=1&dc=").result() == http::status::forbidden,
                "PDO configuration accepted missing or incorrect CSRF token");
    }
    require(request(http::verb::post, "/pdo-configuration", "token=" + token + "&position=1&dc=").result() == http::status::bad_request,
            "PDO selection did not reject simulator access");

    const auto diagnostics = request(http::verb::get, "/program-diagnostics.json");
    require(diagnostics.result() == http::status::bad_request
            && diagnostics.body().find("hardware controller") != std::string::npos,
            "Program diagnostics did not reject simulator access before hardware reads: " + diagnostics.body());
    for (const auto& [action, fields] : {
             std::pair{"/program-variable", "index=0&scalar=6&value=42"},
             std::pair{"/program-budget", "ms=250"},
             std::pair{"/program-clear-log", ""}}) {
        for (const auto& prefix : {std::string{}, std::string("token=incorrect&")}) {
            const auto csrf = request(http::verb::post, action, prefix + fields);
            require(csrf.result() == http::status::forbidden,
                    std::string(action) + " accepted a missing or incorrect CSRF token");
        }
        const auto guarded = request(http::verb::post, action, "token=" + token + "&" + fields);
        require(guarded.result() == http::status::bad_request
                && guarded.body().find("hardware controller") != std::string::npos,
                std::string(action) + " did not reject simulator writes before hardware access: " + guarded.body());
    }
    for (const auto* fields : {"index=-1&scalar=6&value=1", "index=4294967296&scalar=6&value=1",
                               "index=0&scalar=bogus&value=1", "index=0&scalar=6", "value=1"}) {
        const auto malformed = request(http::verb::post, "/program-variable", "token=" + token + "&" + fields);
        require(malformed.result() == http::status::bad_request,
                "Malformed variable update escaped form validation: " + malformed.body());
    }
    for (const auto* value : {"-1", "60001", "4294967296", "1.5", "invalid", ""}) {
        const auto malformed = request(http::verb::post, "/program-budget", "token=" + token + "&ms=" + value);
        require(malformed.result() == http::status::bad_request,
                "Malformed or excessive cycle budget escaped validation: " + malformed.body());
    }
    for (const auto* value : {"0", "60000"}) {
        const auto boundary = request(http::verb::post, "/program-budget", "token=" + token + "&ms=" + value);
        require(boundary.result() == http::status::bad_request
                && boundary.body().find("hardware controller") != std::string::npos,
                "Valid budget boundary did not reach the simulator hardware guard: " + boundary.body());
    }

    auto apply = [&](unsigned port) {
        return request(http::verb::post, "/modbus-port", "token=" + token + "&port=" + std::to_string(port));
    };

    tcp::socket old_client(context);
    old_client.connect(original_endpoint);
    const auto occupied = apply(web_endpoint.port());
    require(occupied.result() == http::status::bad_request && occupied.body().starts_with("Cannot use Modbus TCP port "),
            "Occupied port produced an unexpected response: " + occupied.body());
    const auto changed = apply(replacement_endpoint.port());
    require(changed.result() == http::status::no_content, "Port change failed: " + changed.body());

    tcp::socket new_client(context);
    new_client.connect(replacement_endpoint);
    boost::system::error_code error;
    char byte{};
    old_client.read_some(net::buffer(&byte, 1), error);
    require(error == net::error::eof || error == net::error::connection_reset, "Old Modbus connection is still open");
    tcp::socket probe(context);
    probe.connect(original_endpoint, error);
    require(error == net::error::connection_refused, "Previous Modbus listener is still open");
}

void verify_graceful_shutdown(const char* executable)
{
    for (const int signal : {SIGTERM, SIGINT, SIGHUP}) {
        net::io_context context;
        const auto loopback = net::ip::address_v4::loopback();
        tcp::acceptor web(context, {loopback, 0}), modbus(context, {loopback, 0});
        const auto web_endpoint = web.local_endpoint();
        const auto modbus_endpoint = modbus.local_endpoint();
        web.close();
        modbus.close();
        ServerProcess server(executable, web_endpoint.port(), modbus_endpoint.port());
        for (const auto deadline = std::chrono::steady_clock::now() + 3s;;) {
            tcp::socket probe(context);
            boost::system::error_code error;
            probe.connect(web_endpoint, error);
            if (!error) break;
            require(std::chrono::steady_clock::now() < deadline, "Shutdown test server failed to start");
            std::this_thread::sleep_for(20ms);
        }
        tcp::socket idle(context), partial(context), modbus_client(context);
        idle.connect(web_endpoint);
        partial.connect(web_endpoint);
        const std::string incomplete = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n";
        net::write(partial, net::buffer(incomplete));
        modbus_client.connect(modbus_endpoint);

        // A complete request accepted after the two idle clients proves their
        // sockets have entered the server's worker registry before signalling.
        tcp::socket ready(context);
        ready.connect(web_endpoint);
        http::request<http::empty_body> request{http::verb::get, "/io-program.json", 11};
        request.set(http::field::host, "127.0.0.1:" + std::to_string(web_endpoint.port()));
        http::write(ready, request);
        http::response<http::string_body> answer;
        boost::beast::flat_buffer buffer;
        http::read(ready, buffer, answer);
        require(answer.result() == http::status::ok, "Shutdown test readiness request failed");
        server.stop(signal);

        for (auto* client : {&idle, &partial, &modbus_client}) {
            char byte{};
            boost::system::error_code error;
            client->read_some(net::buffer(&byte, 1), error);
            require(error == net::error::eof || error == net::error::connection_reset,
                    "Server left an idle connection open after graceful shutdown");
        }
    }
}
}

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    try {
        verify_port_change(argv[1]);
        verify_graceful_shutdown(argv[1]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
