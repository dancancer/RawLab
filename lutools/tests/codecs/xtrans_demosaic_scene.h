#pragma once

// 富士 X-Trans 6x6 合成 DNG 场景与沿线锯齿度量辅助。
// 公开论文依据：Dubois (IEEE SPL 2005)、Leung-Jeon-Dubois (IEEE TIP 2011)、Keys (IEEE ASSP 1981)。

#include "dng_gain_scene.h"
#include "codecs/raw/xtrans/xtrans_demosaic.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/raw_processor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace rawlab::test::xtrans_scene {

namespace q = rawlab::quality;

inline void fillCanonicalPattern(uint8_t out[6][6], int shiftY = 0, int shiftX = 0) noexcept {
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 6; ++c) {
            out[r][c] = sony2fuji::xtrans::kCanonicalXTransPattern[size_t((r + shiftY) % 6)][size_t((c + shiftX) % 6)];
        }
    }
}

inline q::detail::TiffTag rationalTag(uint16_t id, uint32_t num, uint32_t den) {
    q::detail::TiffTag t{id, 5, 1, {}};
    q::detail::put32(t.data, num);
    q::detail::put32(t.data, den);
    return t;
}

inline std::vector<q::detail::TiffTag> testLensTags() {
    return {
        q::detail::ascii(271, "RawLab"),
        q::detail::ascii(272, "Test Camera"),
        rationalTag(33437, 28, 10),
        rationalTag(37386, 24, 1),
        q::detail::ascii(42035, "RawLab"),
        q::detail::ascii(42036, "Test 24mm f/2.8"),
    };
}

// 写出带 6x6 CFARepeatPatternDim / CFAPattern 与非零黑电平的 16-bit 合成 X-Trans DNG。
inline void writeXTransDng(
    const std::string& path,
    int width,
    int height,
    const uint8_t pattern[6][6],
    const std::function<double(int channel, int row, int col)>& balancedSignal,
    bool withLensTags = false,
    uint16_t blackLevel = 1024
) {
    std::vector<uint16_t> samples(size_t(width) * size_t(height));
    const double span = double(65535u - blackLevel);
    for (int y = 0; y < height; ++y) {
        const int py = y % 6;
        for (int x = 0; x < width; ++x) {
            const int ch = std::clamp(int(pattern[py][x % 6]), 0, 2);
            const double rawNorm = std::clamp(balancedSignal(ch, y, x) * q::kAsShotNeutral[size_t(ch)], 0.0, 1.0);
            const long code = std::lround(double(blackLevel) + rawNorm * span);
            samples[size_t(y) * size_t(width) + size_t(x)] = uint16_t(std::clamp<long>(code, 0L, 65535L));
        }
    }

    std::vector<uint8_t> flatPattern;
    flatPattern.reserve(36);
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 6; ++c) flatPattern.push_back(pattern[r][c]);
    }

    std::vector<q::detail::TiffTag> tags{
        q::detail::shorts(33421, {6, 6}),
        {33422, 1, 36, flatPattern},
        q::detail::perSample(50714, blackLevel, 1),
        q::detail::perSample(50717, 65535, 1),
    };
    if (withLensTags) {
        for (auto& lt : testLensTags()) tags.push_back(std::move(lt));
    }
    q::detail::writeDng(std::filesystem::u8path(path), width, height, 1, 32803, samples, tags);
}

// 写出带 6x6 非全同黑位网格 (Tag 50713={6,6}, Tag 50714=36 shorts) 的合成 X-Trans DNG（cfaMetadataReady_ 为 false）。
inline void writeNonUniformCblackXTransDng(const std::string& path, int width = 600, int height = 540);

inline constexpr float kTrueRedA1 = 0.90f;
inline constexpr float kTrueRedA3 = 0.20f;
inline constexpr float kTrueBlueA1 = -0.45f;
inline constexpr float kTrueBlueA3 = -0.10f;

