// Dual-illuminant interpolation, Bradford chromatic adaptation, and Adobe tone spline
// follow the Adobe DNG Specification (Chapter 6) and Adobe DNG SDK reference algorithms.
// Copyright 2006-2023 Adobe Systems Incorporated. All Rights Reserved.
// See third_party/Adobe-DNG-SDK-LICENSE.txt for the retained license.
#include "sony2fuji/camera_input_profile.h"

#include "base/sha256.h"
#include "codecs/raster/tiff_ifd.h"
#include "codecs/raw/white_balance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace sony2fuji {
namespace {

using Matrix = std::array<double, 9>;
using Vector = std::array<double, 3>;

constexpr uint64_t kMaxTableCells = 4'000'000;
constexpr std::size_t kToneSamples = 4097;
constexpr double kFloatMagnitudeLimit = static_cast<double>(std::numeric_limits<float>::max());
using namespace tiff::DngTag;

constexpr WhitePoint kD50XY{0.3457, 0.3585};
constexpr Vector kD50XYZ{
    0.3457 / 0.3585,
    1.0,
    (1.0 - 0.3457 - 0.3585) / 0.3585};

constexpr Matrix kBradford = {
     0.8951,  0.2664, -0.1614,
    -0.7502,  1.7135,  0.0367,
     0.0389, -0.0685,  1.0296};

constexpr Matrix kSrgbToXyzD65 = {
    0.4124564, 0.3575761, 0.1804375,
    0.2126729, 0.7151522, 0.0721750,
    0.0193339, 0.1191920, 0.9503041};

constexpr Matrix kProPhotoBaseToXyz = {
    0.7977, 0.1352, 0.0313,
    0.2880, 0.7119, 0.0001,
    0.0000, 0.0000, 0.8249};

struct ParseFailure : std::exception {
    explicit ParseFailure(CameraInputProfileError value) : reason(value) {}
    CameraInputProfileError reason;
};

[[noreturn]] void failParse(CameraInputProfileError reason) {
    throw ParseFailure(reason);
}

Vector multiply(const Matrix& m, const Vector& v) noexcept {
    return {
        m[0] * v[0] + m[1] * v[1] + m[2] * v[2],
        m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
        m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

Matrix multiply(const Matrix& a, const Matrix& b) noexcept {
    Matrix r{};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            r[row * 3 + col] = a[row * 3 + 0] * b[0 + col] +
                               a[row * 3 + 1] * b[3 + col] +
                               a[row * 3 + 2] * b[6 + col];
        }
    }
    return r;
}

Matrix diagonal(const Vector& v) noexcept {
    return {v[0], 0.0, 0.0, 0.0, v[1], 0.0, 0.0, 0.0, v[2]};
}

bool inverse(const Matrix& m, Matrix& out) noexcept {
    const double a = m[0], b = m[1], c = m[2];
    const double d = m[3], e = m[4], f = m[5];
    const double g = m[6], h = m[7], i = m[8];
    const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!std::isfinite(det) || std::abs(det) < 1e-18) {
        return false;
    }
    out = {
        (e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det,
        (f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det,
        (d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det};
    return true;
}

bool finiteMatrix(const Matrix& m) noexcept {
    return std::all_of(m.begin(), m.end(), [](double v) {
        return std::isfinite(v) && std::abs(v) <= kFloatMagnitudeLimit;
    });
}

bool fullRank(const Matrix& m) noexcept {
    double values[3][3]{};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            values[row][col] = m[row * 3 + col];
        }
    }
    for (int iter = 0; iter < 32; ++iter) {
        bool rotated = false;
        for (int p = 0; p < 2; ++p) {
            for (int q = p + 1; q < 3; ++q) {
                double alpha = 0.0, beta = 0.0, gamma = 0.0;
                for (int row = 0; row < 3; ++row) {
                    alpha += values[row][p] * values[row][p];
                    beta += values[row][q] * values[row][q];
                    gamma += values[row][p] * values[row][q];
                }
                if (!std::isfinite(alpha) || !std::isfinite(beta) || !std::isfinite(gamma)) {
                    return false;
                }
                if (gamma == 0.0 || std::abs(gamma) <= std::numeric_limits<double>::epsilon() * std::sqrt(alpha * beta)) {
                    continue;
                }
                const double tau = (beta - alpha) / (2.0 * gamma);
                const double t = std::copysign(1.0, tau) / (std::abs(tau) + std::hypot(1.0, tau));
                const double c = 1.0 / std::sqrt(1.0 + t * t);
                const double s = t * c;
                for (int row = 0; row < 3; ++row) {
                    const double left = values[row][p];
                    const double right = values[row][q];
                    values[row][p] = c * left - s * right;
                    values[row][q] = s * left + c * right;
                }
                rotated = true;
            }
        }
        if (!rotated) break;
    }
    std::array<double, 3> singular{};
    for (int col = 0; col < 3; ++col) {
        double norm = 0.0;
        for (int row = 0; row < 3; ++row) norm += values[row][col] * values[row][col];
        if (!std::isfinite(norm)) return false;
        singular[col] = std::sqrt(std::max(0.0, norm));
    }
    std::sort(singular.begin(), singular.end(), std::greater<double>());
    if (!(singular[0] > 0.0) || !std::isfinite(singular[0])) return false;
    const double threshold = singular[0] * 3.0 * std::numeric_limits<double>::epsilon();
    return std::isfinite(singular[2]) && singular[2] > threshold;
}

Vector xyToXyz(WhitePoint wp) noexcept {
    return {wp.x / wp.y, 1.0, (1.0 - wp.x - wp.y) / wp.y};
}

WhitePoint xyzToXy(const Vector& xyz) noexcept {
    const double sum = xyz[0] + xyz[1] + xyz[2];
    if (!std::isfinite(sum) || sum <= 0.0) {
        return kD50XY;
    }
    return {xyz[0] / sum, xyz[1] / sum};
}

Matrix mapWhiteMatrix(WhitePoint white1, WhitePoint white2) noexcept {
    Vector w1 = multiply(kBradford, xyToXyz(white1));
    Vector w2 = multiply(kBradford, xyToXyz(white2));
    for (int i = 0; i < 3; ++i) {
        w1[i] = std::max(w1[i], 0.0);
        w2[i] = std::max(w2[i], 0.0);
    }
    Vector scale{};
    for (int i = 0; i < 3; ++i) {
        const double ratio = w1[i] > 0.0 ? (w2[i] / w1[i]) : 10.0;
        scale[i] = std::clamp(ratio, 0.1, 10.0);
    }
    Matrix invBradford{};
    inverse(kBradford, invBradford);
    return multiply(multiply(invBradford, diagonal(scale)), kBradford);
}

Matrix proPhotoToXyzD50Matrix() noexcept {
    const Vector w1 = multiply(kProPhotoBaseToXyz, Vector{1.0, 1.0, 1.0});
    const Vector scale{kD50XYZ[0] / w1[0], kD50XYZ[1] / w1[1], kD50XYZ[2] / w1[2]};
    return multiply(diagonal(scale), kProPhotoBaseToXyz);
}

Matrix xyzD50ToProPhotoMatrix() noexcept {
    Matrix out{};
    inverse(proPhotoToXyzD50Matrix(), out);
    return out;
}

Matrix proPhotoToLinearSrgbMatrix() noexcept {
    Matrix xyzD65ToSrgb{};
    inverse(kSrgbToXyzD65, xyzD65ToSrgb);
    const Vector srgbWhiteXyz = multiply(kSrgbToXyzD65, Vector{1.0, 1.0, 1.0});
    const WhitePoint srgbWhiteXY = xyzToXy(srgbWhiteXyz);
    const Matrix d50ToD65 = mapWhiteMatrix(kD50XY, srgbWhiteXY);
    return multiply(multiply(xyzD65ToSrgb, d50ToD65), proPhotoToXyzD50Matrix());
}

double srgbEncodeUnbounded(double v) noexcept {
    if (v <= 0.0) return 0.0;
    return v <= 0.0031308 ? (12.92 * v) : (1.055 * std::pow(v, 1.0 / 2.4) - 0.055);
}

double srgbDecodeUnbounded(double u) noexcept {
    if (u <= 0.0) return 0.0;
    return u <= 0.04045 ? (u / 12.92) : std::pow((u + 0.055) / 1.055, 2.4);
}

double wrapHue(double h) noexcept {
    h = std::fmod(h, 6.0);
    if (h < 0.0) h += 6.0;
    return h >= 6.0 ? 0.0 : h;
}

Vector applyUnboundedHsvTable(const Vector& rgb, const DcpTable& table, bool* outOfProPhotoFlag) noexcept {
    if (table.entries.empty() || table.hues < 1 || table.saturations < 2 || table.values < 1) {
        return rgb;
    }
    if (!std::isfinite(rgb[0]) || !std::isfinite(rgb[1]) || !std::isfinite(rgb[2])) {
        return rgb;
    }
    if (rgb[0] < 0.0 || rgb[1] < 0.0 || rgb[2] < 0.0) {
        if (outOfProPhotoFlag) {
            *outOfProPhotoFlag = true;
        }
        return rgb;
    }
    const double high = std::max({rgb[0], rgb[1], rgb[2]});
    const double low = std::min({rgb[0], rgb[1], rgb[2]});
    if (!(high > 0.0)) {
        return rgb;
    }
    const double delta = high - low;
    const double s = delta / high;
    double h = 0.0;
    if (delta > 0.0) {
        if (high == rgb[0]) {
            h = (rgb[1] - rgb[2]) / delta;
        } else if (high == rgb[1]) {
            h = 2.0 + (rgb[2] - rgb[0]) / delta;
        } else {
            h = 4.0 + (rgb[0] - rgb[1]) / delta;
        }
        h = wrapHue(h);
    }

    const double hp = h * static_cast<double>(table.hues) / 6.0;
    const uint32_t h0 = std::min(static_cast<uint32_t>(hp), table.hues - 1);
    const uint32_t h1 = (h0 + 1) % table.hues;
    const double hf = hp - static_cast<double>(h0);

    const double sp = std::clamp(s, 0.0, 1.0) * static_cast<double>(table.saturations - 1);
    const uint32_t s0 = std::min(static_cast<uint32_t>(sp), table.saturations - 2);
    const uint32_t s1 = s0 + 1;
    const double sf = sp - static_cast<double>(s0);

    uint32_t v0 = 0;
    uint32_t v1 = 0;
    double vf = 0.0;
    if (table.values > 1) {
        double vLookup = std::clamp(high, 0.0, 1.0);
        if (table.encoding == 1) {
            vLookup = srgbEncodeUnbounded(vLookup);
        }
        const double vp = vLookup * static_cast<double>(table.values - 1);
        v0 = std::min(static_cast<uint32_t>(vp), table.values - 2);
        v1 = v0 + 1;
        vf = vp - static_cast<double>(v0);
    }

    auto fetch = [&](uint32_t vi, uint32_t hi, uint32_t si) noexcept -> const RGB& {
        const size_t idx = (static_cast<size_t>(vi) * table.hues + hi) * table.saturations + si;
        return table.entries[idx];
    };

    const RGB& e000 = fetch(v0, h0, s0);
    const RGB& e001 = fetch(v0, h0, s1);
    const RGB& e010 = fetch(v0, h1, s0);
    const RGB& e011 = fetch(v0, h1, s1);
    const double h0w = 1.0 - hf;
    const double s0w = 1.0 - sf;

    auto blendPlane = [&](const RGB& p00, const RGB& p01, const RGB& p10, const RGB& p11) noexcept -> Vector {
        return {
            h0w * (s0w * p00.r + sf * p01.r) + hf * (s0w * p10.r + sf * p11.r),
            h0w * (s0w * p00.g + sf * p01.g) + hf * (s0w * p10.g + sf * p11.g),
            h0w * (s0w * p00.b + sf * p01.b) + hf * (s0w * p10.b + sf * p11.b)};
    };

    Vector adj = blendPlane(e000, e001, e010, e011);
    if (v1 != v0) {
        const RGB& e100 = fetch(v1, h0, s0);
        const RGB& e101 = fetch(v1, h0, s1);
        const RGB& e110 = fetch(v1, h1, s0);
        const RGB& e111 = fetch(v1, h1, s1);
        const Vector adj1 = blendPlane(e100, e101, e110, e111);
        const double v0w = 1.0 - vf;
        adj = {
            v0w * adj[0] + vf * adj1[0],
            v0w * adj[1] + vf * adj1[1],
            v0w * adj[2] + vf * adj1[2]};
    }

    const double h2 = wrapHue(h + adj[0] / 60.0);
    const double s2 = s * adj[1];
    double v2 = 0.0;
    if (table.encoding == 1) {
        v2 = srgbDecodeUnbounded(srgbEncodeUnbounded(high) * adj[2]);
    } else {
        v2 = high * adj[2];
    }

    const int sector = static_cast<int>(h2) % 6;
    const double f = h2 - std::floor(h2);
    const double p = v2 * (1.0 - s2);
    const double q = v2 * (1.0 - s2 * f);
    const double t = v2 * (1.0 - s2 * (1.0 - f));
    switch (sector) {
        case 0: return {v2, t, p};
        case 1: return {q, v2, p};
        case 2: return {p, v2, t};
        case 3: return {p, q, v2};
        case 4: return {t, p, v2};
        default: return {v2, p, q};
    }
}

double evalToneOverrange(const std::array<double, kToneSamples>& tone, double slopeAtOne, double x) noexcept {
    if (x <= 0.0) return tone[0];
    if (x <= 1.0) {
        const double pos = x * 4096.0;
        const size_t idx = std::min(static_cast<size_t>(pos), size_t(4095));
        const double frac = pos - static_cast<double>(idx);
        return tone[idx] + (tone[idx + 1] - tone[idx]) * frac;
    }
    return tone[4096] + slopeAtOne * (x - 1.0);
}

Vector applyOverrangeToneCurve(
    const Vector& rgb,
    const std::array<double, kToneSamples>& tone,
    double slopeAtOne) noexcept {
    if (rgb[0] < 0.0 || rgb[1] < 0.0 || rgb[2] < 0.0) {
        return rgb;
    }
    const double mn = std::min({rgb[0], rgb[1], rgb[2]});
    const double mx = std::max({rgb[0], rgb[1], rgb[2]});
    const double lo = evalToneOverrange(tone, slopeAtOne, mn);
    const double hi = evalToneOverrange(tone, slopeAtOne, mx);
    if (mx == mn) {
        return {lo, lo, lo};
    }
    const double invSpan = 1.0 / (mx - mn);
    return {
        lo + (hi - lo) * ((rgb[0] - mn) * invSpan),
        lo + (hi - lo) * ((rgb[1] - mn) * invSpan),
        lo + (hi - lo) * ((rgb[2] - mn) * invSpan)};
}

std::array<uint8_t, 32> hexToSha256(const std::string& hex) {
    std::array<uint8_t, 32> out{};
    auto nibble = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(10 + (c - 'a'));
        if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(10 + (c - 'A'));
        return 0;
    };
    if (hex.size() == 64) {
        for (size_t i = 0; i < 32; ++i) {
            out[i] = static_cast<uint8_t>((nibble(hex[2 * i]) << 4) | nibble(hex[2 * i + 1]));
        }
    }
    return out;
}

