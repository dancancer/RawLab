#pragma once

#include "sony2fuji/common.h"
#include <cstddef>

namespace sony2fuji::lut_hwy {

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

}
