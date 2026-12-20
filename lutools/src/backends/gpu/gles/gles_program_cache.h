#pragma once

#include <GLES3/gl31.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace sony2fuji::gles_detail {

struct GlesProgramCacheStats {
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t writes = 0;
    uint64_t fallbacks = 0;
    bool lastLookupHit = false;
    bool binaryFormatsSupported = false;
    std::string lastCacheFile;
};

inline std::array<uint8_t, 32> sha256Bytes(const void* data, size_t len) {
    static constexpr uint32_t kK[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    auto rotr = [](uint32_t x, uint32_t n) -> uint32_t { return (x >> n) | (x << (32u - n)); };
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    const auto* src = static_cast<const uint8_t*>(data);
    const uint64_t bitLen = static_cast<uint64_t>(len) * 8ULL;
    const size_t rem = (len + 9u) % 64u;
    const size_t total = len + 9u + (rem == 0u ? 0u : (64u - rem));
    std::vector<uint8_t> buf(total, 0u);
    if (len > 0u) {
        std::memcpy(buf.data(), src, len);
    }
    buf[len] = 0x80u;
    for (int i = 0; i < 8; ++i) {
        buf[total - 1u - static_cast<size_t>(i)] = static_cast<uint8_t>((bitLen >> (i * 8)) & 0xffu);
    }
    for (size_t off = 0; off < total; off += 64u) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            const size_t j = off + static_cast<size_t>(i) * 4u;
            w[i] = (static_cast<uint32_t>(buf[j]) << 24) |
                   (static_cast<uint32_t>(buf[j + 1u]) << 16) |
                   (static_cast<uint32_t>(buf[j + 2u]) << 8) |
                   static_cast<uint32_t>(buf[j + 3u]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = hh + S1 + ch + kK[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    std::array<uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i) {
        out[static_cast<size_t>(i) * 4u + 0u] = static_cast<uint8_t>((h[i] >> 24) & 0xffu);
        out[static_cast<size_t>(i) * 4u + 1u] = static_cast<uint8_t>((h[i] >> 16) & 0xffu);
        out[static_cast<size_t>(i) * 4u + 2u] = static_cast<uint8_t>((h[i] >> 8) & 0xffu);
        out[static_cast<size_t>(i) * 4u + 3u] = static_cast<uint8_t>(h[i] & 0xffu);
    }
    return out;
}

inline std::string sha256Hex(const void* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    const auto digest = sha256Bytes(data, len);
    std::string out(64u, '0');
    for (size_t i = 0; i < 32u; ++i) {
        out[i * 2u] = kHex[(digest[i] >> 4u) & 0xfu];
        out[i * 2u + 1u] = kHex[digest[i] & 0xfu];
    }
    return out;
}

inline std::string glesProgramCacheDir() {
    if (const char* env = std::getenv("RAWLAB_GLES_SHADER_CACHE_DIR")) {
        if (*env != '\0') {
            if (std::strcmp(env, "0") == 0 || std::strcmp(env, "off") == 0) {
                return {};
            }
            return std::string(env);
        }
    }
    if (const char* appData = std::getenv("RAWLAB_APPDATA_ROOT"); appData && *appData != '\0') {
        return (std::filesystem::path(appData) / "gles_shader_cache").string();
    }
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg != '\0') {
        return (std::filesystem::path(xdg) / "rawlab" / "gles_shader_cache").string();
    }
    if (const char* home = std::getenv("HOME"); home && *home != '\0') {
        return (std::filesystem::path(home) / ".cache" / "rawlab" / "gles_shader_cache").string();
    }
    if (const char* tmp = std::getenv("TMPDIR"); tmp && *tmp != '\0') {
        return (std::filesystem::path(tmp) / "rawlab_gles_shader_cache").string();
    }
    return "/data/local/tmp/rawlab_gles_shader_cache";
}

struct DiskProgramHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t binaryFormat;
    uint32_t payloadSize;
    uint8_t payloadSha256[32];
};
static_assert(sizeof(DiskProgramHeader) == 48);

inline constexpr uint32_t makeDiskProgramMagic(char a, char b, char c, char d) noexcept {
    return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8) |
           static_cast<uint32_t>(static_cast<uint8_t>(d));
}

inline constexpr uint32_t kDiskProgramMagic = makeDiskProgramMagic('R', 'L', 'G', 'P');
static_assert(kDiskProgramMagic == 0x524c4750u);
inline constexpr uint32_t kDiskProgramVersion = 1u;
inline constexpr uint32_t kMaxProgramBinaryBytes = 64u * 1024u * 1024u;