struct TagEntry {
    uint16_t type = 0;
    uint32_t count = 0;
    size_t offset = 0;
    size_t byteSize = 0;
};

struct IfdTagView {
    const tiff::Reader& container;
    const uint8_t* bytes = nullptr;
    size_t size = 0;
    std::map<uint16_t, TagEntry> tags;

    uint64_t integer(size_t offset, size_t width) const {
        uint64_t v = 0;
        if (!container.integer(offset, width, v)) failParse(CameraInputProfileError::Malformed);
        return v;
    }

    std::vector<double> numbers(const TagEntry& tag) const {
        using namespace tiff::FieldType;
        size_t width = 0;
        switch (tag.type) {
            case kShort: width = 2; break;
            case kLong: width = 4; break;
            case kRational: width = 8; break;
            case kSRational: width = 8; break;
            case kFloat: width = 4; break;
            case kDouble: width = 8; break;
            default: failParse(CameraInputProfileError::Malformed);
        }
        std::vector<double> out;
        out.reserve(tag.count);
        for (uint32_t i = 0; i < tag.count; ++i) {
            const size_t off = tag.offset + static_cast<size_t>(i) * width;
            if (tag.type == kShort || tag.type == kLong) {
                out.push_back(static_cast<double>(integer(off, width)));
            } else if (tag.type == kRational) {
                const uint32_t num = static_cast<uint32_t>(integer(off, 4));
                const uint32_t den = static_cast<uint32_t>(integer(off + 4, 4));
                if (den == 0) failParse(CameraInputProfileError::Malformed);
                out.push_back(static_cast<double>(num) / static_cast<double>(den));
            } else if (tag.type == kSRational) {
                const int32_t num = static_cast<int32_t>(integer(off, 4));
                const int32_t den = static_cast<int32_t>(integer(off + 4, 4));
                if (den == 0) failParse(CameraInputProfileError::Malformed);
                out.push_back(static_cast<double>(num) / static_cast<double>(den));
            } else if (tag.type == kFloat) {
                const uint32_t bits = static_cast<uint32_t>(integer(off, 4));
                float v = 0.0f;
                std::memcpy(&v, &bits, sizeof(v));
                out.push_back(static_cast<double>(v));
            } else {
                const uint64_t bits = integer(off, 8);
                double v = 0.0;
                std::memcpy(&v, &bits, sizeof(v));
                out.push_back(v);
            }
        }
        return out;
    }

