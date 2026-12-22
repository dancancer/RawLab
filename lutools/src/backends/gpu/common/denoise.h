#pragma once

#include "domain/effects/photo_effects.h"
#include "domain/effects/photo_film_optics.h"
#include "domain/geometry/photo_geometry.h"
#include "backends/gpu/common/photo_gpu.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/raw_processor.h"
#include <algorithm>

namespace sony2fuji {

struct WaveletFilterSettings {
    int depth = 4;
    bool luminance = false;
    ProcessingVersion processingVersion = ProcessingVersion::C5V2;
    float sigma[18] = {};
    float thresholdScale[6] = {};
};

inline int waveletEnergyWindow(int level, bool luminance, ProcessingVersion version = ProcessingVersion::C5V2) {
    if (version == ProcessingVersion::Legacy) return level > 4 ? (1 << (level - 1)) + 1 : 7;
    return luminance || level <= 4 ? std::min(113, (7 << (level - 1)) | 1) :
        (1 << (level - 1)) + 1;
}

inline bool waveletUsesFirmThreshold(int level, bool luminance, ProcessingVersion version = ProcessingVersion::C5V2) {
    return version != ProcessingVersion::Legacy && !luminance && level >= 2 && level <= 4;
}

inline GpuRenderOutcome& lastGpuFilterOutcome() noexcept {
    thread_local GpuRenderOutcome outcome{};
    return outcome;
}

bool gpuWaveletFilter(const float* input, int width, int height,
                      const WaveletFilterSettings& settings, float* output);
bool gpuGuidedFilter(const float* guide, const float* input, int width, int height,
                     int radius, float epsilon, float* output);
bool gpuPhotoEffects(ImageData& image, const PhotoEffectsOptions& settings, const SubRectMap& roiMap = {},
                     bool unbounded = false);
bool gpuDetailFilter(ImageData& image, float noiseReduction, float sharpening, bool unbounded = false);
bool gpuFilmOptics(ImageData& image, const FilmOpticsOptions& options,
                   const FilmOpticsField* precomputedField = nullptr,
                   const SubRectMap& roiMap = {}, bool unbounded = false);
bool gpuCaptureSharpening(const CaptureSharpeningGpuRequest& request,
                          CaptureSharpeningGpuResult* result = nullptr,
                          void* context = nullptr);

void releaseIdleStandaloneFilterBuffers() noexcept;

void releaseIdleFilterBuffersAfterStage() noexcept;
struct FilterStageRelease {
    FilterStageRelease() = default;
    FilterStageRelease(const FilterStageRelease&) = delete;
    FilterStageRelease& operator=(const FilterStageRelease&) = delete;
    ~FilterStageRelease() { releaseIdleFilterBuffersAfterStage(); }
};

}
