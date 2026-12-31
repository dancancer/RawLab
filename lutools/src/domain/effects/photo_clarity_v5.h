#pragma once

#include "domain/color/photo_gamut.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/geometry/photo_geometry.h"
#include "sony2fuji/common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace sony2fuji {

struct ClarityV5Constants {
    static constexpr int kMaxLongEdge = 384;
    static constexpr int kLevels = 6;
    static constexpr float kStep = 0.35f;
    static constexpr int kGuidedRadius = 1;
    static constexpr float kGuidedEps = 0.003f;
    static constexpr float kNegSigmaRatio = 0.012f;
    static constexpr float kNegTruncate = 4.0f;

    static constexpr float kGray = 0.1845f;
    static constexpr float kK = (1.0f - kGray) / kGray;
    static constexpr float kC = 0.3502847952f;          // (1 - G) * sqrt(G)
    static constexpr float kT = 64.0f / (64.0f + kC);   // neutralDisplayLinear(16.0)
    static constexpr float kOneMinusT = kC / (64.0f + kC);
    static constexpr float kInvT = (64.0f + kC) / 64.0f;
    static constexpr float kWhite = 16.0f;
    static constexpr float kOffsetD = 1.0f / 512.0f;    // 2^-9
    static constexpr float kLumaR = 0.288f;
    static constexpr float kLumaG = 0.712f;

    static constexpr float kAmtPosA = 2.045f;
    static constexpr float kAmtPosB = -0.090f;
    static constexpr float kAmtNegA = 2.389f;
    static constexpr float kAmtNegB = -0.777f;

    static constexpr std::array<float, 4> kSigmas{{0.35f, 0.7f, 1.4f, 3.0f}};
    static constexpr std::array<float, 5> kRefNodes{{-5.184594f, -2.244852f, -0.665312f, 0.834511f, 6.438483f}};
    static constexpr std::array<std::array<std::array<float, 5>, 4>, 2> kCoef{{
        {{
            {{-0.00023f, -0.03787f, -0.02924f, -0.07300f, -0.00479f}},
            {{ 0.01379f,  0.07585f,  0.03662f, -0.06887f,  0.01763f}},
            {{ 0.08382f,  0.28215f,  0.27046f,  0.19794f,  0.10354f}},
            {{ 0.12533f,  0.16672f,  0.28493f,  0.31507f,  0.21403f}},
        }},
        {{
            {{-0.00450f, -0.01222f,  0.14067f, -0.02287f,  0.00154f}},
            {{-0.00097f,  0.13831f,  0.28420f,  0.08815f,  0.00145f}},
            {{ 0.00544f,  0.58300f,  0.35537f,  0.49791f,  0.02978f}},
            {{-0.16871f, -0.16920f,  0.01690f, -0.05574f,  0.02090f}},
        }},
    }};
    static constexpr std::array<float, 8> kCurveX{{-7.0f, -5.0f, -3.5f, -2.0f, -0.5f, 1.0f, 2.5f, 4.5f}};
    static constexpr std::array<float, 8> kCurveY{{
        0.0f, -0.31207f, -0.21331f, -0.15870f, -0.03595f, -0.06133f, -0.28257f, -0.10195f
    }};
    static constexpr std::array<float, 7> kNegY{{
        0.03539f, -0.06873f, -0.29292f, -0.44827f, -0.28872f, -0.26613f, -0.07828f
    }};
};

inline std::pair<int, int> clarityV5SmallSize(int width, int height) noexcept {
    const int w = std::max(1, width);
    const int h = std::max(1, height);
    const double s = std::min(1.0, double(ClarityV5Constants::kMaxLongEdge) / double(std::max(w, h)));
    return {
        std::max(1, static_cast<int>(std::lround(double(w) * s))),
        std::max(1, static_cast<int>(std::lround(double(h) * s)))
    };
}

inline float clarityV5Amount(float amount) noexcept {
    if (!std::isfinite(amount) || amount == 0.0f) return 0.0f;
    const float v = std::clamp(amount, -1.0f, 1.0f);
    const float t = std::abs(v);
    return v > 0.0f
        ? (ClarityV5Constants::kAmtPosA * t + ClarityV5Constants::kAmtPosB * t * t)
        : (ClarityV5Constants::kAmtNegA * t + ClarityV5Constants::kAmtNegB * t * t);
}

inline float clarityV5NegWeight(float e) noexcept {
    const float u = std::clamp(e, 0.0f, 1.0f) * 6.0f;
    const int idx = std::min(5, static_cast<int>(u));
    const float frac = u - float(idx);
    return ClarityV5Constants::kNegY[size_t(idx)] +
        (ClarityV5Constants::kNegY[size_t(idx + 1)] - ClarityV5Constants::kNegY[size_t(idx)]) * frac;
}

// Single-source small-grid (<= 384 long edge) field builder shared by CPU, Metal, GLES, and D3D11.
// Writes a -> outField.medium, b -> outField.residual, m -> outField.negBlur.
void buildClarityV5FieldFromSmall(
    const float* smallL,
    const float* smallE,
    int aw,
    int ah,
    TargetGamut targetGamut,
    ClarityField& outField
);

const ClarityField& resolveClarityV5Field(
    const RGB* pixels,
    int width,
    int height,
    ClarityField* cache,
    int sourceWidth,
    int sourceHeight,
    TargetGamut targetGamut,
    ClarityField& scratch
);

ClarityField buildClarityV5Field(
    const RGB* pixels,
    int width,
    int height,
    int sourceWidth = 0,
    int sourceHeight = 0,
    TargetGamut targetGamut = TargetGamut::sRGB
);

RGB applyClarityV5Pixel(
    const RGB& encodedPixel,
    float aVal,
    float bVal,
    float mVal,
    float amount,
    float scaledAmt,
    TargetGamut targetGamut
) noexcept;

void applyClarityV5RowWithField(
    const RGB* srcRow,
    RGB* dstRow,
    int width,
    int y,
    int height,
    float amount,
    const ClarityField& field,
    const SubRectMap& roiMap = {}
) noexcept;

} // namespace sony2fuji