    double scalar(uint16_t key, uint16_t expectedType, double fallback) const {
        const auto it = tags.find(key);
        if (it == tags.end()) return fallback;
        if (it->second.type != expectedType || it->second.count != 1) {
            failParse(CameraInputProfileError::Malformed);
        }
        const auto vals = numbers(it->second);
        if (!std::isfinite(vals[0])) failParse(CameraInputProfileError::Malformed);
        return vals[0];
    }

    std::string asciiText(uint16_t key) const {
        const auto it = tags.find(key);
        if (it == tags.end()) return {};
        if ((it->second.type != tiff::FieldType::kAscii && it->second.type != tiff::FieldType::kByte) ||
            it->second.count == 0 || it->second.count > 65536) {
            failParse(CameraInputProfileError::Malformed);
        }
        std::string text(reinterpret_cast<const char*>(bytes + it->second.offset), it->second.count);
        while (!text.empty() && text.back() == '\0') text.pop_back();
        return text;
    }

    Matrix readMatrix(uint16_t key) const {
        const auto it = tags.find(key);
        if (it == tags.end() || it->second.type != tiff::FieldType::kSRational || it->second.count != 9) {
            failParse(CameraInputProfileError::InvalidCalibration);
        }
        const auto vals = numbers(it->second);
        Matrix m{};
        for (size_t i = 0; i < 9; ++i) m[i] = vals[i];
        return m;
    }