inline std::string glStrOrUnknown(GLenum name) {
    const GLubyte* s = glGetString(name);
    return s ? std::string(reinterpret_cast<const char*>(s)) : std::string("unknown");
}

inline std::vector<GLint> queryProgramBinaryFormats() {
    GLint count = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &count);
    if (count <= 0) return {};
    const GLint clamped = std::min(count, 256);
    std::vector<GLint> formats(static_cast<size_t>(clamped), 0);
    glGetIntegerv(GL_PROGRAM_BINARY_FORMATS, formats.data());
    return formats;
}

inline std::string buildProgramCachePath(const char* label, const char* source, const std::vector<GLint>& formats) {
    const std::string dir = glesProgramCacheDir();
    if (dir.empty() || !source) return {};
    const std::string srcHash = sha256Hex(source, std::strlen(source));
    std::ostringstream fp;
    fp << "gles_program_cache_v" << kDiskProgramVersion << '\n'
       << (label ? label : "shader") << '\n'
       << glStrOrUnknown(GL_VENDOR) << '\n'
       << glStrOrUnknown(GL_RENDERER) << '\n'
       << glStrOrUnknown(GL_VERSION) << '\n';
    for (size_t i = 0; i < formats.size(); ++i) {
        if (i > 0u) fp << ',';
        fp << formats[i];
    }
    fp << '\n' << srcHash << '\n';
    const std::string fpStr = fp.str();
    const std::string key = sha256Hex(fpStr.data(), fpStr.size());
    return (std::filesystem::path(dir) / (std::string(label ? label : "shader") + "_" + key + ".bin")).string();
}

inline bool writeFileAtomically(const std::string& path, const void* data, size_t size) {
    if (path.empty() || !data || size == 0u) return false;
    std::error_code ec;
    const std::filesystem::path target(path);
    const std::filesystem::path parent = target.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) return false;
    }
    static std::atomic<uint64_t> seq{0};
    const uint64_t id = seq.fetch_add(1u, std::memory_order_relaxed);
#if !defined(_WIN32)
    const std::string tmpPath = (parent / (".tmp_" + target.filename().string() + "." +
        std::to_string(static_cast<unsigned long>(::getpid())) + "." + std::to_string(id))).string();
    const int fd = ::open(tmpPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t written = 0u;
    bool ok = true;
    while (written < size) {
        const ssize_t n = ::write(fd, ptr + written, size - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        written += static_cast<size_t>(n);
    }
    if (ok && ::fsync(fd) != 0 && errno != EINVAL) {
        // EINVAL occurs on some virtual/memory filesystems; tolerate only EINVAL.
        ok = false;
    }
    ::close(fd);
    if (!ok || ::rename(tmpPath.c_str(), path.c_str()) != 0) {
        ::unlink(tmpPath.c_str());
        return false;
    }
    return true;
#else
    const std::string tmpPath = path + ".tmp." + std::to_string(id);
    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    out.flush();
    if (!out) return false;
    out.close();
    std::filesystem::rename(tmpPath, target, ec);
    if (ec) {
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
    return true;
#endif
}

inline GLuint tryLoadCachedProgram(const std::string& cachePath, const std::vector<GLint>& formats,
    bool* hadBadEntry = nullptr) {
    if (hadBadEntry) *hadBadEntry = false;
    if (cachePath.empty() || formats.empty()) return 0;
    std::ifstream in(cachePath, std::ios::binary | std::ios::ate);
    if (!in) return 0;
    const std::streamoff rawSize = in.tellg();
    if (rawSize <= static_cast<std::streamoff>(sizeof(DiskProgramHeader))) {
        if (hadBadEntry) *hadBadEntry = true;
        return 0;
    }
    const size_t fileSize = static_cast<size_t>(rawSize);
    if (fileSize > sizeof(DiskProgramHeader) + kMaxProgramBinaryBytes) {
        if (hadBadEntry) *hadBadEntry = true;
        return 0;
    }
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> bytes(fileSize);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(fileSize))) {
        if (hadBadEntry) *hadBadEntry = true;
        return 0;
    }
    DiskProgramHeader hdr{};
    std::memcpy(&hdr, bytes.data(), sizeof(hdr));
    if (hdr.magic != kDiskProgramMagic || hdr.version != kDiskProgramVersion ||
        hdr.payloadSize == 0u || hdr.payloadSize > kMaxProgramBinaryBytes ||
        sizeof(hdr) + static_cast<size_t>(hdr.payloadSize) != fileSize) {
        if (hadBadEntry) *hadBadEntry = true;
        return 0;
    }
    const bool formatSupported = std::any_of(formats.begin(), formats.end(), [&](GLint fmt) {
        return static_cast<uint32_t>(fmt) == hdr.binaryFormat;
    });
    if (!formatSupported) {
        if (hadBadEntry) *hadBadEntry = true;
        return 0;
    }
    const auto digest = sha256Bytes(bytes.data() + sizeof(hdr), hdr.payloadSize);
    if (std::memcmp(digest.data(), hdr.payloadSha256, 32u) != 0) {
        if (hadBadEntry) *hadBadEntry = true;
        return 0;
    }
    while (glGetError() != GL_NO_ERROR) {}
    const GLuint program = glCreateProgram();
    if (program == 0u) return 0;
    glProgramBinary(program, static_cast<GLenum>(hdr.binaryFormat),
        bytes.data() + sizeof(hdr), static_cast<GLsizei>(hdr.payloadSize));
    const GLenum err = glGetError();
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (err != GL_NO_ERROR || linked != GL_TRUE) {
        glDeleteProgram(program);
        if (hadBadEntry) *hadBadEntry = true;
        return 0;
    }
    return program;
}

