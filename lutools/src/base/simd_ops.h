#pragma once

namespace sony2fuji::simd_hwy {

void convolveRowHorizontal(
    const float* src,
    float* dst,
    int width,
    const float* weights,
    int radius
) noexcept;

void convolveRowVertical(
    const float* const* rowPtrs,
    float* dst,
    int width,
    const float* weights,
    int tapCount
) noexcept;

void minMaxRowHorizontal(
    const float* src,
    float* dstMin,
    float* dstMax,
    int width,
    int radius
) noexcept;

void minMaxRowVertical(
    const float* const* minRows,
    const float* const* maxRows,
    float* dstMin,
    float* dstMax,
    int width,
    int tapCount
) noexcept;

void max3RowHorizontal(const float* src, float* dst, int width) noexcept;

void max3RowVertical(
    const float* row0,
    const float* row1,
    const float* row2,
    float* dst,
    int width
) noexcept;

void sobelMagnitudeRow(
    const float* r0,
    const float* r1,
    const float* r2,
    float* dst,
    int width
) noexcept;

void blur121RowHorizontal(const float* src, float* dst, int width) noexcept;

void blur121RowVertical(
    const float* row0,
    const float* row1,
    const float* row2,
    float* dst,
    int width
) noexcept;

void sum3RowPackedRgb(const float* src, float* dst, int width) noexcept;

} // namespace sony2fuji::simd_hwy