    DcpTable readTable(uint16_t dimsKey, uint16_t dataKey, uint16_t encodingKey) const {
        const auto dimsIt = tags.find(dimsKey);
        const auto dataIt = tags.find(dataKey);
        if (dataIt == tags.end()) return {};
        if (dimsIt == tags.end()) failParse(CameraInputProfileError::InvalidTable);
        if (dimsIt->second.type != tiff::FieldType::kLong ||
            (dimsIt->second.count != 2 && dimsIt->second.count != 3)) {
            failParse(CameraInputProfileError::InvalidTable);
        }
        if (dataIt->second.type != tiff::FieldType::kFloat) failParse(CameraInputProfileError::InvalidTable);
        const auto dims = numbers(dimsIt->second);
        const uint32_t hues = static_cast<uint32_t>(dims[0]);
        const uint32_t sats = static_cast<uint32_t>(dims[1]);
        const uint32_t vals = dims.size() == 3 ? static_cast<uint32_t>(dims[2]) : 1u;
        if (hues < 1 || sats < 2 || vals < 1 ||
            hues > kMaxTableCells / sats || uint64_t(hues) * sats > kMaxTableCells / vals) {
            failParse(CameraInputProfileError::InvalidTable);
        }
        const uint64_t cells = uint64_t(hues) * sats * vals;
        const double encCode = scalar(encodingKey, tiff::FieldType::kLong, 0.0);
        if (encCode != 0.0 && encCode != 1.0) failParse(CameraInputProfileError::InvalidTable);
        if (vals == 1 && encCode == 1.0) failParse(CameraInputProfileError::InvalidTable);
        const uint64_t omittedCount = uint64_t(hues) * (sats - 1) * vals * 3;
        const uint64_t fullCount = cells * 3;
        const bool omitted = dataIt->second.count == omittedCount;
        if (dataIt->second.count != fullCount && !omitted) {
            failParse(CameraInputProfileError::InvalidTable);
        }
        const auto src = numbers(dataIt->second);
        for (size_t i = 0; i < src.size(); ++i) {
            if (!std::isfinite(src[i]) || std::abs(src[i]) > kFloatMagnitudeLimit ||
                (i % 3 != 0 && src[i] < 0.0)) {
                failParse(CameraInputProfileError::InvalidTable);
            }
        }
        DcpTable out;
        out.hues = hues;
        out.saturations = sats;
        out.values = vals;
        out.encoding = static_cast<uint32_t>(encCode);
        out.entries.resize(static_cast<size_t>(cells));
        const uint32_t srcSats = omitted ? (sats - 1) : sats;
        for (uint32_t v = 0; v < vals; ++v) {
            for (uint32_t h = 0; h < hues; ++h) {
                for (uint32_t s = 0; s < sats; ++s) {
                    const size_t dstIdx = (static_cast<size_t>(v) * hues + h) * sats + s;
                    const uint32_t srcS = omitted ? (s > 0 ? s - 1 : 0) : s;
                    const size_t srcBase = ((static_cast<size_t>(v) * hues + h) * srcSats + srcS) * 3;
                    const float dH = static_cast<float>(src[srcBase + 0]);
                    const float dS = static_cast<float>(src[srcBase + 1]);
                    const float dV = (s == 0) ? 1.0f : static_cast<float>(src[srcBase + 2]);
                    if (!omitted && s == 0 && std::abs(src[srcBase + 2] - 1.0) > 1e-4) {
                        // DNG spec requires valScale == 1 at sat == 0; normalize tiny float noise, reject bad tables.
                        failParse(CameraInputProfileError::InvalidTable);
                    }
                    out.entries[dstIdx] = RGB(dH, dS, dV);
                }
            }
        }
        return out;
    }
};

std::array<double, kToneSamples> resampleAdobeToneSpline(const std::vector<double>& points) {
    if (points.size() < 4 || (points.size() & 1u) != 0 || points.size() > 16384) {
        failParse(CameraInputProfileError::InvalidToneCurve);
    }
    const size_t count = points.size() / 2;
    std::vector<double> x(count), y(count);
    for (size_t i = 0; i < count; ++i) {
        x[i] = points[i * 2];
        y[i] = points[i * 2 + 1];
        if (!std::isfinite(x[i]) || !std::isfinite(y[i]) ||
            x[i] < 0.0 || x[i] > 1.0 || y[i] < 0.0 || y[i] > 1.0 ||
            (i > 0 && x[i] <= x[i - 1])) {
            failParse(CameraInputProfileError::InvalidToneCurve);
        }
    }
    std::vector<double> h(count - 1), second(count, 0.0);
    for (size_t i = 0; i + 1 < count; ++i) h[i] = x[i + 1] - x[i];
    if (count > 2) {
        std::vector<double> diag(count - 2), rhs(count - 2);
        for (size_t i = 0; i + 2 < count; ++i) {
            diag[i] = 2.0 * (h[i] + h[i + 1]);
            rhs[i] = 6.0 * ((y[i + 2] - y[i + 1]) / h[i + 1] - (y[i + 1] - y[i]) / h[i]);
        }
        for (size_t i = 1; i < diag.size(); ++i) {
            const double ratio = h[i] / diag[i - 1];
            diag[i] -= ratio * h[i];
            rhs[i] -= ratio * rhs[i - 1];
        }
        for (size_t i = diag.size(); i-- > 0;) {
            second[i + 1] = (rhs[i] - h[i + 1] * second[i + 2]) / diag[i];
        }
    }
    std::array<double, kToneSamples> result{};
    size_t interval = 0;
    for (size_t step = 0; step < kToneSamples; ++step) {
        const double pos = static_cast<double>(step) / 4096.0;
        double val = 0.0;
        if (pos <= x.front()) {
            val = y.front();
        } else if (pos >= x.back()) {
            val = y.back();
        } else {
            while (interval < count - 2 && pos > x[interval + 1]) ++interval;
            const double w = h[interval];
            const double a = (x[interval + 1] - pos) / w;
            const double b = (pos - x[interval]) / w;
            val = a * y[interval] + b * y[interval + 1] +
                  ((a * a * a - a) * second[interval] + (b * b * b - b) * second[interval + 1]) * (w * w) / 6.0;
        }
        if (!std::isfinite(val)) failParse(CameraInputProfileError::InvalidToneCurve);
        result[step] = std::clamp(val, 0.0, 1.0);
    }
    return result;
}

bool isValidAsciiModel(const std::string& model) noexcept {
    if (model.empty() || model.size() > 63) return false;
    if (model.find_first_not_of(' ') == std::string::npos) return false;
    return std::all_of(model.begin(), model.end(), [](unsigned char c) {
        return c >= 0x20 && c <= 0x7e;
    });
}

bool isProfileTag(uint16_t key) noexcept {
    switch (key) {
        case kDngTagUniqueCameraModel:
        case kDngTagColorMatrix1: case kDngTagColorMatrix2:
        case kDngTagCalibrationIlluminant1: case kDngTagCalibrationIlluminant2:
        case kDngTagProfileName:
        case kDngTagProfileHueSatMapDims: case kDngTagProfileHueSatMapData1:
        case kDngTagProfileHueSatMapData2: case kDngTagProfileToneCurve:
        case kDngTagForwardMatrix1: case kDngTagForwardMatrix2:
        case kDngTagProfileLookTableDims: case kDngTagProfileLookTableData:
        case kDngTagProfileHueSatMapEncoding: case kDngTagProfileLookTableEncoding:
        case kDngTagBaselineExposureOffset: case kDngTagDefaultBlackRender:
        case kDngTagProfileGainTableMap: case kDngTagColorMatrix3:
        case kDngTagCalibrationIlluminant3: case kDngTagCameraCalibration3:
        case kDngTagReductionMatrix3: case kDngTagIlluminantData1:
        case kDngTagIlluminantData2: case kDngTagForwardMatrix3:
        case kDngTagProfileHueSatMapData3: case kDngTagProfileDynamicRange:
        case kDngTagProfileGroupName: case kDngTagProfileGainTableMap2:
            return true;
        default:
            return false;
    }
}

