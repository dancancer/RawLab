#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>

namespace sony2fuji::hash {
namespace blake2b_detail {

inline constexpr std::array<uint64_t, 8> kIv = {
    0x6a09e667f3bcc908ULL,
    0xbb67ae8584caa73bULL,
    0x3c6ef372fe94f82bULL,
    0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL,
    0x9b05688c2b3e6c1fULL,
    0x1f83d9abfb41bd6bULL,
    0x5be0cd19137e2179ULL,
};

inline constexpr uint8_t kSigma[12][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
    {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4},
    {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
    {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13},
    {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11},
    {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
    {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5},
    {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0},
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
};

inline constexpr uint64_t rotr64(uint64_t x, unsigned n) noexcept {
    return (x >> n) | (x << (64u - n));
}

inline uint64_t loadLe64(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(p[0]) |
           (static_cast<uint64_t>(p[1]) << 8) |
           (static_cast<uint64_t>(p[2]) << 16) |
           (static_cast<uint64_t>(p[3]) << 24) |
           (static_cast<uint64_t>(p[4]) << 32) |
           (static_cast<uint64_t>(p[5]) << 40) |
           (static_cast<uint64_t>(p[6]) << 48) |
           (static_cast<uint64_t>(p[7]) << 56);
}

inline void storeLe64(uint8_t* p, uint64_t v) noexcept {
    for (unsigned i = 0; i < 8u; ++i) {
        p[i] = static_cast<uint8_t>((v >> (8u * i)) & 0xFFu);
    }
}

inline void mixG(uint64_t& a, uint64_t& b, uint64_t& c, uint64_t& d, uint64_t x, uint64_t y) noexcept {
    a = a + b + x;
    d = rotr64(d ^ a, 32);
    c = c + d;
    b = rotr64(b ^ c, 24);
    a = a + b + y;
    d = rotr64(d ^ a, 16);
    c = c + d;
    b = rotr64(b ^ c, 63);
}

// 不经过 iostream，避免受全局 locale 数字分组影响。
inline std::string formatLowerHex(const uint8_t* bytes, size_t count) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(count * 2u, '\0');
    for (size_t i = 0; i < count; ++i) {
        out[2u * i] = kHex[bytes[i] >> 4];
        out[2u * i + 1u] = kHex[bytes[i] & 0x0Fu];
    }
    return out;
}

}  // namespace blake2b_detail

// RFC 7693 无密钥 BLAKE2b 摘要计算器（支持 1..64 字节摘要长度，照片内容指纹默认用 16 字节）。
class Blake2b {
public:
    static constexpr size_t kBlockBytes = 128u;
    static constexpr size_t kMaxDigestBytes = 64u;

    explicit Blake2b(size_t digestBytes = 16u) : digestBytes_(digestBytes) {
        if (digestBytes_ == 0u || digestBytes_ > kMaxDigestBytes) {
            throw std::invalid_argument("BLAKE2b digest size must be in 1..64");
        }
        h_ = blake2b_detail::kIv;
        h_[0] ^= 0x01010000ULL ^ static_cast<uint64_t>(digestBytes_);
    }

    void update(const void* data, size_t size) {
        if (finished_) {
            throw std::runtime_error("BLAKE2b already finished");
        }
        if (size == 0u) {
            return;
        }
        if (!data) {
            throw std::invalid_argument("BLAKE2b input pointer is null");
        }

        const auto* ptr = static_cast<const uint8_t*>(data);
        size_t remaining = size;

        // 之前恰好攒满 128 字节时不能提前压缩，只有确认后面还有新字节时才作为非末块压缩。
        if (bufLen_ == kBlockBytes) {
            addByteCount(kBlockBytes);
            compress(buf_.data(), false);
            bufLen_ = 0u;
        }

        if (bufLen_ > 0u) {
            const size_t fill = std::min(kBlockBytes - bufLen_, remaining);
            std::memcpy(buf_.data() + bufLen_, ptr, fill);
            bufLen_ += fill;
            ptr += fill;
            remaining -= fill;
            if (bufLen_ == kBlockBytes && remaining > 0u) {
                addByteCount(kBlockBytes);
                compress(buf_.data(), false);
                bufLen_ = 0u;
            }
        }

        while (remaining > kBlockBytes) {
            addByteCount(kBlockBytes);
            compress(ptr, false);
            ptr += kBlockBytes;
            remaining -= kBlockBytes;
        }

        if (remaining > 0u) {
            std::memcpy(buf_.data() + bufLen_, ptr, remaining);
            bufLen_ += remaining;
        }
    }

