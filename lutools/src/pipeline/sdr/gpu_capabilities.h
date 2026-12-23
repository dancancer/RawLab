#pragma once

#include "base/image_stats.h"

#include <cstdint>

namespace sony2fuji {

struct PhotoGpuSurfaceCaps {
    bool metalSupported = false;
    bool d3d11Supported = false;
    uint32_t d3d11AdapterLuidLow = 0;
    int32_t d3d11AdapterLuidHigh = 0;
    bool glesSupported = false;
    bool linuxDmabufSupported = false;
};

PhotoGpuSurfaceCaps queryPhotoGpuSurfaceCaps() noexcept;
bool computeImageStatsGpuMetal(const PixelBufferView& buffer, ImageStats& output, bool includeClipping = true);

}
