#pragma once

#include "domain/color/photo_gamut.h"
#include "domain/geometry/photo_geometry.h"
#include "sony2fuji/common.h"
#include "sony2fuji/processing_version.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace sony2fuji {

struct TextureV5Constants {
    static constexpr float kGray = 0.1845f;
    static constexpr float kK = (1.0f - kGray) / kGray;
    static constexpr float kC = 0.3502847952f;          // (1 - G) * sqrt(G)
    static constexpr float kT = 64.0f / (64.0f + kC);   // neutralDisplayLinear(16.0)
    static constexpr float kOneMinusT = kC / (64.0f + kC);
    static constexpr float kInvT = (64.0f + kC) / 64.0f;
    static constexpr float kWhite = 16.0f;
    static constexpr float kOffsetD = 1.0f / 512.0f;    // 2^-9 = 0.001953125
    static constexpr float kEpsL = 0.3f;
    static constexpr float kEpsC = 4.0f;
    static constexpr float kLumaR = 0.288f;
    static constexpr float kLumaG = 0.712f;
    static constexpr float kBaseRadiusPx = 12.0f;
    // Exhaustive max of (2*q + 3)*s across all R in [0.5, 12.0] with s = max(1, round(R/3)), q = max(1, round(R/s))
    // is 36 (at R in [10.5, 12.0]: s = 4, q = 3 -> haloPx = 32, haloPx + s = 36).
    static constexpr int kMaxHaloPx = 36;
    static constexpr float kPosA = 1.273f;
    static constexpr float kPosB = -0.501f;
    static constexpr float kNegA = 1.026f;
    static constexpr float kNegB = -0.356f;
};

inline float textureV5Gain(float amount) noexcept {
    if (!std::isfinite(amount) || amount == 0.0f) return 0.0f;
    const float v = std::clamp(amount, -1.0f, 1.0f);
    const float t = std::abs(v);
    return v > 0.0f
        ? (TextureV5Constants::kPosA * t + TextureV5Constants::kPosB * t * t)
        : -(TextureV5Constants::kNegA * t + TextureV5Constants::kNegB * t * t);
}

struct TextureV5GridParams {
    bool active = false;
    float R = 0.0f;
    int s = 1;
    int q = 1;
    int haloPx() const noexcept { return active ? ((2 * q + 2) * s) : 0; }
};

inline TextureV5GridParams resolveTextureV5GridParams(
    int workFullW, int workFullH, int origW, int origH
) noexcept {
    TextureV5GridParams p{};
    const int ww = std::max(1, workFullW);
    const int wh = std::max(1, workFullH);
    const int ow = origW > 0 ? origW : ww;
    const int oh = origH > 0 ? origH : wh;
    const double scale = std::hypot(double(ww), double(wh)) /
                         std::max(1.0, std::hypot(double(ow), double(oh)));
    const float R = static_cast<float>(double(TextureV5Constants::kBaseRadiusPx) * scale);
    if (!(R >= 0.5f)) return p;
    const int s = std::max(1, static_cast<int>(std::lround(R / 3.0f)));
    const int q = std::max(1, static_cast<int>(std::lround(R / float(s))));
    p.active = true;
    p.R = R;
    p.s = s;
    p.q = q;
    return p;
}

inline TextureV5GridParams resolveTextureV5GridParamsForImage(
    int imgW, int imgH, int origW, int origH, const SubRectMap& roiMap = {}
) noexcept {
    if (roiMap.active()) {
        const int workFullW = std::max(1, static_cast<int>(std::lround(
            double(roiMap.fullWidth) * double(imgW) / std::max(1.0, roiMap.sourceSpanX))));
        const int workFullH = std::max(1, static_cast<int>(std::lround(
            double(roiMap.fullHeight) * double(imgH) / std::max(1.0, roiMap.sourceSpanY))));
        return resolveTextureV5GridParams(workFullW, workFullH, roiMap.fullWidth, roiMap.fullHeight);
    }
    return resolveTextureV5GridParams(imgW, imgH, origW, origH);
}

inline std::pair<int, int> resolveTextureV5OriginPx(
    int imgW, int imgH, const SubRectMap& roiMap
) noexcept {
    if (!roiMap.active()) return {0, 0};
    const int ox = static_cast<int>(std::lround(
        roiMap.sourceX0 * double(imgW) / std::max(1.0, roiMap.sourceSpanX)));
    const int oy = static_cast<int>(std::lround(
        roiMap.sourceY0 * double(imgH) / std::max(1.0, roiMap.sourceSpanY)));
    return {ox, oy};
}

// Coarse 1/s guided detail field: 5 interleaved floats [AL, BL, AC, B1, B2] per cell (20 B/cell).
struct TextureV5Field {
    int gridW = 0;
    int gridH = 0;
    int s = 1;
    int q = 1;
    int gx0 = 0;
    int gy0 = 0;
    int originX = 0;
    int originY = 0;
    TargetGamut targetGamut = TargetGamut::sRGB;
    uint64_t sourceKey = 0;
    uint64_t builds = 0;
    std::vector<float> ab;
    bool empty() const noexcept { return gridW <= 0 || gridH <= 0 || ab.empty(); }
};

uint64_t textureV5Fingerprint(
    const RGB* pixels, int width, int height,
    const TextureV5GridParams& grid, int originX, int originY,
    TargetGamut targetGamut
) noexcept;

void buildTextureV5Field(
    const RGB* pixels, int width, int height,
    const TextureV5GridParams& grid, int originX, int originY,
    TargetGamut targetGamut,
    TextureV5Field& outField
);

const TextureV5Field& resolveTextureV5Field(
    const ImageData& image,
    TextureV5Field* cache,
    int origWidth, int origHeight,
    const SubRectMap& roiMap,
    TargetGamut targetGamut,
    TextureV5Field& scratch
);

RGB applyTextureV5Pixel(
    const RGB& encodedPixel,
    float aL, float bL, float aC, float b1, float b2,
    float gain,
    TargetGamut targetGamut
) noexcept;

void applyTextureV5WithField(
    ImageData& image,
    float amount,
    const TextureV5Field& field
);

// Banded streaming apply when cache == nullptr (zero extra full-size intermediate; ~4 MB scratch on 61MP).
void applyTextureV5(
    ImageData& image,
    float amount,
    int origWidth = 0,
    int origHeight = 0,
    const SubRectMap& roiMap = {},
    TargetGamut targetGamut = TargetGamut::sRGB,
    TextureV5Field* cache = nullptr
);

} // namespace sony2fuji
