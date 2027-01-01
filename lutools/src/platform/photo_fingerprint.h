#pragma once

#include "base/blake2b.h"
#include "platform/file_lock.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef FILE_ATTRIBUTE_RECALL_ON_OPEN
#define FILE_ATTRIBUTE_RECALL_ON_OPEN 0x00040000u
#endif
#ifndef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
#define FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS 0x00400000u
#endif
#else
#include <cerrno>
#include <climits>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace sony2fuji::platform {

inline constexpr uint64_t kPhotoFingerprintFullReadMaxBytes = 262144ULL;
inline constexpr uint64_t kPhotoFingerprintChunkBytes = 65536ULL;
inline constexpr size_t kPhotoFingerprintCacheMaxEntries = 4096u;

// 照片文件的元数据快照（不读取照片内容字节）。
struct PhotoFileStamp {
    std::string resolvedPath;
    std::string fileName;
    uint64_t fileSize = 0;
    int64_t mtimeNs = 0;
    uint64_t posixFileNumber = 0;
    int64_t winModifiedTicks = 0;
    int64_t winCreatedTicks = 0;
    std::string winFileId;
    bool isCloudOnly = false;
};

enum class PhotoFingerprintStatus {
    Ok = 0,
    MissingOrNotRegular = 1,
    SkippedCloudOnly = 2,
    ChangedDuringRead = 3,
    Cancelled = 4,
    IoError = 5,
};

struct PhotoFingerprintOutcome {
    PhotoFingerprintStatus status = PhotoFingerprintStatus::IoError;
    PhotoFileStamp stamp;
    std::string fingerprintHex;
    bool fromCache = false;
};

