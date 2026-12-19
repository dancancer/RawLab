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
// 输入必须为显影后的 display-RGB（sRGB 工作 TRC）；0 关闭，1 细节优先，2 去噪优先。
ErrorCode applyChromaDenoise(ImageData& image, int mode,
    ChromaDenoiseDiagnostics* diagnostics = nullptr, GpuMode gpuMode = GpuMode::Off,
    ExportColorSpace colorSpace = ExportColorSpace::sRGB, bool allowUnbounded = false);

// 内部工作图入口：调用方必须保证失败后丢弃 image，不发布部分结果。
ErrorCode applyChromaDenoiseWorking(ImageData& image, int mode,
    ChromaDenoiseDiagnostics* diagnostics = nullptr, GpuMode gpuMode = GpuMode::Off,
    ExportColorSpace colorSpace = ExportColorSpace::sRGB, bool allowUnbounded = false);

} // namespace sony2fuji