    std::string finish() {
        if (finished_) {
            throw std::runtime_error("BLAKE2b already finished");
        }
        finished_ = true;
        addByteCount(bufLen_);
        if (bufLen_ < kBlockBytes) {
            std::fill(buf_.begin() + static_cast<std::ptrdiff_t>(bufLen_), buf_.end(), uint8_t(0));
        }
        compress(buf_.data(), true);

        std::array<uint8_t, kMaxDigestBytes> raw{};
        for (size_t i = 0u; i < 8u; ++i) {
            blake2b_detail::storeLe64(raw.data() + i * 8u, h_[i]);
        }
        return blake2b_detail::formatLowerHex(raw.data(), digestBytes_);
    }

private:
    void addByteCount(size_t n) noexcept {
        const uint64_t nextLow = t0_ + static_cast<uint64_t>(n);
        if (nextLow < t0_) {
            ++t1_;
        }
        t0_ = nextLow;
    }

    void compress(const uint8_t* block, bool isLast) noexcept {
        uint64_t m[16];
        for (size_t i = 0u; i < 16u; ++i) {
            m[i] = blake2b_detail::loadLe64(block + i * 8u);
        }

        uint64_t v[16];
        for (size_t i = 0u; i < 8u; ++i) {
            v[i] = h_[i];
            v[i + 8u] = blake2b_detail::kIv[i];
        }
        v[12] ^= t0_;
        v[13] ^= t1_;
        if (isLast) {
            v[14] = ~v[14];
        }

        for (size_t r = 0u; r < 12u; ++r) {
            const uint8_t* s = blake2b_detail::kSigma[r];
            blake2b_detail::mixG(v[0], v[4], v[8], v[12], m[s[0]], m[s[1]]);
            blake2b_detail::mixG(v[1], v[5], v[9], v[13], m[s[2]], m[s[3]]);
            blake2b_detail::mixG(v[2], v[6], v[10], v[14], m[s[4]], m[s[5]]);
            blake2b_detail::mixG(v[3], v[7], v[11], v[15], m[s[6]], m[s[7]]);
            blake2b_detail::mixG(v[0], v[5], v[10], v[15], m[s[8]], m[s[9]]);
            blake2b_detail::mixG(v[1], v[6], v[11], v[12], m[s[10]], m[s[11]]);
            blake2b_detail::mixG(v[2], v[7], v[8], v[13], m[s[12]], m[s[13]]);
            blake2b_detail::mixG(v[3], v[4], v[9], v[14], m[s[14]], m[s[15]]);
        }

        for (size_t i = 0u; i < 8u; ++i) {
            h_[i] ^= v[i] ^ v[i + 8u];
        }
    }

    size_t digestBytes_ = 16u;
    std::array<uint64_t, 8> h_{};
    std::array<uint8_t, kBlockBytes> buf_{};
    size_t bufLen_ = 0u;
    uint64_t t0_ = 0u;
    uint64_t t1_ = 0u;
    bool finished_ = false;
};

inline std::string blake2bHex(const void* data, size_t size, size_t digestBytes = 16u) {
    Blake2b hasher(digestBytes);
    if (size > 0u) {
        hasher.update(data, size);
    }
    return hasher.finish();
}

inline std::string blake2b128Hex(const void* data, size_t size) {
    return blake2bHex(data, size, 16u);
}

}  // namespace sony2fuji::hash
