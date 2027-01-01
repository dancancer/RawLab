#pragma once

#include "sony2fuji/common.h"
#include "domain/color/photo_gamut.h"

namespace sony2fuji {

struct BasicVibranceV5Constants {
    static constexpr float kGray = 0.1845f;
    static constexpr float kK = (1.0f - kGray) / kGray;
    static constexpr float kC = 0.3502847952f;          // (1 - G) * sqrt(G)
    static constexpr float kT = 64.0f / (64.0f + kC);   // neutralDisplayLinear(16.0)
    static constexpr float kOneMinusT = kC / (64.0f + kC);
    static constexpr float kInvT = (64.0f + kC) / 64.0f;
    static constexpr float kWhite = 16.0f;
    static constexpr float kNegR1[3] = { 1.149f, -0.111f, -0.803f };
    static constexpr float kNegR2[3] = { -0.208f, 0.076f,  0.175f };
    static constexpr float kNegG[3]  = { 1.317f, -0.680f, -0.482f };
    static constexpr float kPosHueStart = -1.0087f;
    static constexpr float kPosHueLeftWidth = 62.0143f;
    static constexpr float kPosHueEnd = 31.3613f;
    static constexpr float kPosHueFlatSpan = kPosHueEnd - kPosHueStart; // 32.3700f
    static constexpr float kPosHueRightWidth = 13.572f;
    static constexpr float kPosEOffset = 0.0454f;
    static constexpr float kPosEScale = 0.151f;
    static constexpr float kPosECube = 0.5254f;
    static constexpr float kPosFScale = 0.8238f;
    static constexpr float kPosS1 = 0.7938f;
    static constexpr float kPosSExp = 4.6829f;
    static constexpr float kPosP0 = 1.0369f;
    static constexpr float kPosP1 = 0.4413f;
    static constexpr float kPosP2 = 0.4277f;
    static constexpr float kPosG[3] = { 0.4108f, -0.5304f, 0.2080f };
    static constexpr float kPosGW = 0.4363f;
};

struct BasicVibranceV5Params {
    bool active = false;
    bool positive = false;
    float coeffA[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float coeffB[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct ToneControlsOptions {
    float blackPoint = 0;
    float whitePoint = 0;
    float vibrance = 0;
    bool valid() const;
    bool active() const { return blackPoint != 0 || whitePoint != 0 || vibrance != 0; }
};

float blackWhiteOffset(float luminance, const ToneControlsOptions& options);
RGB applyBlackWhite(const RGB& pixel, const ToneControlsOptions& options);
RGB applyVibrance(const RGB& pixel, const ToneControlsOptions& options);
void applyBlackWhite(ImageData& image, const ToneControlsOptions& options);
void applyVibrance(ImageData& image, const ToneControlsOptions& options);

BasicVibranceV5Params basicVibranceV5Params(float amount) noexcept;
RGB basicVibranceV5WithParams(
    const RGB& pixel,
    const BasicVibranceV5Params& params,
    TargetGamut gamut = TargetGamut::sRGB
) noexcept;
RGB basicVibranceV5(
    const RGB& pixel,
    float amount,
    TargetGamut gamut = TargetGamut::sRGB
);
void applyBasicVibranceV5(
    ImageData& image,
    float amount,
    TargetGamut gamut = TargetGamut::sRGB
);

}
