#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <process.h>
#endif

namespace sony2fuji {

#ifndef _WIN32
inline void preserveDestinationMode(int fd, const std::filesystem::path& destination) noexcept {
    // O_NONBLOCK keeps a FIFO destination from blocking the export open.
    const int destinationFd =
        ::open(destination.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (destinationFd < 0) return;
    struct stat existing{};
    const bool copyMode = ::fstat(destinationFd, &existing) == 0 && S_ISREG(existing.st_mode);
    (void)::close(destinationFd);
    if (copyMode) (void)::fchmod(fd, existing.st_mode & 0777);
}
#endif

inline std::string stagingSuffix() {
    static std::atomic<uint64_t> counter{0};
    const auto uniq = counter.fetch_add(1, std::memory_order_relaxed);
#ifdef _WIN32
    return std::to_string(static_cast<long>(::_getpid())) + "-" + std::to_string(uniq);
#else
    return std::to_string(static_cast<long>(::getpid())) + "-" + std::to_string(uniq);
#endif
}

}
