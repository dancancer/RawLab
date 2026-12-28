#include "pipeline/sdr/gpu_capabilities.h"

#include "backends/gpu/metal/metal_stats.h"
#include "backends/gpu/common/photo_gpu.h"
#if defined(SONY2FUJI_ENABLE_GLES)
#include "backends/gpu/gles/gles_photo.h"
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
#include "backends/gpu/d3d11/d3d11_photo.h"
#endif

namespace sony2fuji {

PhotoGpuSurfaceCaps queryPhotoGpuSurfaceCaps() noexcept {
    PhotoGpuSurfaceCaps result;
#if defined(SONY2FUJI_ENABLE_METAL)
    const auto caps = queryMetalPhotoCapabilities(1u, 1u);
    if (caps.compiled && caps.ready) {
        result.metalSupported = true;
    }
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    uint32_t luidLow = 0;
    int32_t luidHigh = 0;
    if (d3d11SupportsSharedSurface(luidLow, luidHigh)) {
        result.d3d11Supported = true;
        result.d3d11AdapterLuidLow = luidLow;
        result.d3d11AdapterLuidHigh = luidHigh;
    }
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (glesSupportsHardwareBufferSurface()) {
        result.glesSupported = true;
    }
    if (glesSupportsLinuxDmabufSurface()) {
        result.linuxDmabufSupported = true;
    }
#endif
    return result;
}

bool computeImageStatsGpuMetal(const PixelBufferView& buffer, ImageStats& output, bool includeClipping) {
    return computeImageStatsMetal(buffer, output, includeClipping);
}

}
