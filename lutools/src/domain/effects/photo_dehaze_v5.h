#pragma once

#include "domain/color/photo_gamut.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/geometry/photo_geometry.h"
#include "sony2fuji/common.h"
#include "sony2fuji/processing_version.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sony2fuji {

// Precomputed per-slider BasicV5 dehaze parameters (single source of constants for CPU + GPU).
struct DehazeV5Params {
    bool active = false;
    bool negative = false;
    float w = 0.0f;
    float p = 1.0f;
};

inline DehazeV5Params dehazeV5Params(float amount) noexcept {
    DehazeV5Params out{};
    if (!std::isfinite(amount) || amount == 0.0f) return out;
    const float s = std::clamp(amount, -1.0f, 1.0f);
    const float a = std::abs(s);
    out.active = true;
    out.negative = s < 0.0f;
    if (out.negative) {
        out.w = 1.509f * a - 0.499f * a * a;
        out.p = 0.864f - 0.501f * a;
    } else {
        out.w = 1.082f * a - 0.211f * a * a;
        out.p = 1.211f - 0.075f * a;
    }
    return out;
}

inline RGB dehazeV5ToEncodedProPhoto(const RGB& encoded, TargetGamut gamut) noexcept {
    const RGB lin(
        decodeSrgbWorkingTrc(encoded.r),
        decodeSrgbWorkingTrc(encoded.g),
        decodeSrgbWorkingTrc(encoded.b));
    const RGB ppLin = applyGamutMat3(lin, targetToProPhotoMatrix(gamut));
    return RGB(
        encodeSrgbWorkingTrc(std::max(0.0f, ppLin.r)),
        encodeSrgbWorkingTrc(std::max(0.0f, ppLin.g)),
        encodeSrgbWorkingTrc(std::max(0.0f, ppLin.b)));
}

inline RGB dehazeV5FromEncodedProPhoto(const RGB& ppEnc, TargetGamut gamut, bool clamp01Output) noexcept {
    const RGB ppLin(
        decodeSrgbWorkingTrc(ppEnc.r),
        decodeSrgbWorkingTrc(ppEnc.g),
        decodeSrgbWorkingTrc(ppEnc.b));
    const RGB linOut = applyGamutMat3(ppLin, proPhotoToTargetMatrix(gamut));
    if (clamp01Output) {
        return RGB(
            encodeSrgbWorkingTrc(std::clamp(linOut.r, 0.0f, 1.0f)),
            encodeSrgbWorkingTrc(std::clamp(linOut.g, 0.0f, 1.0f)),
            encodeSrgbWorkingTrc(std::clamp(linOut.b, 0.0f, 1.0f)));
    }
    return RGB(
        encodeSrgbWorkingTrc(linOut.r),
        encodeSrgbWorkingTrc(linOut.g),
        encodeSrgbWorkingTrc(linOut.b));
}

inline float dehazeV5GuideLuma(const RGB& ppEnc) noexcept {
    return 0.288f * ppEnc.r + 0.712f * ppEnc.g;
}

const DehazeAnalysis& resolveDehazeV5Analysis(
    const RGB* sourcePixels,
    int srcWidth,
    int srcHeight,
    DehazeAnalysis* cache,
    int sourceWidth,
    int sourceHeight,
    TargetGamut targetGamut,
    DehazeAnalysis& scratch
);

void analyzeDehazeV5(
    const RGB* sourcePixels,
    int srcWidth,
    int srcHeight,
    int sourceWidth,
    int sourceHeight,
    TargetGamut targetGamut,
    DehazeAnalysis& result,
    bool skipMaxFilterForTesting = false
);

uint64_t dehazeV5Fingerprint(
    const RGB* sourcePixels,
    int srcWidth,
    int srcHeight,
    int sourceWidth,
    int sourceHeight,
    TargetGamut targetGamut
);

RGB applyDehazeV5Pixel(
    const RGB& encodedPixel,
    float slopeSample,
    float intSample,
    const RGB& airlight,
    const DehazeV5Params& params,
    TargetGamut targetGamut
) noexcept;

void applyDehazeV5RowWithAnalysis(
    RGB* row,
    int count,
    int xOffset,
    int y,
    int imgWidth,
    int imgHeight,
    float amount,
    const DehazeAnalysis& state,
    const SubRectMap& roiMap = {}
) noexcept;

} // namespace sony2fuji