void validateCalibrationSlot(const InputProfileCalibration& cal) {
    if (cal.temperatureK <= 0.0) {
        failParse(CameraInputProfileError::UnsupportedIlluminant);
    }
    if (!finiteMatrix(cal.colorMatrix) || !fullRank(cal.colorMatrix)) {
        failParse(CameraInputProfileError::InvalidCalibration);
    }
    const Vector refWhite = xyToXyz(temperatureWhitePoint(cal.temperatureK, 0.0));
    const Vector camWhite = multiply(cal.colorMatrix, refWhite);
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(camWhite[i]) || camWhite[i] <= 0.0) {
            failParse(CameraInputProfileError::InvalidCalibration);
        }
    }
    if (cal.hasForwardMatrix) {
        if (!finiteMatrix(cal.forwardMatrix) || !fullRank(cal.forwardMatrix)) {
            failParse(CameraInputProfileError::InvalidCalibration);
        }
        const Vector fwWhite = multiply(cal.forwardMatrix, Vector{1.0, 1.0, 1.0});
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(fwWhite[i]) || std::abs(fwWhite[i] - kD50XYZ[i]) > 0.01) {
                failParse(CameraInputProfileError::InvalidCalibration);
            }
        }
    }
}

CameraInputProfile parseProfileFromIfd(
    const IfdTagView& view,
    std::string_view fallbackCameraModel,
    bool strictContainer,
    const void* rawHashData,
    size_t rawHashSize) {
    for (uint16_t tripleTag : {kDngTagColorMatrix3, kDngTagCalibrationIlluminant3,
             kDngTagCameraCalibration3, kDngTagForwardMatrix3}) {
        if (view.tags.find(tripleTag) != view.tags.end()) {
            failParse(CameraInputProfileError::TripleIlluminant);
        }
    }
    for (uint16_t customIllumTag : {kDngTagReductionMatrix3, kDngTagIlluminantData1, kDngTagIlluminantData2}) {
        if (view.tags.find(customIllumTag) != view.tags.end()) {
            failParse(CameraInputProfileError::UnsupportedIlluminant);
        }
    }
    for (uint16_t unsupportedTag : {kDngTagProfileGainTableMap, kDngTagProfileHueSatMapData3,
             kDngTagProfileDynamicRange, kDngTagProfileGroupName, kDngTagProfileGainTableMap2}) {
        if (view.tags.find(unsupportedTag) != view.tags.end()) {
            failParse(CameraInputProfileError::UnsupportedStages);
        }
    }

    CameraInputProfile profile{};
    profile.uniqueCameraModel = view.asciiText(kDngTagUniqueCameraModel);
    if (profile.uniqueCameraModel.empty() && !fallbackCameraModel.empty()) {
        profile.uniqueCameraModel.assign(fallbackCameraModel.data(), fallbackCameraModel.size());
    }
    if (!isValidAsciiModel(profile.uniqueCameraModel)) {
        failParse(CameraInputProfileError::InvalidCalibration);
    }
    profile.profileName = view.asciiText(kDngTagProfileName);

    if (view.tags.find(kDngTagBaselineExposureOffset) != view.tags.end()) {
        const double offset = view.scalar(kDngTagBaselineExposureOffset, tiff::FieldType::kSRational, 0.0);
        if (!std::isfinite(offset) || std::abs(offset) > 16.0) {
            failParse(CameraInputProfileError::InvalidCalibration);
        }
        profile.baselineExposureOffset = offset;
    }
    if (view.tags.find(kDngTagDefaultBlackRender) != view.tags.end()) {
        const double bdr = view.scalar(kDngTagDefaultBlackRender, tiff::FieldType::kLong, 1.0);
        if (bdr < 0.0 || bdr > 10.0) failParse(CameraInputProfileError::Malformed);
        profile.defaultBlackRender = static_cast<uint32_t>(bdr);
    }

    if (view.tags.find(kDngTagCalibrationIlluminant1) == view.tags.end() ||
        view.tags.find(kDngTagColorMatrix1) == view.tags.end()) {
        failParse(CameraInputProfileError::InvalidCalibration);
    }
    InputProfileCalibration cal1{};
    cal1.illuminant = static_cast<uint16_t>(
        view.scalar(kDngTagCalibrationIlluminant1, tiff::FieldType::kShort, 0.0));
    cal1.temperatureK = dngIlluminantTemperature(cal1.illuminant);
    cal1.colorMatrix = view.readMatrix(kDngTagColorMatrix1);
    if (view.tags.find(kDngTagForwardMatrix1) != view.tags.end()) {
        cal1.hasForwardMatrix = true;
        cal1.forwardMatrix = view.readMatrix(kDngTagForwardMatrix1);
    }
    cal1.hueSatMap = view.readTable(
        kDngTagProfileHueSatMapDims, kDngTagProfileHueSatMapData1, kDngTagProfileHueSatMapEncoding);
    validateCalibrationSlot(cal1);
    profile.calibrations.push_back(std::move(cal1));

    const bool hasIllum2 = view.tags.find(kDngTagCalibrationIlluminant2) != view.tags.end();
    const bool hasCm2 = view.tags.find(kDngTagColorMatrix2) != view.tags.end();
    const bool hasFm2 = view.tags.find(kDngTagForwardMatrix2) != view.tags.end();
    const bool hasHsm2 = view.tags.find(kDngTagProfileHueSatMapData2) != view.tags.end();
    if (hasIllum2 || hasCm2 || hasFm2 || hasHsm2) {
        if (!hasIllum2 || !hasCm2) {
            failParse(CameraInputProfileError::InvalidCalibration);
        }
        InputProfileCalibration cal2{};
        cal2.illuminant = static_cast<uint16_t>(
            view.scalar(kDngTagCalibrationIlluminant2, tiff::FieldType::kShort, 0.0));
        cal2.temperatureK = dngIlluminantTemperature(cal2.illuminant);
        cal2.colorMatrix = view.readMatrix(kDngTagColorMatrix2);
        if (hasFm2) {
            cal2.hasForwardMatrix = true;
            cal2.forwardMatrix = view.readMatrix(kDngTagForwardMatrix2);
        }
        if (profile.calibrations[0].hasForwardMatrix != cal2.hasForwardMatrix) {
            failParse(CameraInputProfileError::InvalidCalibration);
        }
        cal2.hueSatMap = view.readTable(
            kDngTagProfileHueSatMapDims, kDngTagProfileHueSatMapData2, kDngTagProfileHueSatMapEncoding);
        if (!profile.calibrations[0].hueSatMap.entries.empty() && !cal2.hueSatMap.entries.empty()) {
            const auto& h1 = profile.calibrations[0].hueSatMap;
            const auto& h2 = cal2.hueSatMap;
            if (h1.hues != h2.hues || h1.saturations != h2.saturations ||
                h1.values != h2.values || h1.encoding != h2.encoding) {
                failParse(CameraInputProfileError::InvalidTable);
            }
        }
        validateCalibrationSlot(cal2);
        profile.calibrations.push_back(std::move(cal2));
        if (profile.calibrations[0].temperatureK > profile.calibrations[1].temperatureK) {
            std::swap(profile.calibrations[0], profile.calibrations[1]);
        }
    }

    profile.lookTable = view.readTable(
        kDngTagProfileLookTableDims, kDngTagProfileLookTableData, kDngTagProfileLookTableEncoding);

    const auto toneIt = view.tags.find(kDngTagProfileToneCurve);
    if (toneIt != view.tags.end()) {
        if (toneIt->second.type != tiff::FieldType::kFloat) failParse(CameraInputProfileError::InvalidToneCurve);
        profile.tone = resampleAdobeToneSpline(view.numbers(toneIt->second));
    }

    if (strictContainer && rawHashData && rawHashSize > 0) {
        profile.sha256 = hexToSha256(hash::sha256Bytes(rawHashData, rawHashSize));
    } else {
        std::vector<uint8_t> canonical;
        auto appendBytes = [&](const void* p, size_t n) {
            const auto* b = static_cast<const uint8_t*>(p);
            canonical.insert(canonical.end(), b, b + n);
        };
        const char prefix[] = "RAWLAB_DNG_EMBEDDED_PROFILE_V1";
        appendBytes(prefix, sizeof(prefix) - 1);
        appendBytes(profile.uniqueCameraModel.data(), profile.uniqueCameraModel.size());
        uint8_t sep = 0;
        appendBytes(&sep, 1);
        for (const auto& [tagId, entry] : view.tags) {
            appendBytes(&tagId, sizeof(tagId));
            appendBytes(&entry.type, sizeof(entry.type));
            appendBytes(&entry.count, sizeof(entry.count));
            appendBytes(view.bytes + entry.offset, entry.byteSize);
        }
        profile.sha256 = hexToSha256(hash::sha256Bytes(canonical.data(), canonical.size()));
    }

    return profile;
}

