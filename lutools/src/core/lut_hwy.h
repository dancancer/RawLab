#pragma once

#include "sony2fuji/common.h"
#include <cstddef>

namespace sony2fuji::lut_hwy {

// Batch 3D LUT interpolation (trilinear or tetrahedral) with domain normalization
// and optional VLT coordinate remapping. `src` and `dst` may alias (`src == dst`).
void applyLutBuffer(
    const RGB* table,
    int lutSize,
    const RGB& low,
    const RGB& high,
    bool isVlt,
    bool tetrahedral,
    const RGB* src,
    RGB* dst,
    size_t count
) noexcept;

} // namespace sony2fuji::lut_hwy