inline bool saveCachedProgram(const std::string& cachePath, GLuint program) {
    if (cachePath.empty() || program == 0u) return false;
    GLint binLen = 0;
    glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &binLen);
    if (binLen <= 0 || static_cast<uint64_t>(binLen) > kMaxProgramBinaryBytes) return false;
    std::vector<uint8_t> payload(static_cast<size_t>(binLen));
    GLenum format = 0;
    GLsizei outLen = 0;
    glGetProgramBinary(program, binLen, &outLen, &format, payload.data());
    if (glGetError() != GL_NO_ERROR || outLen <= 0 || outLen > binLen) return false;
    payload.resize(static_cast<size_t>(outLen));
    DiskProgramHeader hdr{};
    hdr.magic = kDiskProgramMagic;
    hdr.version = kDiskProgramVersion;
    hdr.binaryFormat = static_cast<uint32_t>(format);
    hdr.payloadSize = static_cast<uint32_t>(outLen);
    const auto digest = sha256Bytes(payload.data(), payload.size());
    std::memcpy(hdr.payloadSha256, digest.data(), 32u);
    std::vector<uint8_t> fileBytes(sizeof(hdr) + payload.size());
    std::memcpy(fileBytes.data(), &hdr, sizeof(hdr));
    std::memcpy(fileBytes.data() + sizeof(hdr), payload.data(), payload.size());
    return writeFileAtomically(cachePath, fileBytes.data(), fileBytes.size());
}

inline GLuint compileAndLinkComputeProgramCached(const char* label, const char* source,
    GlesProgramCacheStats* stats = nullptr, std::string* errorLog = nullptr) {
    if (errorLog) errorLog->clear();
    if (!source) return 0u;
    const std::vector<GLint> formats = queryProgramBinaryFormats();
    const bool binarySupported = !formats.empty();
    std::string cachePath;
    if (binarySupported) {
        cachePath = buildProgramCachePath(label, source, formats);
    }
    if (stats) {
        stats->binaryFormatsSupported = binarySupported;
        stats->lastLookupHit = false;
        stats->lastCacheFile = cachePath;
    }
    bool badEntry = false;
    if (binarySupported && !cachePath.empty()) {
        if (const GLuint cached = tryLoadCachedProgram(cachePath, formats, &badEntry)) {
            if (stats) {
                ++stats->hits;
                stats->lastLookupHit = true;
            }
            return cached;
        }
        if (badEntry && stats) {
            ++stats->fallbacks;
        }
    }

    const GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
    if (shader == 0u) return 0u;
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled != GL_TRUE) {
        if (errorLog) {
            char log[4096]{};
            glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
            *errorLog = log;
        }
        glDeleteShader(shader);
        return 0u;
    }
    const GLuint program = glCreateProgram();
    if (program == 0u) {
        glDeleteShader(shader);
        return 0u;
    }
    if (binarySupported) {
        glProgramParameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    }
    glAttachShader(program, shader);
    glLinkProgram(program);
    glDeleteShader(shader);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        if (errorLog) {
            char log[4096]{};
            glGetProgramInfoLog(program, sizeof(log), nullptr, log);
            *errorLog = log;
        }
        glDeleteProgram(program);
        return 0u;
    }
    if (stats) {
        ++stats->misses;
        stats->lastLookupHit = false;
    }
    if (binarySupported && !cachePath.empty() && saveCachedProgram(cachePath, program)) {
        if (stats) {
            ++stats->writes;
        }
    }
    return program;
}

}
