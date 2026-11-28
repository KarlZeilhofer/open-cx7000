#include "cx7000/discovery.hpp"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <memory>
#include <set>
#include <span>
#include <stdexcept>
#include <system_error>

namespace cx7000 {
namespace {
using namespace std::chrono_literals;
constexpr std::uint16_t discovery_port = 48899;
constexpr std::array<std::uint8_t, 24> identify{
    0x03, 0x66, 0x14, 0x71, 0, 0, 0, 0, 1
};

struct Socket {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    ~Socket() { if (fd >= 0) close(fd); }
};

std::uint32_t little(std::span<const std::uint8_t> data)
{
    std::uint32_t result = 0;
    for (std::size_t i = 0; i < data.size(); ++i) {
        result |= static_cast<std::uint32_t>(data[i]) << (8 * i);
    }
    return result;
}

Device parse(std::span<const std::uint8_t> data, const sockaddr_in& source)
{
    if (data.size() < 20 || !std::equal(identify.begin(), identify.begin() + 8, data.begin())
        || little(data.subspan(8, 4)) != 0x80000001 || source.sin_port != htons(discovery_port)) {
        return {};
    }
    Device device;
    char address[INET_ADDRSTRLEN]{};
    inet_ntop(AF_INET, &source.sin_addr, address, sizeof(address));
    device.address = address;
    for (auto value : data.subspan(12, 6)) {
        if (!device.net_id.empty()) device.net_id += '.';
        device.net_id += std::to_string(value);
    }
    if (data.size() < 24) return device;
    const auto count = little(data.subspan(20, 4));
    data = data.subspan(24);
    for (std::uint32_t i = 0; i < count && data.size() >= 4; ++i) {
        const auto tag = little(data.first(2));
        const auto size = little(data.subspan(2, 2));
        data = data.subspan(4);
        if (size > data.size()) break;
        if (tag == 5 && size && size <= 256) {
            auto text = data.first(size);
            auto end = std::find(text.begin(), text.end(), 0);
            device.name.assign(text.begin(), end);
        }
        data = data.subspan(size);
    }
    return device;
}
}

std::vector<Device> discover(const std::string& destination)
{
    Socket socket;
    int yes = 1;
    if (socket.fd < 0 || setsockopt(socket.fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes)) < 0) {
        throw std::system_error(errno, std::generic_category(), "ADS discovery socket");
    }
    std::set<std::uint32_t> destinations;
    if (destination.empty()) {
        ifaddrs* addresses = nullptr;
        if (getifaddrs(&addresses) < 0) throw std::system_error(errno, std::generic_category(), "getifaddrs");
        std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> owner(addresses, freeifaddrs);
        for (auto* entry = addresses; entry; entry = entry->ifa_next) {
            constexpr unsigned required = IFF_UP | IFF_BROADCAST;
            if ((entry->ifa_flags & required) != required || !entry->ifa_addr
                || entry->ifa_addr->sa_family != AF_INET || !entry->ifa_broadaddr) continue;
            const auto& broadcast = *reinterpret_cast<const sockaddr_in*>(entry->ifa_broadaddr);
            destinations.insert(broadcast.sin_addr.s_addr);
        }
    } else {
        in_addr address{};
        if (inet_pton(AF_INET, destination.c_str(), &address) != 1) {
            throw std::invalid_argument("Discovery expects an IPv4 address");
        }
        destinations.insert(address.s_addr);
    }
    bool sent = false;
    for (auto address : destinations) {
        sockaddr_in target{};
        target.sin_family = AF_INET;
        target.sin_port = htons(discovery_port);
        target.sin_addr.s_addr = address;
        if (sendto(socket.fd, identify.data(), identify.size(), 0,
                   reinterpret_cast<const sockaddr*>(&target), sizeof(target)) == ssize_t(identify.size())) {
            sent = true;
        }
    }
    if (!sent) throw std::runtime_error("No IPv4 interface could send ADS discovery");
    const auto end = std::chrono::steady_clock::now() + 1200ms;
    std::vector<Device> found;
    while (std::chrono::steady_clock::now() < end) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
        pollfd descriptor{socket.fd, POLLIN, 0};
        if (left.count() <= 0 || poll(&descriptor, 1, int(left.count())) <= 0) break;
        std::array<std::uint8_t, 2048> bytes{};
        sockaddr_in source{};
        socklen_t length = sizeof(source);
        auto size = recvfrom(socket.fd, bytes.data(), bytes.size(), 0, reinterpret_cast<sockaddr*>(&source), &length);
        if (size <= 0 || std::size_t(size) == bytes.size()) continue;
        auto device = parse(std::span(bytes).first(std::size_t(size)), source);
        if (!device.net_id.empty() && std::none_of(found.begin(), found.end(), [&device](const auto& previous) {
                return previous.address == device.address && previous.net_id == device.net_id;
            })) found.push_back(std::move(device));
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.address < b.address; });
    return found;
}
}