IfdTagView collectDirectoryTags(
    const tiff::Reader& container,
    const uint8_t* bytes,
    size_t size,
    const tiff::Directory& dir,
    bool filterProfileTagsOnly) {
    IfdTagView view{container, bytes, size, {}};
    size_t rationalCount = 0;
    const bool ok = container.entries(dir, [&](const tiff::Entry& entry) {
        if (filterProfileTagsOnly && !isProfileTag(entry.tag)) {
            return true;
        }
        if (view.tags.find(entry.tag) != view.tags.end() ||
            entry.type == 0 || entry.type > tiff::FieldType::kDouble) {
            failParse(CameraInputProfileError::Malformed);
        }
        tiff::Payload payload{};
        if (!container.payload(entry, payload)) {
            failParse(CameraInputProfileError::Malformed);
        }
        if (entry.type == tiff::FieldType::kRational || entry.type == tiff::FieldType::kSRational) {
            if (entry.count > size / 8 - rationalCount) {
                failParse(CameraInputProfileError::TooLarge);
            }
            rationalCount += static_cast<size_t>(entry.count);
            for (uint32_t i = 0; i < entry.count; ++i) {
                uint64_t denom = 0;
                if (!container.integer(payload.offset + static_cast<size_t>(i) * 8 + 4, 4, denom) || denom == 0) {
                    failParse(CameraInputProfileError::Malformed);
                }
            }
        }
        view.tags.emplace(entry.tag, TagEntry{entry.type, entry.count, payload.offset, payload.size});
        return true;
    });
    if (!ok) failParse(CameraInputProfileError::Malformed);
    return view;
}

double miredWeight(const CameraInputProfile& profile, double temperatureK) noexcept {
    if (profile.calibrations.size() < 2) return 1.0;
    const double t1 = profile.calibrations[0].temperatureK;
    const double t2 = profile.calibrations[1].temperatureK;
    if (t1 <= 0.0 || t2 <= 0.0 || t1 == t2) return 1.0;
    if (temperatureK <= t1) return 1.0;
    if (temperatureK >= t2) return 0.0;
    const double invT = 1.0 / temperatureK;
    const double invT1 = 1.0 / t1;
    const double invT2 = 1.0 / t2;
    return std::clamp((invT - invT2) / (invT1 - invT2), 0.0, 1.0);
}

Matrix interpolatedColorMatrix(const CameraInputProfile& profile, double temperatureK) noexcept {
    if (profile.calibrations.size() < 2) return profile.calibrations[0].colorMatrix;
    const double g = miredWeight(profile, temperatureK);
    if (g >= 1.0) return profile.calibrations[0].colorMatrix;
    if (g <= 0.0) return profile.calibrations[1].colorMatrix;
    Matrix m{};
    for (size_t i = 0; i < 9; ++i) {
        m[i] = g * profile.calibrations[0].colorMatrix[i] +
               (1.0 - g) * profile.calibrations[1].colorMatrix[i];
    }
    return m;
}

bool neutralToWhiteXY(
    const CameraInputProfile& profile,
    const std::array<double, 3>& cameraNeutral,
    WhitePoint& outWhiteXY) noexcept {
    if (profile.calibrations.empty()) return false;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(cameraNeutral[i]) || cameraNeutral[i] <= 0.0) return false;
    }
    WhitePoint last = kD50XY;
    constexpr int kMaxPasses = 30;
    for (int pass = 0; pass < kMaxPasses; ++pass) {
        const auto td = whitePointTemperature(last);
        const Matrix cm = interpolatedColorMatrix(profile, td.temperature);
        Matrix invCm{};
        if (!inverse(cm, invCm)) return false;
        const Vector xyz = multiply(invCm, cameraNeutral);
        const double sum = xyz[0] + xyz[1] + xyz[2];
        if (!std::isfinite(sum) || sum <= 0.0) return false;
        WhitePoint next{xyz[0] / sum, xyz[1] / sum};
        if (std::abs(next.x - last.x) + std::abs(next.y - last.y) < 1e-7) {
            outWhiteXY = next;
            return true;
        }
        if (pass == kMaxPasses - 1) {
            next.x = 0.5 * (last.x + next.x);
            next.y = 0.5 * (last.y + next.y);
            outWhiteXY = next;
            return true;
        }
        last = next;
    }
    outWhiteXY = last;
    return true;
}

}

double dngIlluminantTemperature(uint16_t illuminant) noexcept {
    using namespace tiff::ExifLightSource;
    switch (illuminant) {
        case kLightSourceStandardLightA:
        case kLightSourceTungsten:
            return 2850.0;
        case kLightSourceIsoStudioTungsten:
            return 3200.0;
        case kLightSourceD50:
            return 5000.0;
        case kLightSourceD55:
        case kLightSourceDaylight:
        case kLightSourceFineWeather:
        case kLightSourceFlash:
        case kLightSourceStandardLightB:
            return 5500.0;
        case kLightSourceD65:
        case kLightSourceStandardLightC:
        case kLightSourceCloudyWeather:
            return 6500.0;
        case kLightSourceD75:
        case kLightSourceShade:
            return 7500.0;
        case kLightSourceDaylightFluorescent:
            return (5700.0 + 7100.0) * 0.5;
        case kLightSourceDayWhiteFluorescent:
            return (4600.0 + 5500.0) * 0.5;
        case kLightSourceCoolWhiteFluorescent:
        case kLightSourceFluorescent:
            return (3800.0 + 4500.0) * 0.5;
        case kLightSourceWhiteFluorescent:
            return (3250.0 + 3800.0) * 0.5;
        case kLightSourceWarmWhiteFluorescent:
            return (2600.0 + 3250.0) * 0.5;
        default:
            return 0.0;
    }
}

