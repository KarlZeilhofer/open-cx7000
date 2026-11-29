#include <cx7000/web.hpp>
#include <rapidjson/document.h>
#include <utility>
#include <boost/asio.hpp>
#include <boost/beast.hpp>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace {
namespace net = boost::asio;
namespace http = boost::beast::http;
using tcp = net::ip::tcp;
using namespace std::chrono_literals;
void check(bool ok, const std::string& message) { if (!ok) throw std::runtime_error(message); }
struct Fixture {
    std::filesystem::path directory;
    Fixture() {
        char pattern[] = "/tmp/cx7000-pdo-server-XXXXXX";
        const auto* path = mkdtemp(pattern); check(path, "Could not create ESI fixture directory"); directory = path;
        std::ofstream file(directory / "devices.xml");
        file << R"XML(<EtherCATInfo><Vendor><Id>2</Id></Vendor><Descriptions><Devices>
<Device Physics="KK"><Type ProductCode="123" RevisionNo="456">Configurable PDO Test</Type>
<Fmmu>Outputs</Fmmu><Fmmu>Inputs</Fmmu><Fmmu>MBoxState</Fmmu>
<Sm StartAddress="#x1000" DefaultSize="128" ControlByte="#x26">MBoxOut</Sm>
<Sm StartAddress="#x1080" DefaultSize="128" ControlByte="#x22">MBoxIn</Sm>
<Sm StartAddress="#x1100" DefaultSize="2" ControlByte="#x24">Outputs</Sm>
<Sm StartAddress="#x1180" DefaultSize="2" ControlByte="#x20">Inputs</Sm>
<RxPdo Fixed="1" Mandatory="1" Sm="2"><Index>#x1600</Index><Name>Required output</Name><Entry><Index>#x7000</Index><SubIndex>1</SubIndex><BitLen>16</BitLen><DataType>UINT</DataType></Entry></RxPdo>
<TxPdo Fixed="1" Sm="3"><Index>#x1a00</Index><Name>Integer input</Name><Exclude>#x1a01</Exclude><Entry><Index>#x6000</Index><SubIndex>1</SubIndex><BitLen>16</BitLen><DataType>INT</DataType></Entry></TxPdo>
<TxPdo Fixed="1"><Index>#x1a01</Index><Name>Float input</Name><Exclude>#x1a00</Exclude><Entry><Index>#x6000</Index><SubIndex>17</SubIndex><BitLen>32</BitLen><DataType>REAL</DataType></Entry></TxPdo>
<TxPdo Fixed="1"><Index>#x1a02</Index><Name>Status bits</Name><Entry><Index>#x6010</Index><SubIndex>1</SubIndex><BitLen>3</BitLen><DataType>BIT3</DataType></Entry></TxPdo>
<Mailbox DataLinkLayer="true"><CoE PdoAssign="1"/></Mailbox><Eeprom><BootStrap>0010f400f410f400</BootStrap></Eeprom>
<Dc><OpMode><Name>Test DC</Name><AssignActivate>#x300</AssignActivate><CycleTimeSync0>1000000</CycleTimeSync0></OpMode></Dc>
</Device>
<Device Physics="KK"><Type ProductCode="124" RevisionNo="456">Fixed PDO Test</Type><Fmmu>Outputs</Fmmu>
<Sm StartAddress="#x0f00" DefaultSize="2" ControlByte="#x44" OpOnly="true">Outputs</Sm>
<RxPdo Fixed="1" Sm="0"><Index>#x1600</Index><Name>Fixed output</Name><Entry><Index>#x7000</Index><SubIndex>1</SubIndex><BitLen>16</BitLen><DataType>UINT</DataType></Entry></RxPdo>
<RxPdo Fixed="1"><Index>#x1601</Index><Name>Unavailable alternative</Name><Entry><Index>#x7000</Index><SubIndex>2</SubIndex><BitLen>16</BitLen><DataType>INT</DataType></Entry></RxPdo>
</Device></Devices></Descriptions></EtherCATInfo>)XML";
        check(bool(file), "Could not write synthetic ESI");
    }
    ~Fixture() { std::error_code ignored; std::filesystem::remove_all(directory, ignored); }
};
class Server {
public:
    Server(const Fixture& fixture, unsigned web, unsigned modbus) {
        pid_ = fork(); check(pid_ >= 0, "Could not fork test HTTP server");
        if (!pid_) {
            try {
                cx7000::Bus bus;
                // Offline metadata only. This test never discovers, activates,
                // compiles, uploads, or contacts either synthetic controller.
                bus.controller = {"192.0.2.222", "192.0.2.222.1.1", "Offline PDO fixture"};
                bus.master_net_id = "192.0.2.222.3.1"; bus.local_net_id = "198.51.100.1.1.1"; bus.physical_count = 2;
                for (unsigned position = 1; position <= 2; ++position) {
                    cx7000::Terminal terminal; terminal.position = position; terminal.station = 1000 + position;
                    terminal.identity = {2, 122 + position, 456}; bus.configured.push_back(terminal);
                }
                auto channels = cx7000::catalog_channels(bus, fixture.directory);
                cx7000::Gateway gateway(false); gateway.preview(std::move(bus), std::move(channels));
                cx7000::ServerSettings settings; settings.http_port = web; settings.modbus_port = modbus;
                settings.esi = fixture.directory; settings.projects = fixture.directory / "projects";
                cx7000::serve(gateway, settings); _exit(0);
            } catch (const std::exception& e) { std::cerr << e.what() << '\n'; _exit(1); }
        }
    }
    ~Server() { if (pid_ > 0) { kill(pid_, SIGKILL); while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {} } }
    void stop() {
        check(kill(pid_, SIGTERM) == 0, "Could not stop PDO test server");
        for (const auto deadline = std::chrono::steady_clock::now() + 3s;;) {
            int status{}; const auto result = waitpid(pid_, &status, WNOHANG);
            if (result == pid_) { pid_ = -1; check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "PDO server did not exit gracefully"); return; }
            check(result >= 0 || errno == EINTR, "Cannot reap PDO test server");
            check(std::chrono::steady_clock::now() < deadline, "PDO server ignored SIGTERM");
            std::this_thread::sleep_for(10ms);
        }
    }
