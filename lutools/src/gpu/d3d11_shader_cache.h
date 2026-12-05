#pragma once

#include "core/atomic_output_transaction.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <iostream>
#include <stdexcept>
#endif

namespace sony2fuji {

inline constexpr uint32_t kD3D11ShaderCacheVersion = 1;

namespace detail {

inline uint64_t fnv1a64(std::string_view data, uint64_t seed = 14695981039346656037ULL) {
    uint64_t h = seed;
    for (unsigned char c : data) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

inline uint64_t fnv1a64Bytes(const uint8_t* data, size_t size, uint64_t seed = 14695981039346656037ULL) {
    return fnv1a64(std::string_view(reinterpret_cast<const char*>(data), size), seed);
}

inline std::string hex64(uint64_t v) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<size_t>(i)] = kHex[v & 0xF];
        v >>= 4;
    }
    return out;
}

struct ShaderBlobHeader {
    char magic[8];
    uint32_t version;
    uint32_t flags;
    uint64_t sourceLength;
    uint64_t hash1;
    uint64_t hash2;
    uint64_t bytecodeSize;
    uint64_t payloadChecksum;
};

static_assert(sizeof(ShaderBlobHeader) == 56, "ShaderBlobHeader must stay packed without tail padding");

} // namespace detail

struct ShaderCacheKey {
    std::string id;
    uint64_t hash1 = 0;
    uint64_t hash2 = 0;
    uint64_t sourceLength = 0;
    uint32_t flags = 0;
};

inline ShaderCacheKey makeD3D11ShaderCacheKey(
    std::string_view sourceName,
    std::string_view source,
    std::string_view entryPoint,
    std::string_view target,
    uint32_t flags,
    uint32_t version = kD3D11ShaderCacheVersion) {
    auto mix = [&](uint64_t seed) {
        uint64_t h = seed;
        auto feed = [&](std::string_view part) {
            h = detail::fnv1a64(part, h);
            h ^= 0xff;
            h *= 1099511628211ULL;
        };
        feed(std::string_view(reinterpret_cast<const char*>(&version), sizeof(version)));
        feed(sourceName);
        feed(entryPoint);
        feed(target);
        feed(std::string_view(reinterpret_cast<const char*>(&flags), sizeof(flags)));
        feed(source);
        return h;
    };
    const uint64_t h1 = mix(14695981039346656037ULL);
    const uint64_t h2 = mix(0x9e3779b97f4a7c15ULL);
    ShaderCacheKey key;
    key.hash1 = h1;
    key.hash2 = h2;
    key.sourceLength = static_cast<uint64_t>(source.size());
    key.flags = flags;
    key.id = "v" + std::to_string(version) + "_" + detail::hex64(h1) + "_" + detail::hex64(h2);
    return key;
}

inline std::vector<uint8_t> serializeShaderBlob(const ShaderCacheKey& key, const std::vector<uint8_t>& bytecode,
                                                uint32_t version = kD3D11ShaderCacheVersion) {
    detail::ShaderBlobHeader header{};
    std::memcpy(header.magic, "RLDXBC01", 8);
    header.version = version;
    header.flags = key.flags;
    header.sourceLength = key.sourceLength;
    header.hash1 = key.hash1;
    header.hash2 = key.hash2;
    header.bytecodeSize = static_cast<uint64_t>(bytecode.size());
    header.payloadChecksum = detail::fnv1a64Bytes(bytecode.data(), bytecode.size());
    std::vector<uint8_t> out(sizeof(header) + bytecode.size());
    std::memcpy(out.data(), &header, sizeof(header));
    if (!bytecode.empty()) {
        std::memcpy(out.data() + sizeof(header), bytecode.data(), bytecode.size());
    }
    return out;
}

