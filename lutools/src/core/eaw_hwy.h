#pragma once

#include <cstddef>

namespace sony2fuji::eaw_hwy {

// Computes one 5x5 EAW filter row (next = weighted average, detail = source - next).
// coarseRows[0..4] point to the 5 vertical tap rows in the coarse plane (3 floats per pixel).
// sourceRow points to the center row at sy; nextRow and detailRow have `width` RGB float triplets.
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

// Accumulates soft-thresholded detail coefficients into filtered:
// filtered[i] += copysign(max(0.f, abs(detail[i]) - thresholds[i % 3]), detail[i]).
void accumulateThresholded(
    const float* detail,
    float* filtered,
    size_t pixelCount,
    const float thresholds[3]
) noexcept;

// Deterministic per-channel squared sum over `pixelCount` tightly packed RGB float triplets.
void sumEnergy(
    const float* detail,
    size_t pixelCount,
    double outEnergy[3]
) noexcept;

// Inline 3x3 matrix transform on tightly packed RGB float triplets without spawning nested threads.
void transform3x3(
    const float* src,
    float* dst,
    size_t pixelCount,
    const float matrix[9]
) noexcept;

} // namespace sony2fuji::eaw_hwy