private:
    pid_t pid_{};
};
std::string checkbox(std::string_view page, std::string_view name)
{
    const auto at = page.find("<input type=checkbox name=\"" + std::string(name) + "\"");
    check(at != page.npos, "PDO checkbox missing: " + std::string(name));
    const auto end = page.find('>', at); check(end != page.npos, "Incomplete PDO checkbox");
    return std::string(page.substr(at, end - at));
}
void test()
{
    Fixture fixture;
    net::io_context context;
    const auto loopback = net::ip::address_v4::loopback();
    tcp::acceptor web(context, {loopback, 0}), modbus(context, {loopback, 0});
    const auto endpoint = web.local_endpoint(); const auto modbus_port = modbus.local_endpoint().port();
    web.close(); modbus.close(); Server server(fixture, endpoint.port(), modbus_port);
    for (const auto deadline = std::chrono::steady_clock::now() + 3s;;) {
        tcp::socket socket(context); boost::system::error_code error; socket.connect(endpoint, error);
        if (!error) break;
        check(std::chrono::steady_clock::now() < deadline, "PDO HTTP server failed to start");
        std::this_thread::sleep_for(10ms);
    }
    const auto request = [&](http::verb method, const std::string& path, std::string body = {}) {
        tcp::socket socket(context); socket.connect(endpoint);
        const timeval timeout{3, 0};
        check(setsockopt(socket.native_handle(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0, "Cannot bound HTTP receive time");
        http::request<http::string_body> req{method, path, 11};
        req.set(http::field::host, "127.0.0.1:" + std::to_string(endpoint.port())); req.set(http::field::accept, "application/json");
        req.set(http::field::content_type, "application/x-www-form-urlencoded"); req.body() = std::move(body); req.prepare_payload();
        http::write(socket, req); boost::beast::flat_buffer buffer; http::response<http::string_body> result;
        http::read(socket, buffer, result); return result;
    };
    const auto configuration = [&] { auto reply = request(http::verb::get, "/config.json"); check(reply.result() == http::status::ok, "Configuration export failed"); return reply.body(); };
    const auto options = request(http::verb::get, "/pdo-options?position=1");
    check(options.result() == http::status::ok, "Configurable PDO options failed: " + options.body());
    check(checkbox(options.body(), "pdo_3_6656").find(" checked") != std::string::npos
        && checkbox(options.body(), "pdo_3_6657").find(" checked") == std::string::npos
        && checkbox(options.body(), "pdo_3_6657").find(" disabled") == std::string::npos, "Configurable PDO selection was not editable/correct");
    check(checkbox(options.body(), "pdo_2_5632").find(" checked") != std::string::npos
        && checkbox(options.body(), "pdo_2_5632").find(" disabled") != std::string::npos
        && options.body().find("type=hidden name=\"pdo_2_5632\"") != std::string::npos,
        "Mandatory PDO was not shown readonly with its selection preserved");
    const auto fixed = request(http::verb::get, "/pdo-options?position=2");
    check(fixed.result() == http::status::ok && checkbox(fixed.body(), "pdo_0_5632").find(" disabled") != std::string::npos
        && checkbox(fixed.body(), "pdo_0_5632").find(" checked") != std::string::npos
        && fixed.body().find("type=hidden name=\"pdo_0_5632\"") != std::string::npos, "Fixed assignment was not shown readonly with its selection preserved");
    constexpr std::string_view marker = "name=token value=\"";
    const auto start = options.body().find(marker); check(start != std::string::npos, "PDO form has no CSRF token");
    const auto token_at = start + marker.size(), end = options.body().find('"', token_at);
    check(end != std::string::npos, "Incomplete PDO form token"); const auto token = options.body().substr(token_at, end - token_at);
    const std::string valid = "position=1&sm_2=1&sm_3=1&pdo_2_5632=1&pdo_3_6657=1&dc=Test+DC";
    const auto unchanged = [&](const std::string& fields, http::status status) {
        const auto before = configuration(); const auto reply = request(http::verb::post, "/pdo-configuration", fields);
        check(reply.result() == status, "Unexpected PDO rejection status for " + fields + ": " + std::to_string(reply.result_int()) + " " + reply.body());
        check(configuration() == before, "Rejected PDO request changed the hardware plan");
    };
    unchanged(valid, http::status::forbidden); unchanged("token=wrong&" + valid, http::status::forbidden);
    const auto applied = request(http::verb::post, "/pdo-configuration", "token=" + token + "&" + valid);
    check(applied.result() == http::status::no_content, "Valid PDO selection was rejected: " + applied.body());
    rapidjson::Document config; const auto json = configuration(); config.Parse(json.c_str());
    check(!config.HasParseError() && !config["active"].GetBool() && config["controller"]["terminals"][0]["dc_mode"] == "Test DC", "PDO plan lost DC selection or activated hardware");
    bool found = false;
    for (const auto& c : config["channels"].GetArray()) if (c["terminal_position"].GetUint() == 1 && c["pdo_index"].GetUint() == 0x1a01) {
        check(c["type"] == "REAL" && c["bit_length"].GetUint() == 32 && c["modbus"]["count"].GetUint() == 2, "Selected PDO did not update channel scalar/width/Modbus mapping"); found = true;
    }
    check(found, "Selected PDO channel is missing");
    const auto prefix = "token=" + token + "&position=1&sm_2=1&sm_3=1&pdo_2_5632=1&dc=&";
    for (const auto* fields : {"pdo_3_6656=1&pdo_3_6657=1", "pdo_3_65535=1", "pdo_3_65536=1", "pdo_16_6657=1", "pdo_3_6657=0"})
        unchanged(prefix + fields, http::status::bad_request);
    unchanged("token=" + token + "&position=2&sm_0=1&pdo_0_5633=1&dc=", http::status::bad_request);
    unchanged("token=" + token + "&position=1&sm_2=1&sm_3=1&pdo_3_6657=1&dc=", http::status::bad_request);
    unchanged("token=" + token + "&position=99&dc=", http::status::bad_request);
    const auto bits = request(http::verb::post, "/pdo-configuration", prefix + "pdo_3_6658=1");
    check(bits.result() == http::status::no_content, "Valid bitfield PDO was rejected: " + bits.body());
    const auto bits_json = configuration(); config.Parse(bits_json.c_str()); found = false;
    for (const auto& c : config["channels"].GetArray()) if (c["pdo_index"].GetUint() == 0x1a02) {
        check(c["type"] == "USINT" && c["bit_length"].GetUint() == 3, "Selected BIT3 width/type was lost"); found = true;
    }
    check(found, "Selected bitfield PDO channel is missing"); server.stop();
}
}
int main()
{
    try { test(); std::cout << "PDO HTTP selection, CSRF, readonly and atomic rejection tests passed\n"; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