// 连续解析场景：七个直至四角的径向环（覆盖至 rho ≈ 0.86）提供全向色差盲估特征，右侧三条细陡亮斜线检验串珠锯齿。
inline float evalSlantedRingChannel(float x, float y, int width, int height, int ch) noexcept {
    const float cx = 0.5f * float(width - 1);
    const float cy = 0.5f * float(height - 1);
    const float r = std::hypot(x - cx, y - cy);
    float base = 0.14f;
    const float maxR = std::hypot(cx, cy) * 0.90f;
    for (int ri = 1; ri <= 7; ++ri) {
        const float r0 = maxR * (float(ri) / 7.3f);
        const float d = std::abs(r - r0);
        if (d < 5.0f) base += 0.34f * std::exp(-(d * d) / (2.0f * 1.15f * 1.15f));
    }
    const float a0 = float(width) - 132.0f;
    const float lineAnchors[3] = {a0, a0 + 36.0f, a0 + 72.0f};
    if (y >= 24.0f && y <= float(height - 24)) {
        for (float a : lineAnchors) {
            const float u = x - (a - 0.115f * (y - 24.0f));
            if (std::abs(u) < 4.5f) base += 0.52f * std::exp(-(u * u) / (2.0f * 0.72f * 0.72f));
        }
    }
    const float scale = (ch == 0) ? 1.03f : (ch == 1 ? 1.00f : 0.96f);
    return std::clamp(base * scale, 0.0f, 0.82f);
}

inline void writeMisalignedSlantedXTransDng(
    const std::string& path,
    int width = 600,
    int height = 540,
    bool withLensTags = true
) {
    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    const float cx = 0.5f * float(width - 1);
    const float cy = 0.5f * float(height - 1);
    const float rMax = std::hypot(cx, cy);
    writeXTransDng(
        path, width, height, pat,
        [&](int ch, int row, int col) -> double {
            // 左上角放一小块接近饱和的亮斑，验证高光保护不造成伪彩扩散。
            if (row >= 12 && row < 20 && col >= 12 && col < 20) return 0.985;
            if (ch == 1) return double(evalSlantedRingChannel(float(col), float(row), width, height, 1));
            const float dx = float(col) - cx;
            const float dy = float(row) - cy;
            const float r = std::hypot(dx, dy);
            const float rho = r / rMax;
            const float dRad = (ch == 0)
                ? (kTrueRedA1 * rho + kTrueRedA3 * rho * rho * rho)
                : (kTrueBlueA1 * rho + kTrueBlueA3 * rho * rho * rho);
            const float sx = (r > 1e-4f) ? (float(col) - dRad * (dx / r)) : float(col);
            const float sy = (r > 1e-4f) ? (float(row) - dRad * (dy / r)) : float(row);
            return double(evalSlantedRingChannel(sx, sy, width, height, ch));
        },
        withLensTags);
}

inline void writeNonUniformCblackXTransDng(const std::string& path, int width, int height) {
    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    uint16_t blackGrid[36]{};
    for (int i = 0; i < 36; ++i) blackGrid[i] = static_cast<uint16_t>(1024 + (i % 3));

    const float cx = 0.5f * float(width - 1);
    const float cy = 0.5f * float(height - 1);
    const float rMax = std::hypot(cx, cy);
    std::vector<uint16_t> samples(size_t(width) * size_t(height));
    for (int y = 0; y < height; ++y) {
        const int py = y % 6;
        for (int x = 0; x < width; ++x) {
            const int px = x % 6;
            const int ch = pat[py][px];
            const uint16_t bl = blackGrid[py * 6 + px];
            const double span = double(65535u - bl);
            double sig = 0.0;
            if (ch == 1) {
                sig = double(evalSlantedRingChannel(float(x), float(y), width, height, 1));
            } else {
                const float dx = float(x) - cx;
                const float dy = float(y) - cy;
                const float r = std::hypot(dx, dy);
                const float rho = r / rMax;
                const float dRad = (ch == 0)
                    ? (kTrueRedA1 * rho + kTrueRedA3 * rho * rho * rho)
                    : (kTrueBlueA1 * rho + kTrueBlueA3 * rho * rho * rho);
                const float sx = (r > 1e-4f) ? (float(x) - dRad * (dx / r)) : float(x);
                const float sy = (r > 1e-4f) ? (float(y) - dRad * (dy / r)) : float(y);
                sig = double(evalSlantedRingChannel(sx, sy, width, height, ch));
            }
            const double rawNorm = std::clamp(sig * q::kAsShotNeutral[size_t(ch)], 0.0, 1.0);
            const long code = std::lround(double(bl) + rawNorm * span);
            samples[size_t(y) * size_t(width) + size_t(x)] = uint16_t(std::clamp<long>(code, 0L, 65535L));
        }
    }

    std::vector<uint8_t> flatPattern;
    flatPattern.reserve(36);
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 6; ++c) flatPattern.push_back(pat[r][c]);
    }
    q::detail::TiffTag blTag{50714, 3, 36, {}};
    for (int i = 0; i < 36; ++i) q::detail::put16(blTag.data, blackGrid[i]);
    std::vector<q::detail::TiffTag> tags{
        q::detail::shorts(33421, {6, 6}),
        {33422, 1, 36, flatPattern},
        q::detail::shorts(50713, {6, 6}),
        std::move(blTag),
        q::detail::perSample(50717, 65535, 1),
    };
    for (auto& lt : testLensTags()) tags.push_back(std::move(lt));
    q::detail::writeDng(std::filesystem::u8path(path), width, height, 1, 32803, samples, tags);
}