namespace fp_detail {

inline constexpr int64_t kUnixToAppleEpochSec = 978307200LL;
inline constexpr int64_t kWinFileTimeToUnixEpoch100Ns = 116444736000000000LL;
inline constexpr int64_t kWinFileTimeToDotNetTicks = 504911232000000000LL;
inline constexpr int64_t kDotNetTicksToUnixEpoch = 621355968000000000LL;

inline std::atomic<uint64_t>& ioBytesReadCounter() noexcept {
    static std::atomic<uint64_t> counter{0};
    return counter;
}

inline std::atomic<uint64_t>& ioReadCallsCounter() noexcept {
    static std::atomic<uint64_t> counter{0};
    return counter;
}

struct TestHooks {
    std::mutex mtx;
    std::function<bool(const std::filesystem::path&)> cloudOnlyPredicate;
    std::function<void(const std::filesystem::path&)> afterFirstChunkHook;
};

inline TestHooks& testHooks() {
    static TestHooks hooks;
    return hooks;
}

inline std::string asciiLowerKey(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

inline std::string extractFileNameUtf8(const std::string& utf8Path) {
    const size_t slash = utf8Path.find_last_of("/\\");
    return (slash == std::string::npos) ? utf8Path : utf8Path.substr(slash + 1u);
}

inline std::string makePlatformCachePathKey(const std::string& utf8Path, bool forceWindowsIgnoreCase = false) {
#if defined(_WIN32)
    (void)forceWindowsIgnoreCase;
    return asciiLowerKey(utf8Path);
#else
    return forceWindowsIgnoreCase ? asciiLowerKey(utf8Path) : utf8Path;
#endif
}

struct CachedFingerprintEntry {
    std::string pathKey;
    uint64_t fileSize = 0;
    int64_t mtimeNs = 0;
    uint64_t posixFileNumber = 0;
    int64_t winCreatedTicks = 0;
    std::string winFileId;
    std::string fingerprintHex;
};

class ProcessFingerprintCache {
public:
    std::optional<std::string> lookup(
        const std::string& pathKey,
        uint64_t fileSize,
        int64_t mtimeNs,
        uint64_t posixFileNumber,
        int64_t winCreatedTicks,
        const std::string& winFileId) {
        std::lock_guard<std::mutex> lk(mtx_);
        const auto it = map_.find(pathKey);
        if (it == map_.end()) {
            return std::nullopt;
        }
        const CachedFingerprintEntry& e = *(it->second);
        if (e.fileSize != fileSize) {
            return std::nullopt;
        }
        // 允许 1 微秒以内的 IEEE-754 double 时间戳往返误差。
        const int64_t dt = (e.mtimeNs >= mtimeNs) ? (e.mtimeNs - mtimeNs) : (mtimeNs - e.mtimeNs);
        if (dt > 1000LL) {
            return std::nullopt;
        }
        if (e.posixFileNumber != 0u && posixFileNumber != 0u && e.posixFileNumber != posixFileNumber) {
            return std::nullopt;
        }
        if (e.winCreatedTicks != 0 && winCreatedTicks != 0 && e.winCreatedTicks != winCreatedTicks) {
            return std::nullopt;
        }
        if (!e.winFileId.empty() && !winFileId.empty() && e.winFileId != winFileId) {
            return std::nullopt;
        }
        lru_.splice(lru_.begin(), lru_, it->second);
        return e.fingerprintHex;
    }

    void put(CachedFingerprintEntry entry) {
        if (entry.pathKey.empty() || entry.fingerprintHex.size() != 32u) {
            return;
        }
        std::lock_guard<std::mutex> lk(mtx_);
        const auto it = map_.find(entry.pathKey);
        if (it != map_.end()) {
            *(it->second) = std::move(entry);
            lru_.splice(lru_.begin(), lru_, it->second);
            return;
        }
        if (lru_.size() >= maxEntries_) {
            const std::string& oldestKey = lru_.back().pathKey;
            map_.erase(oldestKey);
            lru_.pop_back();
        }
        lru_.push_front(std::move(entry));
        map_[lru_.front().pathKey] = lru_.begin();
    }

    void clear() {
        std::lock_guard<std::mutex> lk(mtx_);
        map_.clear();
        lru_.clear();
    }

    size_t size() {
        std::lock_guard<std::mutex> lk(mtx_);
        return lru_.size();
    }

    void setMaxEntriesForTesting(size_t cap) {
        std::lock_guard<std::mutex> lk(mtx_);
        maxEntries_ = std::max<size_t>(1u, cap);
        while (lru_.size() > maxEntries_) {
            map_.erase(lru_.back().pathKey);
            lru_.pop_back();
        }
    }

private:
    std::mutex mtx_;
    size_t maxEntries_ = kPhotoFingerprintCacheMaxEntries;
    std::list<CachedFingerprintEntry> lru_;
    std::unordered_map<std::string, std::list<CachedFingerprintEntry>::iterator> map_;
};

inline ProcessFingerprintCache& globalCache() {
    static ProcessFingerprintCache cache;
    return cache;
}

#if defined(_WIN32)
inline std::string formatWinHex32(uint32_t v) {
    char buf[9];
    std::snprintf(buf, sizeof(buf), "%08x", static_cast<unsigned int>(v));
    return std::string(buf);
}

inline void fillStampFromWinHandleInfo(const BY_HANDLE_FILE_INFORMATION& info, PhotoFileStamp& stamp) {
    stamp.fileSize = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) |
                     static_cast<uint64_t>(info.nFileSizeLow);
    const int64_t modFt = (static_cast<int64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
                          static_cast<int64_t>(info.ftLastWriteTime.dwLowDateTime);
    const int64_t crtFt = (static_cast<int64_t>(info.ftCreationTime.dwHighDateTime) << 32) |
                          static_cast<int64_t>(info.ftCreationTime.dwLowDateTime);
    stamp.mtimeNs = (modFt - kWinFileTimeToUnixEpoch100Ns) * 100LL;
    stamp.winModifiedTicks = modFt + kWinFileTimeToDotNetTicks;
    stamp.winCreatedTicks = crtFt + kWinFileTimeToDotNetTicks;
    stamp.winFileId = formatWinHex32(info.dwVolumeSerialNumber) + "-" +
                      formatWinHex32(info.nFileIndexHigh) + "-" +
                      formatWinHex32(info.nFileIndexLow);
}

inline bool preadExactWin(HANDLE h, uint64_t offset, uint8_t* dst, size_t len) {
    size_t total = 0u;
    while (total < len) {
        const uint64_t curOff = offset + static_cast<uint64_t>(total);
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(curOff & 0xFFFFFFFFULL);
        ov.OffsetHigh = static_cast<DWORD>(curOff >> 32);
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(len - total, 0x40000000u));
        if (!::ReadFile(h, dst + total, want, &got, &ov) || got == 0) {
            return false;
        }
        ioBytesReadCounter().fetch_add(static_cast<uint64_t>(got), std::memory_order_relaxed);
        ioReadCallsCounter().fetch_add(1u, std::memory_order_relaxed);
        total += static_cast<size_t>(got);
    }
    return true;
}
#else
inline void fillStampFromPosixStat(const struct stat& st, PhotoFileStamp& stamp) {
    stamp.fileSize = static_cast<uint64_t>(st.st_size);
#if defined(__APPLE__)
    const int64_t sec = static_cast<int64_t>(st.st_mtimespec.tv_sec);
    const int64_t nsec = static_cast<int64_t>(st.st_mtimespec.tv_nsec);
#else
    const int64_t sec = static_cast<int64_t>(st.st_mtim.tv_sec);
    const int64_t nsec = static_cast<int64_t>(st.st_mtim.tv_nsec);
#endif
    stamp.mtimeNs = sec * 1000000000LL + nsec;
    stamp.posixFileNumber = static_cast<uint64_t>(st.st_ino);
}

inline bool preadExactPosix(int fd, uint64_t offset, uint8_t* dst, size_t len) {
    size_t total = 0u;
    while (total < len) {
        const ssize_t n = ::pread(
            fd,
            dst + total,
            len - total,
            static_cast<off_t>(offset + static_cast<uint64_t>(total)));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        ioBytesReadCounter().fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed);
        ioReadCallsCounter().fetch_add(1u, std::memory_order_relaxed);
        total += static_cast<size_t>(n);
    }
    return true;
}
#endif

