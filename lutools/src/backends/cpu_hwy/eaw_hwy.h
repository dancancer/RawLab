#pragma once

#include <cstddef>

namespace sony2fuji::eaw_hwy {

void filterScaleRow(
    const float* const* coarseRows,
    const float* sourceRow,
    float* nextRow,
    float* detailRow,
    int width,
    int coarseCols,
    int offsetX,
    int step,
    const float invVar[3]
) noexcept;

void accumulateThresholded(
    const float* detail,
    float* filtered,
    size_t pixelCount,
    const float thresholds[3]
) noexcept;

void sumEnergy(
    const float* detail,
    size_t pixelCount,
    double outEnergy[3]
) noexcept;

void transform3x3(
    const float* src,
    float* dst,
    size_t pixelCount,
    const float matrix[9]
) noexcept;

}
