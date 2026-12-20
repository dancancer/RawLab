#pragma once


#include "base/luma_noise_model.h"
#include "domain/effects/wavelet_denoise.h"

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
#include <opencv2/core.hpp>
#endif

namespace sony2fuji::noise_model {

bool evaluateFlatTile(const float* patch, const float* smooth, int x, int y,
                      WaveletNoiseEstimateDiagnostics& diagnostics, FlatSample& outSample,
                      const std::function<bool(const float* residual)>& periodic);
void finalizeFlatSamples(std::vector<FlatSample>& samples, WaveletNoiseEstimateDiagnostics& diagnostics,
                         ProcessingVersion version);
void describeFit(const std::vector<FlatSample>& samples, const ChannelNoiseFit& model,
                 WaveletNoiseEstimateDiagnostics& diagnostics);

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)

bool periodicResidual(const cv::Mat& residual);
bool evaluateFlatPatch64(const cv::Mat& patch, int x, int y,
                         WaveletNoiseEstimateDiagnostics& diagnostics, FlatSample& outSample);
std::vector<FlatSample> flatSamples(const cv::Mat& rgb, WaveletNoiseEstimateDiagnostics& diagnostics,
                                    ProcessingVersion version = ProcessingVersion::C5V2,
                                    ColorSpace sourceSpace = ColorSpace::sRGB);

#endif

}
