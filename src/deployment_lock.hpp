#pragma once

#include <cerrno>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/file.h>
#include <unistd.h>

namespace cx7000::detail {
class DeploymentLock {
public:
    explicit DeploymentLock(const std::string& net_id)
    {
        if (net_id.empty() || net_id.find_first_not_of("0123456789.") != std::string::npos) {
            throw std::runtime_error("Invalid controller AMS Net ID");
        }
        const auto path = "/tmp/open-cx7000-boot-" + std::to_string(getuid()) + "-" + net_id + ".lock";
        fd_ = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "Cannot create boot deployment lock");
        if (::flock(fd_, LOCK_EX | LOCK_NB)) {
            ::close(fd_);
            throw std::runtime_error("Another local boot command is already using this controller");
        }
    }
    DeploymentLock(const DeploymentLock&) = delete;
    ~DeploymentLock() { ::close(fd_); }
private:
    int fd_ = -1;
};
}