inline void writeSmoothBokehXTransDng(const std::string& path, int width = 540, int height = 540, bool withLensTags = true) {
    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    writeXTransDng(
        path, width, height, pat,
        [&](int ch, int row, int col) -> double {
            const double fx = double(col) / double(width);
            const double fy = double(row) / double(height);
            const double smooth = 0.36 + 0.14 * std::sin(3.14159265 * fx) * std::cos(3.14159265 * fy);
            const double tint = (ch == 0) ? 1.04 : (ch == 1 ? 1.00 : 0.95);
            return smooth * tint;
        },
        withLensTags);
}

inline sony2fuji::RAWProcessOptions xtransVersionOptions(int version, bool linear = true) {
    sony2fuji::RAWProcessOptions opts;
    opts.applyBaselineExposure = false;
    opts.outputLinear = linear;
    opts.processingVersion = version;
    opts.bayerDemosaic = sony2fuji::bayerDemosaicFor(static_cast<sony2fuji::ProcessingVersion>(version));
    opts.xTransDemosaic = sony2fuji::xTransDemosaicFor(version);
    return opts;
}

inline double measureSlantedLineRipplePct(const sony2fuji::ImageData& img) {
    const int w = img.width, h = img.height;
    auto sampleLuma = [&](float x, float y) -> double {
        x = std::clamp(x, 0.0f, float(w - 1) - 1e-3f);
        y = std::clamp(y, 0.0f, float(h - 1) - 1e-3f);
        const int x0 = int(x), y0 = int(y);
        const double fx = double(x - float(x0)), fy = double(y - float(y0));
        auto lumaAt = [&](int ix, int iy) -> double {
            const auto& p = img.at(ix, iy);
            return 0.2126 * double(p.r) + 0.7152 * double(p.g) + 0.0722 * double(p.b);
        };
        return lumaAt(x0, y0) * (1.0 - fx) * (1.0 - fy) +
               lumaAt(x0 + 1, y0) * fx * (1.0 - fy) +
               lumaAt(x0, y0 + 1) * (1.0 - fx) * fy +
               lumaAt(x0 + 1, y0 + 1) * fx * fy;
    };
    const float a0 = float(w) - 132.0f;
    const float lineAnchors[3] = {a0, a0 + 36.0f, a0 + 72.0f};
    double sumPct = 0.0;
    for (float a : lineAnchors) {
        std::vector<double> prof;
        for (int y = 36; y <= h - 36; ++y) {
            const float xc = a - 0.115f * float(y - 24);
            double seg = 0.0;
            for (int k = -3; k <= 3; ++k) seg += sampleLuma(xc + 0.5f * float(k), float(y));
            prof.push_back(seg / 7.0);
        }
        double meanV = 0.0, diffSq = 0.0;
        for (double v : prof) meanV += v;
        meanV /= double(std::max<size_t>(1, prof.size()));
        for (size_t i = 1; i < prof.size(); ++i) {
            const double d = prof[i] - prof[i - 1];
            diffSq += d * d;
        }
        sumPct += std::sqrt(diffSq / double(std::max<size_t>(1, prof.size() - 1))) / std::max(1e-9, meanV) * 100.0;
    }
    return sumPct / 3.0;
}

} // namespace rawlab::test::xtrans_scene
