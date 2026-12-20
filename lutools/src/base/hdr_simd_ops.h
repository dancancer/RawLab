#pragma once

#include "sony2fuji/common.h"

#include <cstddef>
#include <cstdint>

namespace sony2fuji::hdr_hwy {

bool allFiniteRgb(const RGB* pixels, size_t count) noexcept;

bool validateAndMaxLuma(const RGB* pixels, size_t count, float& outMaxLuma) noexcept;

bool maxRgbChannel(const RGB* pixels, size_t count, float& outMax) noexcept;

void applyExposureWb(
    const RGB* src,
    RGB* dst,
    size_t count,
    float scaleR,
    float scaleG,
    float scaleB
) noexcept;

void applyToneHdr(
    RGB* pixels,
    size_t count,
    float contrast,
    float highlights,
    float shadows,
    float saturation
) noexcept;

void applyHdrGrade(
    RGB* pixels,
    size_t count,
    float blending,
    float balance,
    const float lum[4],
    const float coeffR[4],
    const float coeffG[4],
    const float coeffB[4]
) noexcept;

void applyLimitHdrLuminance(RGB* pixels, size_t count, double knee, double span) noexcept;

void computeStopsRow(const RGB* src, float* dst, int width) noexcept;

void accumulateDownsampleBoxRow(
    const RGB* srcRow,
    int dstWidth,
    const uint64_t* lefts,
    const uint64_t* rights,
    const int* firstXs,
    const int* endXs,
    double wy,
    double* rowScratch,
    double* dstAccum
) noexcept;

bool packJpegHdrHalf(
    const RGB* src,
    size_t count,
    bool displayP3,
    uint16_t* dstRgba16,
    float& outHeadroom
) noexcept;

bool packJpegSdrRgba8(
    const RGB* src,
    size_t count,
    bool displayP3,
    uint8_t* dstRgba8
) noexcept;

void encodeSdrRowRgb8(const RGB* src, uint8_t* dstRgb8, int width) noexcept;

}
