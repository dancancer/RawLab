#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/gpu/lut_gpu.h"

namespace sony2fuji {

inline constexpr const char* kNoiseAwareSharpenCandidate = "p3-bounded-edge-endpoint-v2";

struct NoiseAwareSharpenDiagnostics {
    bool applied = false;
    bool gpuUsed = false;
    float noiseSigmaMedian = 0;
    float noiseSigmaMax = 0;
};

bool noiseAwareSharpenAvailable();
ErrorCode applyNoiseAwareSharpen(ImageData& image, float amount,
    NoiseAwareSharpenDiagnostics* diagnostics = nullptr, GpuMode gpuMode = GpuMode::Off);

}