inline bool deserializeShaderBlob(const ShaderCacheKey& key, const std::vector<uint8_t>& raw,
                                  std::vector<uint8_t>& bytecode,
                                  uint32_t version = kD3D11ShaderCacheVersion) {
    if (raw.size() <= sizeof(detail::ShaderBlobHeader)) return false;
    detail::ShaderBlobHeader header{};
    std::memcpy(&header, raw.data(), sizeof(header));
    if (std::memcmp(header.magic, "RLDXBC01", 8) != 0) return false;
    if (header.version != version || header.flags != key.flags ||
        header.sourceLength != key.sourceLength ||
        header.hash1 != key.hash1 || header.hash2 != key.hash2) {
        return false;
    }
    const size_t payloadBytes = raw.size() - sizeof(header);
    if (header.bytecodeSize == 0 || header.bytecodeSize != payloadBytes) return false;
    const uint8_t* payload = raw.data() + sizeof(header);
    if (detail::fnv1a64Bytes(payload, payloadBytes) != header.payloadChecksum) return false;
    bytecode.assign(payload, payload + payloadBytes);
    return true;
}

class ShaderBytecodeCache {
public:
    struct Stats {
        size_t memoryHits = 0;
        size_t diskHits = 0;
        size_t compiles = 0;
    };

    explicit ShaderBytecodeCache(std::filesystem::path diskDirectory = {})
        : diskDirectory_(std::move(diskDirectory)) {}

    template <class CompileFn>
    std::vector<uint8_t> getOrCompile(const ShaderCacheKey& key, CompileFn&& compile,
                                      uint32_t version = kD3D11ShaderCacheVersion) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = memory_.find(key.id);
            if (it != memory_.end()) {
                ++stats_.memoryHits;
                return it->second;
            }
        }

        if (!diskDirectory_.empty()) {
            std::vector<uint8_t> loaded;
            if (readFromDisk(key, loaded, version)) {
                std::lock_guard<std::mutex> lock(mutex_);
                auto [it, inserted] = memory_.emplace(key.id, std::move(loaded));
                if (inserted) ++stats_.diskHits;
                else ++stats_.memoryHits;
                return it->second;
            }
        }

        std::vector<uint8_t> compiled = compile();
        if (!compiled.empty() && !diskDirectory_.empty()) {
            writeToDisk(key, compiled, version);
        }
        std::lock_guard<std::mutex> lock(mutex_);
        auto [it, inserted] = memory_.emplace(key.id, std::move(compiled));
        if (inserted) ++stats_.compiles;
        return it->second;
    }

    Stats stats() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return stats_;
    }

    void clearMemoryForTesting() {
        std::lock_guard<std::mutex> lock(mutex_);
        memory_.clear();
    }

private:
    friend struct ShaderBytecodeCacheTestAccess;

    std::filesystem::path blobPath(const ShaderCacheKey& key) const {
        return diskDirectory_ / (key.id + ".dxbc");
    }

    bool readFromDisk(const ShaderCacheKey& key, std::vector<uint8_t>& out, uint32_t version) const {
        const auto path = blobPath(key);
#if defined(_WIN32)
        // CRT 流未共享 DELETE，原子替换持有删除句柄时会误报缓存未命中；
        // NTFS 在 MoveFileExW 替换或句柄关闭瞬间也可能短暂返回共享/权限冲突，做有界退避重试。
        HANDLE file = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 20; ++attempt) {
            file = CreateFileW(path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (file != INVALID_HANDLE_VALUE) break;
            const DWORD err = GetLastError();
            if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED && err != ERROR_LOCK_VIOLATION) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(attempt < 5 ? 1 : 5));
        }
        if (file == INVALID_HANDLE_VALUE) return false;
        struct CloseFile {
            HANDLE handle;
            ~CloseFile() { CloseHandle(handle); }
        } close{file};
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file, &size) ||
            size.QuadPart <= static_cast<LONGLONG>(sizeof(detail::ShaderBlobHeader)) ||
            size.QuadPart > 16 * 1024 * 1024) {
            return false;
        }
        std::vector<uint8_t> raw(static_cast<size_t>(size.QuadPart));
        DWORD bytesRead = 0;
        if (!ReadFile(file, raw.data(), static_cast<DWORD>(raw.size()), &bytesRead, nullptr) ||
            bytesRead != raw.size()) return false;
#else
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) return false;
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in) return false;
        const auto size = in.tellg();
        if (size <= static_cast<std::streamoff>(sizeof(detail::ShaderBlobHeader)) ||
            size > static_cast<std::streamoff>(16 * 1024 * 1024)) {
            return false;
        }
        in.seekg(0);
        std::vector<uint8_t> raw(static_cast<size_t>(size));
        if (!in.read(reinterpret_cast<char*>(raw.data()), size)) return false;
