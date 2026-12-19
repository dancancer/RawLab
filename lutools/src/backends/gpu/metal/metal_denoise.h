#pragma once
#include "backends/gpu/common/denoise.h"

namespace sony2fuji {

class FilterDevice;

// Contiguous float planes; coarse-to-fine bands. Failed calls leave output intact.
bool metalWaveletFilter(const float* input, int width, int height,
                        const WaveletFilterSettings& settings, float* output);

// Packed float3 guide / float2 source, matching OpenCV's BORDER_REFLECT means.
bool metalGuidedFilter(const float* guide, const float* input, int width, int height,
                       int radius, float epsilon, float* output);

// 见 releaseIdleStandaloneFilterBuffers：进程级 Metal 滤波设备在锁内收回空闲缓冲。
void metalReleaseIdleStandaloneBuffers() noexcept;

bool tryRunMetalWaveletFilter(FilterDevice& device, const float* input, int width, int height,
                              const WaveletFilterSettings& settings, float* output);
bool tryRunMetalGuidedFilter(FilterDevice& device, const float* guide, const float* input, int width, int height,
                             int radius, float epsilon, float* output);

} // namespace sony2fuji
