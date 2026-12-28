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
    static constexpr float kPosHueCenter = -0.083f;
    static constexpr float kPosHueNegSpan = 84.064f;
    static constexpr float kPosHuePosSpan = 63.15f;
    static constexpr float kPosC[3] = { 0.728f, -0.700f, -0.009f };
    static constexpr float kPosP0 = 0.824f;
    static constexpr float kPosP1 = 0.486f;
    static constexpr float kPosG[3] = { 0.400f, -0.323f, -0.034f };
    static constexpr float kPosGW = 0.509f;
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
