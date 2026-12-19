#pragma once

#include "domain/effects/photo_effects.h"
#include "domain/effects/photo_film_optics.h"
#include "domain/geometry/photo_geometry.h"
#include "backends/gpu/common/photo_gpu.h"
#include "sony2fuji/processing_version.h"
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
    // 六层 db2 的双向支撑半径为 189；能量窗口半径不超过 56，保持在 256 像素 halo 内。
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

// Native backend filtering. A failed operation leaves caller output unchanged.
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

// 渲染结束时调用：工作线程使用的进程级滤波设备（Metal 另含锐化缓冲池）在锁内把空闲缓冲
// 收回固定上限；还没创建的设备不会因此被创建。C5 小波的进程级设备见 releaseIdleStandaloneEawBuffers。
void releaseIdleStandaloneFilterBuffers() noexcept;

// 分块阶段（色度降噪、Legacy 小波）结束时调用：当前线程渲染自己的设备总是收回空闲缓冲，
// 进程级设备只在没有别的渲染进行时收回。阶段内的复用不变，后续阶段不再背着这一阶段的工作集。
void releaseIdleFilterBuffersAfterStage() noexcept;
struct FilterStageRelease {
    FilterStageRelease() = default;
    FilterStageRelease(const FilterStageRelease&) = delete;
    FilterStageRelease& operator=(const FilterStageRelease&) = delete;
    ~FilterStageRelease() { releaseIdleFilterBuffersAfterStage(); }
};

} // namespace sony2fuji
