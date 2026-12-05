#pragma once

#include "sony2fuji/common.h"

#include <cstddef>
#include <cstdint>

namespace sony2fuji::hdr_hwy {

// Returns true iff every pixel channel in `pixels[0..count)` is finite.
bool allFiniteRgb(const RGB* pixels, size_t count) noexcept;

// Checks finiteness of all channels and updates `outMaxLuma` with max Rec.709 luminance
// computed left-to-right without FMA: (0.2126*r + 0.7152*g) + 0.0722*b.
// Returns false immediately if any channel is non-finite.
bool validateAndMaxLuma(const RGB* pixels, size_t count, float& outMaxLuma) noexcept;

// Checks finiteness of all channels and updates `outMax` with max(r, g, b).
// Returns false immediately if any channel is non-finite.
bool maxRgbChannel(const RGB* pixels, size_t count, float& outMax) noexcept;

// Per-pixel exposure and white balance scaling (`src` may equal `dst`).
void applyExposureWb(
    const RGB* src,
    RGB* dst,
    size_t count,
    float scaleR,
    float scaleG,
    float scaleB
) noexcept;

// Extended-linear HDR basic tone adjustments (`toneHDR` in hdr_rendering.cpp).
void applyToneHdr(
    RGB* pixels,
    size_t count,
    float contrast,
    float highlights,
    float shadows,
    float saturation
) noexcept;

// Three-way + global HDR color grading (`hdrGrade` in hdr_rendering.cpp).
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

// Smooth peak-luminance knee roll-off in double precision (`limitHDRLuminance`).
void applyLimitHdrLuminance(RGB* pixels, size_t count, double knee, double span) noexcept;

// Computes log2(max(luminance(src[x]), 1/65536)) across one row (`hdr_detail.cpp`).
void computeStopsRow(const RGB* src, float* dst, int width) noexcept;

// Horizontal box accumulation + vertical `wy` merge for `hdr::resample` downscaling.
// Preserves exact left-to-right double accumulation order without FMA.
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

// Packs linear RGB pixels to RGBA16F (IEEE binary16) with optional Display P3 matrix,
// rejecting non-finite or |c| > 65504 inputs (`false`) and tracking `outHeadroom`.
bool packJpegHdrHalf(
    const RGB* src,
    size_t count,
    bool displayP3,
    uint16_t* dstRgba16,
    float& outHeadroom
) noexcept;

// Packs linear RGB pixels to RGBA8 sRGB (alpha=255) with optional Display P3 matrix,
// rejecting non-finite inputs (`false`).
bool packJpegSdrRgba8(
    const RGB* src,
    size_t count,
    bool displayP3,
    uint8_t* dstRgba8
) noexcept;

// Encodes one row of linear RGB pixels to packed RGB8 sRGB (`3 * width` bytes).
void encodeSdrRowRgb8(const RGB* src, uint8_t* dstRgb8, int width) noexcept;

} // namespace sony2fuji::hdr_hwy