inline bool stampsIdenticalOnHandle(const PhotoFileStamp& a, const PhotoFileStamp& b) noexcept {
    return a.fileSize == b.fileSize &&
           a.mtimeNs == b.mtimeNs &&
           a.posixFileNumber == b.posixFileNumber &&
           a.winCreatedTicks == b.winCreatedTicks &&
           a.winFileId == b.winFileId;
}

}  // namespace fp_detail

// 唯一一处判断云盘“仅在线（未下载到本地）”占位文件的函数。
inline bool isCloudOnlyPlaceholderFile(const std::filesystem::path& photoPath) {
    {
        auto& hooks = fp_detail::testHooks();
        std::lock_guard<std::mutex> lk(hooks.mtx);
        if (hooks.cloudOnlyPredicate) {
            return hooks.cloudOnlyPredicate(photoPath);
        }
    }
#if defined(__APPLE__)
    struct stat st {};
    const std::string utf8 = pathToUtf8(photoPath);
    if (::stat(utf8.c_str(), &st) == 0) {
        return (st.st_flags & SF_DATALESS) != 0;
    }
    return false;
#elif defined(_WIN32)
    const DWORD attrs = ::GetFileAttributesW(photoPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    constexpr DWORD kCloudMask =
        FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS |
        FILE_ATTRIBUTE_RECALL_ON_OPEN |
        FILE_ATTRIBUTE_OFFLINE;
    return (attrs & kCloudMask) != 0u;
#else
    (void)photoPath;
    return false;
#endif
}

// 按 RawLab Photos 规则在内存中计算 16 字节小写十六进制 BLAKE2b 指纹。
inline std::string computePhotoContentFingerprintFromMemory(const void* data, size_t size) {
    hash::Blake2b hasher(16u);
    const std::string prefix = std::to_string(static_cast<uint64_t>(size)) + ":";
    hasher.update(prefix.data(), prefix.size());
    if (size == 0u) {
        return hasher.finish();
    }
    const auto* bytes = static_cast<const uint8_t*>(data);
    if (size <= kPhotoFingerprintFullReadMaxBytes) {
        hasher.update(bytes, size);
    } else {
        const size_t chunk = static_cast<size_t>(kPhotoFingerprintChunkBytes);
        const size_t mid = (size - chunk) / 2u;
        hasher.update(bytes, chunk);
        hasher.update(bytes + mid, chunk);
        hasher.update(bytes + (size - chunk), chunk);
    }
    return hasher.finish();
}

// 读取文件元数据（不打开数据流、不触发云盘下载）。
inline bool readPhotoFileStamp(const std::filesystem::path& photoPath, PhotoFileStamp& outStamp) {
    outStamp = PhotoFileStamp{};
#if defined(_WIN32)
    const DWORD needed = ::GetFullPathNameW(photoPath.c_str(), 0, nullptr, nullptr);
    if (needed == 0) {
        return false;
    }
    std::wstring full(needed, L'\0');
    const DWORD written = ::GetFullPathNameW(photoPath.c_str(), needed, full.data(), nullptr);
    if (written == 0 || written >= needed) {
        return false;
    }
    full.resize(written);
    const std::filesystem::path fullPath(full);

    WIN32_FILE_ATTRIBUTE_DATA attrData{};
    if (!::GetFileAttributesExW(full.c_str(), GetFileExInfoStandard, &attrData)) {
        return false;
    }
    if ((attrData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
        return false;
    }
    outStamp.resolvedPath = pathToUtf8(fullPath);
    outStamp.fileName = fp_detail::extractFileNameUtf8(outStamp.resolvedPath);
    outStamp.fileSize = (static_cast<uint64_t>(attrData.nFileSizeHigh) << 32) |
                        static_cast<uint64_t>(attrData.nFileSizeLow);
    const int64_t modFt = (static_cast<int64_t>(attrData.ftLastWriteTime.dwHighDateTime) << 32) |
                          static_cast<int64_t>(attrData.ftLastWriteTime.dwLowDateTime);
    const int64_t crtFt = (static_cast<int64_t>(attrData.ftCreationTime.dwHighDateTime) << 32) |
                          static_cast<int64_t>(attrData.ftCreationTime.dwLowDateTime);
    outStamp.mtimeNs = (modFt - fp_detail::kWinFileTimeToUnixEpoch100Ns) * 100LL;
    outStamp.winModifiedTicks = modFt + fp_detail::kWinFileTimeToDotNetTicks;
    outStamp.winCreatedTicks = crtFt + fp_detail::kWinFileTimeToDotNetTicks;
    outStamp.isCloudOnly = isCloudOnlyPlaceholderFile(fullPath);

    // 仅在线文件带 Cloud Filter 重解析点，带 OPEN_REPARSE_POINT 只读属性不触发下载。
    HANDLE h = ::CreateFileW(
        full.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION info{};
        if (::GetFileInformationByHandle(h, &info)) {
            outStamp.winFileId = fp_detail::formatWinHex32(info.dwVolumeSerialNumber) + "-" +
                                 fp_detail::formatWinHex32(info.nFileIndexHigh) + "-" +
                                 fp_detail::formatWinHex32(info.nFileIndexLow);
        }
        ::CloseHandle(h);
    }
    return true;
#else
    char resolvedBuf[PATH_MAX];
    const std::string rawUtf8 = pathToUtf8(photoPath);
    if (::realpath(rawUtf8.c_str(), resolvedBuf) == nullptr) {
        return false;
    }
    std::string realUtf8(resolvedBuf);
#if defined(__APPLE__)
    for (const char* prefix : {"/private/tmp", "/private/var", "/private/etc"}) {
        const size_t plen = std::strlen(prefix);
        if (realUtf8 == prefix ||
            (realUtf8.size() > plen && realUtf8.compare(0, plen, prefix) == 0 && realUtf8[plen] == '/')) {
            realUtf8.erase(0, std::strlen("/private"));
            break;
        }
    }
#endif
    struct stat st {};
    if (::stat(realUtf8.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    outStamp.resolvedPath = realUtf8;
    outStamp.fileName = fp_detail::extractFileNameUtf8(realUtf8);
    fp_detail::fillStampFromPosixStat(st, outStamp);
    outStamp.isCloudOnly = isCloudOnlyPlaceholderFile(pathFromUtf8(realUtf8));
    return true;
#endif
}

// 仅查询进程内指纹缓存（保存 upsert 等零读盘路径使用）。
inline std::optional<std::string> lookupCachedPhotoFingerprint(
    const std::string& pathUtf8,
    uint64_t fileSize,
    int64_t mtimeNs,
    uint64_t posixFileNumber = 0,
    int64_t winCreatedTicks = 0,
    const std::string& winFileId = "",
    bool forceWindowsIgnoreCase = false) {
    return fp_detail::globalCache().lookup(
        fp_detail::makePlatformCachePathKey(pathUtf8, forceWindowsIgnoreCase),
        fileSize,
        mtimeNs,
        posixFileNumber,
        winCreatedTicks,
        winFileId);
}

namespace fp_detail {

template <typename ReadAtFn>
inline PhotoFingerprintStatus hashPhotoSegmentsWithReader(
    const std::filesystem::path& resolvedFsPath,
    uint64_t fileSize,
    ReadAtFn&& readAt,
    const std::function<bool()>& isCancelled,
    std::string& outHex) {
    hash::Blake2b hasher(16u);
    const std::string prefix = std::to_string(fileSize) + ":";
    hasher.update(prefix.data(), prefix.size());

    std::function<void(const std::filesystem::path&)> midHook;
    {
        auto& hooks = testHooks();
        std::lock_guard<std::mutex> lk(hooks.mtx);
        midHook = hooks.afterFirstChunkHook;
    }

    if (fileSize > 0u) {
        if (fileSize <= kPhotoFingerprintFullReadMaxBytes) {
            std::vector<uint8_t> buf(static_cast<size_t>(fileSize));
            if (!readAt(0u, buf.data(), buf.size())) {
                return PhotoFingerprintStatus::IoError;
            }
            if (midHook) {
                midHook(resolvedFsPath);
            }
            hasher.update(buf.data(), buf.size());
        } else {
            const size_t chunk = static_cast<size_t>(kPhotoFingerprintChunkBytes);
            const uint64_t offsets[3] = {
                0ULL,
                (fileSize - kPhotoFingerprintChunkBytes) / 2ULL,
                fileSize - kPhotoFingerprintChunkBytes,
            };
            std::vector<uint8_t> buf(chunk);
            for (int seg = 0; seg < 3; ++seg) {
                if (isCancelled && isCancelled()) {
                    return PhotoFingerprintStatus::Cancelled;
                }
                if (!readAt(offsets[seg], buf.data(), chunk)) {
                    return PhotoFingerprintStatus::IoError;
                }
                hasher.update(buf.data(), chunk);
                if (seg == 0 && midHook) {
                    midHook(resolvedFsPath);
                }
            }
        }
    } else if (midHook) {
        midHook(resolvedFsPath);
    }

    outHex = hasher.finish();
    return PhotoFingerprintStatus::Ok;
}

inline PhotoFingerprintOutcome readSingleHandleAndHash(
    const std::filesystem::path& resolvedFsPath,
    const PhotoFileStamp& initialStamp,
    const std::function<bool()>& isCancelled) {
    PhotoFingerprintOutcome out;
    out.stamp = initialStamp;

    if (isCancelled && isCancelled()) {
        out.status = PhotoFingerprintStatus::Cancelled;
        return out;
    }

#if defined(_WIN32)
    HANDLE h = ::CreateFileW(
        resolvedFsPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        out.status = PhotoFingerprintStatus::MissingOrNotRegular;
        return out;
    }
    struct HandleGuard {
        HANDLE handle;
        ~HandleGuard() { if (handle != INVALID_HANDLE_VALUE) ::CloseHandle(handle); }
    } guard{h};

    BY_HANDLE_FILE_INFORMATION beforeInfo{};
    if (!::GetFileInformationByHandle(h, &beforeInfo) ||
        (beforeInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
        out.status = PhotoFingerprintStatus::MissingOrNotRegular;
        return out;
    }
    PhotoFileStamp beforeStamp = initialStamp;
    fillStampFromWinHandleInfo(beforeInfo, beforeStamp);
    auto readAt = [&](uint64_t offset, uint8_t* buf, size_t len) -> bool {
        return preadExactWin(h, offset, buf, len);
    };
#else
    const std::string openUtf8 = pathToUtf8(resolvedFsPath);
    const int fd = ::open(openUtf8.c_str(), O_RDONLY);
    if (fd < 0) {
        out.status = PhotoFingerprintStatus::MissingOrNotRegular;
        return out;
    }
    struct FdGuard {
        int handle;
        ~FdGuard() { if (handle >= 0) ::close(handle); }
    } guard{fd};

    struct stat beforeSt {};
    if (::fstat(fd, &beforeSt) != 0 || !S_ISREG(beforeSt.st_mode)) {
        out.status = PhotoFingerprintStatus::MissingOrNotRegular;
        return out;
    }
    PhotoFileStamp beforeStamp = initialStamp;
    fillStampFromPosixStat(beforeSt, beforeStamp);
    auto readAt = [&](uint64_t offset, uint8_t* buf, size_t len) -> bool {
        return preadExactPosix(fd, offset, buf, len);
    };
#endif

    std::string computedHex;
    const PhotoFingerprintStatus segStatus = hashPhotoSegmentsWithReader(
        resolvedFsPath, beforeStamp.fileSize, readAt, isCancelled, computedHex);
    if (segStatus != PhotoFingerprintStatus::Ok) {
        out.status = segStatus;
        return out;
    }

    PhotoFileStamp afterStamp = initialStamp;
#if defined(_WIN32)
    BY_HANDLE_FILE_INFORMATION afterInfo{};
    if (!::GetFileInformationByHandle(h, &afterInfo)) {
        out.status = PhotoFingerprintStatus::IoError;
        return out;
    }
    fillStampFromWinHandleInfo(afterInfo, afterStamp);
#else
    struct stat afterSt {};
    if (::fstat(fd, &afterSt) != 0) {
        out.status = PhotoFingerprintStatus::IoError;
        return out;
    }
    fillStampFromPosixStat(afterSt, afterStamp);
#endif

    // 读前与读后在同一个句柄上核对大小、时间和文件标识，变了就当作没算出来。
    if (!stampsIdenticalOnHandle(beforeStamp, afterStamp)) {
        out.status = PhotoFingerprintStatus::ChangedDuringRead;
        return out;
    }

    out.status = PhotoFingerprintStatus::Ok;
    out.stamp = beforeStamp;
    out.fingerprintHex = std::move(computedHex);
    return out;
}

}  // namespace fp_detail

// 读取（或从进程内缓存命中）单张照片的内容指纹；allowCloudDownload=false 时跳过云盘仅在线文件。
inline PhotoFingerprintOutcome getOrComputePhotoFileFingerprint(
    const std::filesystem::path& photoPath,
    bool allowCloudDownload,
    const std::function<bool()>& isCancelled = {}) {
    PhotoFingerprintOutcome out;
    if (!readPhotoFileStamp(photoPath, out.stamp)) {
        out.status = PhotoFingerprintStatus::MissingOrNotRegular;
        return out;
    }

    const std::string cacheKey = fp_detail::makePlatformCachePathKey(out.stamp.resolvedPath);
    if (const auto cached = fp_detail::globalCache().lookup(
            cacheKey,
            out.stamp.fileSize,
            out.stamp.mtimeNs,
            out.stamp.posixFileNumber,
            out.stamp.winCreatedTicks,
            out.stamp.winFileId);
        cached.has_value()) {
        out.status = PhotoFingerprintStatus::Ok;
        out.fingerprintHex = *cached;
        out.fromCache = true;
        return out;
    }

    if (!allowCloudDownload && out.stamp.isCloudOnly) {
        out.status = PhotoFingerprintStatus::SkippedCloudOnly;
        return out;
    }

    out = fp_detail::readSingleHandleAndHash(pathFromUtf8(out.stamp.resolvedPath), out.stamp, isCancelled);
    if (out.status == PhotoFingerprintStatus::Ok) {
        fp_detail::globalCache().put(fp_detail::CachedFingerprintEntry{
            cacheKey,
            out.stamp.fileSize,
            out.stamp.mtimeNs,
            out.stamp.posixFileNumber,
            out.stamp.winCreatedTicks,
            out.stamp.winFileId,
            out.fingerprintHex,
        });
    }
    return out;
}

inline void clearPhotoFingerprintCacheForTesting() {
    fp_detail::globalCache().clear();
}

inline size_t photoFingerprintCacheSizeForTesting() {
    return fp_detail::globalCache().size();
}

inline void setPhotoFingerprintCacheLimitForTesting(size_t maxEntries) {
    fp_detail::globalCache().setMaxEntriesForTesting(maxEntries);
}

inline void resetPhotoFingerprintIoCountersForTesting() noexcept {
    fp_detail::ioBytesReadCounter().store(0u, std::memory_order_relaxed);
    fp_detail::ioReadCallsCounter().store(0u, std::memory_order_relaxed);
}

inline uint64_t photoFingerprintBytesReadForTesting() noexcept {
    return fp_detail::ioBytesReadCounter().load(std::memory_order_relaxed);
}

inline uint64_t photoFingerprintReadCallsForTesting() noexcept {
    return fp_detail::ioReadCallsCounter().load(std::memory_order_relaxed);
}

inline void setCloudOnlyTestPredicateForTesting(
    std::function<bool(const std::filesystem::path&)> predicate) {
    auto& hooks = fp_detail::testHooks();
    std::lock_guard<std::mutex> lk(hooks.mtx);
    hooks.cloudOnlyPredicate = std::move(predicate);
}

inline void setMidReadHookForTesting(
    std::function<void(const std::filesystem::path&)> hook) {
    auto& hooks = fp_detail::testHooks();
    std::lock_guard<std::mutex> lk(hooks.mtx);
    hooks.afterFirstChunkHook = std::move(hook);
}

}  // namespace sony2fuji::platform