std::optional<CameraInputProfile> parseCameraInputProfile(
    const void* data,
    std::size_t size,
    CameraInputProfileError& error) {
    error = CameraInputProfileError::None;
    if (!data || size < 8) {
        error = CameraInputProfileError::Malformed;
        return std::nullopt;
    }
    if (size > maxDcpSourceBytes) {
        error = CameraInputProfileError::TooLarge;
        return std::nullopt;
    }
    try {
        tiff::Reader container(data, size);
        uint32_t firstOffset = 0;
        tiff::Directory dir{};
        if (!container.header(firstOffset, 0x4352) || container.magic() != 0x4352 ||
            firstOffset < 8 || !container.directory(firstOffset, dir) || dir.next != 0) {
            failParse(CameraInputProfileError::Malformed);
        }
        const auto* bytes = static_cast<const uint8_t*>(data);
        const IfdTagView view = collectDirectoryTags(container, bytes, size, dir, false);
        return parseProfileFromIfd(view, {}, true, data, size);
    } catch (const ParseFailure& e) {
        error = e.reason;
        return std::nullopt;
    } catch (...) {
        error = CameraInputProfileError::Malformed;
        return std::nullopt;
    }
}

std::vector<CameraInputProfile> readDngEmbeddedProfiles(const void* data, std::size_t size) {
    std::vector<CameraInputProfile> result;
    if (!data || size < 8 || size > maxDcpSourceBytes) {
        return result;
    }
    try {
        tiff::Reader container(data, size);
        uint64_t firstOffset = 0;
        if (!container.header(firstOffset, true, 42) ||
            (container.magic() != 42 && container.magic() != 43)) {
            return result;
        }
        tiff::Traversal traversal(64, 4);
        tiff::Directory ifd0{};
        if (!traversal.open(container, firstOffset, 0, ifd0)) {
            return result;
        }
        const auto* bytes = static_cast<const uint8_t*>(data);

        bool isDng = false;
        std::vector<uint64_t> extraProfileOffsets;
        const bool scanned = container.entries(ifd0, [&](const tiff::Entry& entry) {
            if (entry.tag == tiff::DngTag::kDngTagDngVersion &&
                entry.type == tiff::FieldType::kByte && entry.count == 4) {
                isDng = true;
            } else if (entry.tag == tiff::DngTag::kDngTagExtraCameraProfiles &&
                       (entry.type == tiff::FieldType::kLong || entry.type == tiff::FieldType::kLong8) &&
                       entry.count > 0 && entry.count <= 64) {
                tiff::Payload payload{};
                if (container.payload(entry, payload)) {
                    const size_t w = entry.type == tiff::FieldType::kLong8 ? 8 : 4;
                    for (uint32_t i = 0; i < entry.count; ++i) {
                        uint64_t off = 0;
                        if (container.integer(payload.offset + static_cast<size_t>(i) * w, w, off)) {
                            extraProfileOffsets.push_back(off);
                        }
                    }
                }
            }
            return true;
        });
        if (!scanned || !isDng) {
            return result;
        }

        std::string defaultModel;
        try {
            const IfdTagView ifd0View = collectDirectoryTags(container, bytes, size, ifd0, true);
            defaultModel = ifd0View.asciiText(tiff::DngTag::kDngTagUniqueCameraModel);
            auto primary = parseProfileFromIfd(ifd0View, defaultModel, false, nullptr, 0);
            result.push_back(std::move(primary));
        } catch (const ParseFailure&) {
        }

        for (uint64_t offset : extraProfileOffsets) {
            tiff::Directory extraDir{};
            if (!traversal.open(container, offset, 1, extraDir)) {
                continue;
            }
            try {
                const IfdTagView extraView = collectDirectoryTags(container, bytes, size, extraDir, true);
                auto extra = parseProfileFromIfd(extraView, defaultModel, false, nullptr, 0);
                result.push_back(std::move(extra));
            } catch (const ParseFailure&) {
            }
        }
    } catch (...) {
        return result;
    }
    return result;
}

bool solveInputProfileTemperatureTint(
    const CameraInputProfile& profile,
    const std::array<double, 3>& cameraNeutral,
    double& outTemperature,
    double& outTint) {
    WhitePoint wp{};
    if (!neutralToWhiteXY(profile, cameraNeutral, wp)) return false;
    const auto td = whitePointTemperature(wp);
    if (!std::isfinite(td.temperature) || !std::isfinite(td.tint)) return false;
    outTemperature = td.temperature;
    outTint = td.tint;
    return true;
}

bool computeInputProfileWhiteBalance(
    const CameraInputProfile& profile,
    double temperature,
    double tint,
    float multipliers[4]) {
    if (profile.calibrations.empty() || !multipliers) return false;
    if (!std::isfinite(temperature) || !std::isfinite(tint) ||
        temperature < 2000.0 || temperature > 50000.0 || std::abs(tint) > 150.0) {
        return false;
    }
    const WhitePoint wp = temperatureWhitePoint(temperature, tint);
    const Vector xyz = xyToXyz(wp);
    const Matrix cm = interpolatedColorMatrix(profile, temperature);
    double rawMul[3]{};
    for (int c = 0; c < 3; ++c) {
        const double resp = cm[c * 3 + 0] * xyz[0] + cm[c * 3 + 1] * xyz[1] + cm[c * 3 + 2] * xyz[2];
        if (!std::isfinite(resp)) return false;
        rawMul[c] = 1.0 / std::max(resp, 1e-4);
    }
    const double green = rawMul[1];
    if (!std::isfinite(green) || green <= 0.0) return false;
    for (int c = 0; c < 3; ++c) {
        multipliers[c] = static_cast<float>(rawMul[c] / green);
    }
    multipliers[3] = 1.0f;
    return true;
}

