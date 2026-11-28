#include "cx7000/web.hpp"
#include "cx7000/modbus.hpp"

#include <utility>
#include <boost/asio.hpp>
#include <boost/beast.hpp>

#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <thread>

namespace cx7000 {
namespace {
namespace net = boost::asio;
namespace http = boost::beast::http;
using tcp = net::ip::tcp;
using Request = http::request<http::string_body>;
using Response = http::response<http::string_body>;
using Fields = std::map<std::string, std::string>;

constexpr std::string_view style = R"CSS(
:root{color-scheme:light;--ink:#182623;--muted:#4b625e;--a:#176c5e;--line:#ccdcd7;--bg:#edf4f1}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink);font:15px/1.55 system-ui,sans-serif}
main{margin:auto;padding:38px 24px;max-width:1150px}h1,h2{line-height:1.15;margin:0 0 14px}
h1{font-size:clamp(29px,5vw,48px);letter-spacing:-.045em}h2{font-size:20px}p{margin:8px 0 14px}
header{background:#112d27;color:#fff}header main{padding-block:27px}
header p{color:#b8e3d6;margin:0;font-size:14px}section{margin-bottom:20px;padding:22px;background:white;border:1px solid var(--line);border-radius:12px}
a{color:var(--a)}button,.button{padding:7px 13px;background:var(--a);color:white;border:1px solid var(--a);border-radius:5px;
margin:2px 0;line-height:1.5;text-decoration:none;font:inherit;font-weight:600;cursor:pointer}
button.secondary,.secondary{background:white;color:var(--a)}input,select{font:inherit;border:1px solid #819b92;
border-radius:5px;padding:7px 9px;max-width:100%;color:var(--ink);background:white}
form{display:inline-flex;align-items:center;gap:8px;flex-wrap:wrap}label{font-size:14px}
table{width:100%;border-collapse:collapse}th,td{text-align:left;border-bottom:1px solid var(--line);padding:8px 10px}
th{font-size:13px;color:var(--muted)}td code{white-space:nowrap}iframe{display:block;border:0;width:100%;margin-top:8px;min-height:435px}
.values{padding:0;background:white}.scroll{overflow-x:auto}.status{font-weight:650;color:var(--a)}
.notice{color:#704317;background:#fff6e9;border-color:#dcc496}summary{cursor:pointer;font-weight:650}
@media(max-width:650px){main{padding:20px 12px}section{padding:14px}}
)CSS";

std::string escape(std::string_view raw)
{
    std::string result;
    for (char c : raw) {
        switch (c) {
        case '&': result += "&amp;"; break;
        case '<': result += "&lt;"; break;
        case '>': result += "&gt;"; break;
        case '"': result += "&quot;"; break;
        case '\'': result += "&#39;"; break;
        default: result += c;
        }
    }
    return result;
}

std::string decode(std::string_view raw)
{
    std::string decoded;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '+') decoded += ' ';
        else if (c == '%') {
            unsigned value{};
            if (i + 2 >= raw.size()) throw std::invalid_argument("Invalid form encoding");
            const auto* end = raw.data() + i + 3;
            auto parsed = std::from_chars(raw.data() + i + 1, end, value, 16);
            if (parsed.ec != std::errc{} || parsed.ptr != end || value == 0) {
                throw std::invalid_argument("Invalid form escape");
            }
            decoded += char(value);
            i += 2;
        } else decoded += c;
    }
    return decoded;
}

Fields fields(std::string_view raw)
{
    Fields result;
    while (!raw.empty()) {
        const auto separator = raw.find('&');
        auto part = raw.substr(0, separator);
        const auto equals = part.find('=');
        if (equals == std::string_view::npos) throw std::invalid_argument("Invalid form");
        if (!result.emplace(decode(part.substr(0, equals)), decode(part.substr(equals + 1))).second) {
            throw std::invalid_argument("Duplicate form field");
        }
        if (separator == std::string_view::npos) break;
        raw.remove_prefix(separator + 1);
    }
    return result;
}

Response response(const Request& request, http::status status, std::string body, const char* content = "text/html;charset=utf-8")
{
    Response result{status, request.version()};
    result.set(http::field::content_type, content);
    result.set(http::field::cache_control, "no-store");
    result.set("X-Content-Type-Options", "nosniff");
    result.set("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; frame-src 'self'; form-action 'self'; frame-ancestors 'self'; base-uri 'none'");
    result.body() = std::move(body);
    result.prepare_payload();
    return result;
}

std::string document(std::string_view body, bool live = false)
{
    return "<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport "
           "content=\"width=device-width,initial-scale=1\"><title>open-cx7000</title>"
           + std::string(live ? "<meta http-equiv=refresh content=1>" : "") + "<style>"
           + std::string(style) + "</style><body" + (live ? " class=values>" : ">")
           + std::string(body) + "</body></html>";
}

class Web {
public:
    Web(Gateway& gateway, ServerSettings settings) : gateway_(gateway), settings_(std::move(settings))
    {
        std::random_device random;
        std::ostringstream token;
        token << std::hex;
        for (int i = 0; i < 8; ++i) token << random() << '-';
        token_ = token.str();
    }

    Response handle(Request& request)
    {
        try {
            const auto host = request[http::field::host];
            if (settings_.web_address == "127.0.0.1" &&
                host != "127.0.0.1:" + std::to_string(settings_.http_port) &&
                host != "localhost:" + std::to_string(settings_.http_port)) {
                return response(request, http::status::forbidden, "Unexpected HTTP Host", "text/plain");
            }
            if (request.method() == http::verb::get) return get(request);
            if (request.method() != http::verb::post) return response(request, http::status::method_not_allowed, "");
            auto form = fields(request.body());
            if (!form.contains("token") || form.at("token") != token_) {
                return response(request, http::status::forbidden, "Invalid form token", "text/plain");
            }
            post(std::string(request.target()), form);
            auto redirect = response(request, http::status::see_other, "");
            redirect.set(http::field::location, "/");
            return redirect;
        } catch (const std::exception& error) {
            return response(request, http::status::bad_request, page(escape(error.what())));
        }
    }

private:
    std::string form(std::string_view action, std::string controls, bool parent = false) const
    {
        return "<form method=post action=\"" + std::string(action) + "\"" + (parent ? " target=_top>" : ">")
            + "<input type=hidden name=token value=\"" + token_ + "\">" + controls + "</form>";
    }

    std::string page(std::string_view error = {})
    {
        const auto view = gateway_.view();
        std::string content = "<header><main><p>EtherCAT · ADS · Modbus TCP</p>"
                              "<h1>CX7000 I/O Gateway</h1></main></header><main>";
        if (!error.empty()) content += "<section class=notice>" + std::string(error) + "</section>";
        content += "<section><h2>Controller</h2>";
        if (view.simulated) {
            content += "<p>Simulation with local O1 → I1 loopback.</p>";
        } else {
            content += form("/discover", "<label>IPv4 (optional) <input name=ip placeholder=\"LAN broadcast\"></label>"
                                         "<button>Find controllers</button>");
            std::scoped_lock lock(mutex_);
            if (searched_ && devices_.empty()) {
                content += "<p>No reply. Check the Ethernet link or enter the controller's IPv4 address.</p>";
            }
            for (const auto& device : devices_) {
                content += "<p><code>" + escape(device.address) + "</code> " + escape(device.name)
                    + " · " + escape(device.net_id) + " "
                    + form("/scan", "<input type=hidden name=address value=\"" + escape(device.address)
                                   + "\"><input type=hidden name=net value=\"" + escape(device.net_id)
                                   + "\"><button class=secondary>Scan E-bus</button>") + "</p>";
            }
        }
        if (!view.bus.controller.net_id.empty()) {
            content += "<p>Selected <strong>" + escape(view.bus.controller.address) + "</strong> · <code>"
                + escape(view.bus.controller.net_id) + "</code></p><p>E-bus terminal count: ";
            content += view.bus.physical_count ? std::to_string(*view.bus.physical_count) : "unavailable";
            content += "</p>";
            if (!view.bus.configured.empty()) {
                content += "<ul>";
                for (const auto& terminal : view.bus.configured) {
                    content += "<li>" + std::to_string(terminal.position) + " · " + escape(terminal.model)
                        + "</li>";
                }
                content += "</ul>";
            }
        }
        content += "</section>";
        if (!view.channels.empty()) {
            content += "<section><h2>Configuration</h2><p class=status>"
                + std::string(view.active ? "Active" : "Preview") + "</p>"
                + form("/timeout", "<label>Watchdog (ms) <input type=number name=ms min=100 max=86400000 required value="
                                   + std::to_string(view.timeout.count()) + "></label><button>Set timeout</button>")
                + " <a class=\"button secondary\" href=/config.json download>Export JSON</a>"
                  " <a class=\"button secondary\" href=/cx7000_io.hpp download>Export C++ header</a>"
                  " <a class=\"button secondary\" href=/IO.md download>Export I/O guide</a> ";
            if (view.active) content += form("/deactivate", "<button class=secondary>Deactivate</button>");
            else if (view.simulated) content += form("/activate", "<button>Activate</button>");
            else content += "<p>Hardware activation requires a supported native boot backend.</p>";
            content += "<details><summary>Channel names and Modbus addresses</summary><div class=scroll>"
                       "<table><tr><th>Channel</th><th>Type</th><th>Address</th><th>Name</th></tr>";
            for (const auto& channel : view.channels) {
                content += "<tr><td>" + escape(channel.terminal) + " <code>" + escape(channel.id) + "</code></td><td>"
                    + std::string(type_name(channel.type)) + "</td><td><code>" + std::string(area_name(channel.area))
                    + " " + std::to_string(channel.address) + "</code></td><td>" + form("/rename",
                        "<input type=hidden name=id value=\"" + escape(channel.id) + "\">"
                        "<input name=name aria-label=\"Channel name\" maxlength=512 required value=\""
                        + escape(channel.name) + "\"><button class=secondary>Save</button>") + "</td></tr>";
            }
            content += "</table></div></details></section>";
        }
        if (view.active) {
            content += "<section><h2>Live values</h2><iframe title=\"Live values\" src=/values></iframe></section>";
            content += "<section><h2>Output overrides</h2>" + overrides(view) + "</section>";
        }
        return document(content + "</main>");
    }

    std::string live()
    {
        const auto view = gateway_.view();
        if (!view.active) return document("<p>Configuration inactive.</p>");
        std::string content = "<div class=scroll><table><tr><th>Channel</th>"
                              "<th>Type</th><th>Value</th></tr>";
        for (std::size_t i = 0; i < view.channels.size(); ++i) {
            const auto& channel = view.channels[i];
            content += "<tr><td>" + escape(channel.name) + "</td><td>" + std::string(type_name(channel.type))
                + "</td><td><code>" + escape(format_value(channel.type, view.values[i])) + "</code></td></tr>";
        }
        return document(content + "</table></div>", true);
    }

    std::string overrides(const View& view)
    {
        std::string content = "<div class=scroll><table><tr><th>Output</th><th>Type</th><th>Manual value</th></tr>";
        for (std::size_t i = 0; i < view.channels.size(); ++i) {
            const auto& channel = view.channels[i];
            if (!channel.output) continue;
            content += "<tr><td>" + escape(channel.name) + "</td><td>" + std::string(type_name(channel.type)) + "</td><td>";
            auto id = "<input type=hidden name=id value=\"" + escape(channel.id) + "\">";
            if (view.overridden[i]) {
                content += form("/release", id + "<button class=secondary>Release override</button>");
            } else {
                auto control = channel.type == Type::boolean
                    ? "<select aria-label=\"Override value\" name=value><option value=0>OFF</option>"
                      "<option value=1>ON</option></select>"
                    : "<input name=value inputmode=decimal aria-label=\"Override value\" required value=\""
                      + escape(format_value(channel.type, view.values[i])) + "\">";
                content += form("/override", id + control + "<button>Override</button>");
            }
            content += "</td></tr>";
        }
        return content + "</table></div>";
    }

    Response get(const Request& request)
    {
        if (request.target() == "/") return response(request, http::status::ok, page());
        if (request.target() == "/values") return response(request, http::status::ok, live());
        if (request.target() == "/cx7000_io.hpp") {
            auto result = response(request, http::status::ok, export_cpp(gateway_.view()), "text/plain;charset=utf-8");
            result.set(http::field::content_disposition, "attachment; filename=cx7000_io.hpp");
            return result;
        }
        if (request.target() == "/IO.md") {
            auto result = response(request, http::status::ok,
                                   export_markdown(gateway_.view(), settings_.modbus_address, settings_.modbus_port),
                                   "text/markdown;charset=utf-8");
            result.set(http::field::content_disposition, "attachment; filename=IO.md");
            return result;
        }
        if (request.target() == "/config.json") {
            auto result = response(request, http::status::ok,
                                   export_json(gateway_.view(), settings_.modbus_address, settings_.modbus_port),
                                   "application/json");
            result.set(http::field::content_disposition, "attachment; filename=cx7000-config.json");
            return result;
        }
        return response(request, http::status::not_found, "Not found", "text/plain");
    }

    void post(const std::string& route, const Fields& form)
    {
        if (route == "/discover") {
            auto devices = discover(form.at("ip"));
            std::scoped_lock lock(mutex_);
            devices_ = std::move(devices);
            searched_ = true;
        } else if (route == "/scan") {
            Device choice;
            {
                std::scoped_lock lock(mutex_);
                for (const auto& device : devices_) {
                    if (device.address == form.at("address") && device.net_id == form.at("net")) choice = device;
                }
            }
            if (choice.address.empty()) throw std::invalid_argument("Select a discovered controller");
            auto local = settings_.local_net_id.empty() ? local_ipv4(choice.address) + ".1.1" : settings_.local_net_id;
            auto bus = inspect_bus(choice, local);
            auto channels = catalog_channels(bus, settings_.esi);
            gateway_.preview(std::move(bus), std::move(channels));
        } else if (route == "/rename") {
            gateway_.rename(form.at("id"), form.at("name"));
        } else if (route == "/timeout") {
            const auto& text = form.at("ms");
            std::int64_t ms{};
            const auto* end = text.data() + text.size();
            auto result = std::from_chars(text.data(), end, ms);
            if (result.ec != std::errc{} || result.ptr != end) throw std::invalid_argument("Invalid watchdog time");
            gateway_.timeout(std::chrono::milliseconds(ms));
        } else if (route == "/activate") gateway_.activate();
        else if (route == "/deactivate") gateway_.deactivate();
        else if (route == "/override") gateway_.override_value(form.at("id"), form.at("value"));
        else if (route == "/release") gateway_.override_value(form.at("id"), std::nullopt);
        else throw std::invalid_argument("Unknown action");
    }

    Gateway& gateway_;
    ServerSettings settings_;
    std::mutex mutex_;
    std::vector<Device> devices_;
    bool searched_{};
    std::string token_;
};

void modbus_client(tcp::socket socket, Gateway& gateway)
{
    for (;;) {
        std::array<std::uint8_t, 7> header{};
        boost::system::error_code error;
        net::read(socket, net::buffer(header), error);
        unsigned length = unsigned(header[4]) << 8 | header[5];
        if (error || header[2] || header[3] || length < 2 || length > 254) return;
        std::vector<std::uint8_t> request(length - 1);
        net::read(socket, net::buffer(request), error);
        if (error) return;
        auto payload = modbus_response(gateway, header[6], request);
        if (payload.empty()) return;
        header[4] = 0;
        header[5] = std::uint8_t(payload.size() + 1);
        const std::array<net::const_buffer, 2> buffers{net::buffer(header), net::buffer(payload)};
        net::write(socket, buffers, error);
        if (error) return;
    }
}

template<class Handle> void accept_clients(tcp::acceptor& acceptor, const Handle& handle, std::atomic<unsigned>& sessions)
{
    acceptor.async_accept([&](boost::system::error_code error, tcp::socket socket) {
        if (error) return;
        if (sessions.fetch_add(1) < 32) {
            std::thread([&, socket = std::move(socket)]() mutable {
                try { handle(std::move(socket)); } catch (const std::exception&) {}
                --sessions;
            }).detach();
        } else --sessions;
        accept_clients(acceptor, handle, sessions);
    });
}
}

std::string local_ipv4(const std::string& target)
{
    net::io_context context;
    net::ip::udp::socket socket(context);
    socket.open(net::ip::udp::v4());
    socket.connect({net::ip::make_address_v4(target), 48899});
    return socket.local_endpoint().address().to_string();
}

void serve(Gateway& gateway, const ServerSettings& settings)
{
    if (settings.http_port == settings.modbus_port && settings.web_address == settings.modbus_address) {
        throw std::invalid_argument("HTTP and Modbus TCP require separate endpoints");
    }
    net::io_context context;
    const tcp::endpoint web_endpoint(net::ip::make_address_v4(settings.web_address), settings.http_port);
    const tcp::endpoint modbus_endpoint(net::ip::make_address_v4(settings.modbus_address), settings.modbus_port);
    tcp::acceptor web_listener(context, web_endpoint), modbus_listener(context, modbus_endpoint);
    Web web(gateway, settings);
    std::atomic<unsigned> web_sessions{}, modbus_sessions{};
    const auto web_client = [&](tcp::socket socket) {
        boost::beast::flat_buffer buffer;
        http::request_parser<http::string_body> parser;
        parser.body_limit(4096);
        boost::system::error_code error;
        http::read(socket, buffer, parser, error);
        if (!error) {
            auto request = parser.release();
            auto result = web.handle(request);
            result.keep_alive(false);
            http::write(socket, result, error);
        }
    };
    const auto modbus = [&](tcp::socket socket) {modbus_client(std::move(socket), gateway);};
    accept_clients(web_listener, web_client, web_sessions);
    accept_clients(modbus_listener, modbus, modbus_sessions);
    std::cout << "Web http://" << web_endpoint << "  Modbus TCP " << modbus_endpoint << std::endl;
    context.run();
}
}
