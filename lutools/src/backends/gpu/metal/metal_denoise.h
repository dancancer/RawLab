#pragma once
#include "backends/gpu/common/denoise.h"

namespace sony2fuji {

class FilterDevice;

bool metalWaveletFilter(const float* input, int width, int height,
                        const WaveletFilterSettings& settings, float* output);

bool metalGuidedFilter(const float* guide, const float* input, int width, int height,
                       int radius, float epsilon, float* output);

void metalReleaseIdleStandaloneBuffers() noexcept;

bool tryRunMetalWaveletFilter(FilterDevice& device, const float* input, int width, int height,
                              const WaveletFilterSettings& settings, float* output);
bool tryRunMetalGuidedFilter(FilterDevice& device, const float* guide, const float* input, int width, int height,
                             int radius, float epsilon, float* output);
bool metalCaptureSharpening(const CaptureSharpeningGpuRequest& request,
                            CaptureSharpeningGpuResult* result = nullptr);
bool tryRunMetalCaptureSharpening(FilterDevice& device, const CaptureSharpeningGpuRequest& request,
                                  CaptureSharpeningGpuResult* result = nullptr);

}