std::optional<ResolvedInputTransform> resolveInputTransform(
    const CameraInputProfile& profile,
    const std::array<double, 3>& cameraNeutral,
    const InputProfileOptions& options) {
    if (profile.calibrations.empty()) return std::nullopt;
    WhitePoint whiteXY{};
    if (!neutralToWhiteXY(profile, cameraNeutral, whiteXY)) return std::nullopt;
    const auto td = whitePointTemperature(whiteXY);
    if (!std::isfinite(td.temperature) || !std::isfinite(td.tint)) return std::nullopt;

    const double g = miredWeight(profile, td.temperature);
    const Matrix cm = interpolatedColorMatrix(profile, td.temperature);
    if (!finiteMatrix(cm) || !fullRank(cm)) return std::nullopt;

    Matrix camBalToXyzD50{};
    bool usedForwardMatrix = false;
    if (profile.calibrations[0].hasForwardMatrix) {
        Matrix fm{};
        if (profile.calibrations.size() < 2 || g >= 1.0) {
            fm = profile.calibrations[0].forwardMatrix;
        } else if (g <= 0.0) {
            fm = profile.calibrations[1].forwardMatrix;
        } else {
            for (size_t i = 0; i < 9; ++i) {
                fm[i] = g * profile.calibrations[0].forwardMatrix[i] +
                        (1.0 - g) * profile.calibrations[1].forwardMatrix[i];
            }
        }
        const Vector fmWhite = multiply(fm, Vector{1.0, 1.0, 1.0});
        Vector norm{};
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(fmWhite[i]) || fmWhite[i] <= 0.0) return std::nullopt;
            norm[i] = kD50XYZ[i] / fmWhite[i];
        }
        camBalToXyzD50 = multiply(diagonal(norm), fm);
        usedForwardMatrix = true;
    } else {
        Matrix invCm{};
        if (!inverse(cm, invCm)) return std::nullopt;
        const Vector xyzWhite = xyToXyz(whiteXY);
        const Vector camWhite = multiply(cm, xyzWhite);
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(camWhite[i]) || camWhite[i] <= 0.0) return std::nullopt;
        }
        const Matrix adapt = mapWhiteMatrix(whiteXY, kD50XY);
        camBalToXyzD50 = multiply(multiply(adapt, invCm), diagonal(camWhite));
        usedForwardMatrix = false;
    }

    const Matrix xyzD50ToProPhoto = xyzD50ToProPhotoMatrix();
    const Matrix camBalToProPhoto = multiply(xyzD50ToProPhoto, camBalToXyzD50);
    const Matrix proPhotoToSrgb = proPhotoToLinearSrgbMatrix();
    const Matrix camBalToSrgb = multiply(proPhotoToSrgb, camBalToProPhoto);

    for (double v : camBalToSrgb) {
        if (!std::isfinite(v) || std::abs(v) > 16.0) {
            return std::nullopt;
        }
    }

    ResolvedInputTransform resolved{};
    resolved.temperatureK = td.temperature;
    resolved.tint = td.tint;
    resolved.whiteX = whiteXY.x;
    resolved.whiteY = whiteXY.y;
    resolved.weight1 = g;
    resolved.usedForwardMatrix = usedForwardMatrix;
    resolved.colorMatrix = cm;
    resolved.cameraBalancedToXyzD50 = camBalToXyzD50;
    resolved.cameraBalancedToProPhoto = camBalToProPhoto;
    resolved.proPhotoToLinearSrgb = proPhotoToSrgb;
    resolved.cameraBalancedToLinearSrgb = camBalToSrgb;

    if (options.hueSatMap) {
        const auto& h1 = profile.calibrations[0].hueSatMap;
        const bool hasH1 = !h1.entries.empty();
        const bool hasH2 = profile.calibrations.size() >= 2 && !profile.calibrations[1].hueSatMap.entries.empty();
        if (hasH1 && hasH2) {
            const auto& h2 = profile.calibrations[1].hueSatMap;
            resolved.hueSatMap.hues = h1.hues;
            resolved.hueSatMap.saturations = h1.saturations;
            resolved.hueSatMap.values = h1.values;
            resolved.hueSatMap.encoding = h1.encoding;
            resolved.hueSatMap.entries.resize(h1.entries.size());
            const float w1 = static_cast<float>(g);
            const float w2 = static_cast<float>(1.0 - g);
            for (size_t i = 0; i < h1.entries.size(); ++i) {
                resolved.hueSatMap.entries[i] = RGB(
                    w1 * h1.entries[i].r + w2 * h2.entries[i].r,
                    w1 * h1.entries[i].g + w2 * h2.entries[i].g,
                    w1 * h1.entries[i].b + w2 * h2.entries[i].b);
            }
        } else if (hasH1) {
            resolved.hueSatMap = h1;
        } else if (hasH2) {
            resolved.hueSatMap = profile.calibrations[1].hueSatMap;
        }
    }

    if (options.lookTable && !profile.lookTable.entries.empty()) {
        resolved.lookTable = profile.lookTable;
    }

    if (options.toneCurve && profile.tone.has_value()) {
        resolved.applyToneCurve = true;
        resolved.tone = *profile.tone;
        const double dy = resolved.tone[4096] - resolved.tone[4092];
        resolved.toneSlopeAtOne = std::max(0.0, dy / (4.0 / 4096.0));
    }

    return resolved;
}

RGB ResolvedInputTransform::applyPixel(const RGB& balancedCameraRgb, uint64_t* outOfProPhotoCount) const noexcept {
    const Vector camVec{
        static_cast<double>(balancedCameraRgb.r),
        static_cast<double>(balancedCameraRgb.g),
        static_cast<double>(balancedCameraRgb.b)};
    if (!hasNonLinearStages()) {
        const Vector out = multiply(cameraBalancedToLinearSrgb, camVec);
        return RGB(static_cast<float>(out[0]), static_cast<float>(out[1]), static_cast<float>(out[2]));
    }
    Vector pp = multiply(cameraBalancedToProPhoto, camVec);
    bool pixelOutOfProPhoto = false;
    if (!hueSatMap.entries.empty()) {
        pp = applyUnboundedHsvTable(pp, hueSatMap, &pixelOutOfProPhoto);
    }
    if (!lookTable.entries.empty()) {
        pp = applyUnboundedHsvTable(pp, lookTable, &pixelOutOfProPhoto);
    }
    if (pixelOutOfProPhoto && outOfProPhotoCount) {
        ++(*outOfProPhotoCount);
    }
    if (applyToneCurve) {
        pp = applyOverrangeToneCurve(pp, tone, toneSlopeAtOne);
    }
    const Vector linSrgb = multiply(proPhotoToLinearSrgb, pp);
    return RGB(static_cast<float>(linSrgb[0]), static_cast<float>(linSrgb[1]), static_cast<float>(linSrgb[2]));
}

bool cameraProfileMatchesModel(std::string_view rawCameraModel, std::string_view profileUniqueCameraModel) noexcept {
    if (rawCameraModel.size() != profileUniqueCameraModel.size() || rawCameraModel.empty()) {
        return false;
    }
    auto lower = [](unsigned char c) -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : static_cast<char>(c);
    };
    for (size_t i = 0; i < rawCameraModel.size(); ++i) {
        if (lower(static_cast<unsigned char>(rawCameraModel[i])) !=
            lower(static_cast<unsigned char>(profileUniqueCameraModel[i]))) {
            return false;
        }
    }
    return true;
}

}
