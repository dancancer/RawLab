#pragma once

#include "codecs/raster/icc_profiles.h"
#include "sony2fuji/common.h"
#include "sony2fuji/gpu/lut_gpu.h"

namespace sony2fuji {

struct ChromaDenoiseDiagnostics {
    int flatTiles = 0;
    float confidence = 0;
    bool applied = false;
    bool gpuUsed = false;
};

bool chromaDenoiseAvailable();
ErrorCode applyChromaDenoise(ImageData& image, int mode,
    ChromaDenoiseDiagnostics* diagnostics = nullptr, GpuMode gpuMode = GpuMode::Off,
    ExportColorSpace colorSpace = ExportColorSpace::sRGB, bool allowUnbounded = false);

ErrorCode applyChromaDenoiseWorking(ImageData& image, int mode,
    ChromaDenoiseDiagnostics* diagnostics = nullptr, GpuMode gpuMode = GpuMode::Off,
    ExportColorSpace colorSpace = ExportColorSpace::sRGB, bool allowUnbounded = false);

}