#endif
        return deserializeShaderBlob(key, raw, out, version);
    }

    void writeToDisk(const ShaderCacheKey& key, const std::vector<uint8_t>& bytecode, uint32_t version) const {
        const auto target = blobPath(key);
        const auto serialized = serializeShaderBlob(key, bytecode, version);
        AtomicOutputOptions options;
        options.stagingPrefix = key.id + ".tmp";
        options.stagingExtension = ".tmp";
        options.modePolicy = OutputModePolicy::Standard0644;
        options.rejectSymlinkTarget = true;
        options.createParentDirs = true;
        options.syncFile = true;
        options.winRetryOnTransient = true;
        AtomicOutputTransaction tx(target, options);
        if (tx.begin() != AtomicOutputStatus::Ok) return;
        if (tx.writeAll(serialized.data(), serialized.size(), false) != AtomicOutputStatus::Ok) return;
        (void)tx.commit();
    }

    std::filesystem::path diskDirectory_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::vector<uint8_t>> memory_;
    Stats stats_;
};

#if defined(_WIN32)
inline std::filesystem::path defaultD3D11ShaderCacheDirectory() {
    wchar_t buffer[MAX_PATH]{};
    // 与 RawLabWindows AppPaths 同一规则：RAWLAB_APPDATA_ROOT（去空白后非空）替代整个应用数据根。
    // 测试与远端验证靠它隔离用户数据；只看 LOCALAPPDATA 会把着色器缓存写进用户的真实目录。
    // 动态长度：根路径不受 MAX_PATH 限制（AppPaths 也没有），过长时不应悄悄回退到用户目录。
    const DWORD rootSize = GetEnvironmentVariableW(L"RAWLAB_APPDATA_ROOT", nullptr, 0);
    if (rootSize > 1) {
        std::wstring root(rootSize, L'\0');
        root.resize(GetEnvironmentVariableW(L"RAWLAB_APPDATA_ROOT", root.data(), rootSize));
        const auto first = root.find_first_not_of(L" \t\r\n");
        if (first != std::wstring::npos) {
            root = root.substr(first, root.find_last_not_of(L" \t\r\n") - first + 1);
            std::error_code ec;
            const auto absolute = std::filesystem::absolute(std::filesystem::path(root), ec);
            return (ec ? std::filesystem::path(root) : absolute) / L"shader-cache";
        }
    }
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(buffer) / L"RawLab" / L"shader-cache";
    }
    const DWORD tmpLen = GetTempPathW(MAX_PATH, buffer);
    if (tmpLen > 0 && tmpLen < MAX_PATH) {
        return std::filesystem::path(buffer) / L"RawLab" / L"shader-cache";
    }
    return {};
}

inline ShaderBytecodeCache& sharedD3D11ShaderCache() {
    static ShaderBytecodeCache cache(defaultD3D11ShaderCacheDirectory());
    return cache;
}

template <class CheckFn>
inline std::vector<uint8_t> compileD3D11Shader(
    std::string_view sourceName,
    std::string_view source,
    std::string_view entryPoint,
    std::string_view target,
    UINT flags,
    CheckFn&& checkedFn) {
    const auto key = makeD3D11ShaderCacheKey(sourceName, source, entryPoint, target, static_cast<uint32_t>(flags));
    return sharedD3D11ShaderCache().getOrCompile(key, [&]() {
        Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
        const std::string nameCopy(sourceName);
        const std::string entryCopy(entryPoint);
        const std::string targetCopy(target);
        const HRESULT compiled = D3DCompile(
            source.data(), source.size(), nameCopy.c_str(), nullptr, nullptr,
            entryCopy.c_str(), targetCopy.c_str(), flags, 0, &code, &errors);
        if (FAILED(compiled) && errors) {
            OutputDebugStringA(static_cast<const char*>(errors->GetBufferPointer()));
            std::cerr << static_cast<const char*>(errors->GetBufferPointer()) << '\n';
        }
        checkedFn(compiled);
        const auto* begin = static_cast<const uint8_t*>(code->GetBufferPointer());
        return std::vector<uint8_t>(begin, begin + code->GetBufferSize());
    });
}
#endif

} // namespace sony2fuji
