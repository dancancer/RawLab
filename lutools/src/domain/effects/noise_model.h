#pragma once

// C5 的稀疏平坦样块噪声估计：样块选择（残差 MAD、平坦度门、周期图案剔除、首轮拟合后复查结构）
// 与非负线性方差拟合 var = a·mean + b。纯 C++ 底座实现在 base/luma_noise_model.h；
// 本头保留 WaveletNoiseEstimateDiagnostics 适配与 C5 的 OpenCV 后端（SONY2FUJI_ENABLE_WAVELET_DENOISE）。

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

// C5 的 OpenCV 版本（数值与改动前相同）。
bool periodicResidual(const cv::Mat& residual);
// patch 为 64×64 CV_32FC3 线性 sRGB。
bool evaluateFlatPatch64(const cv::Mat& patch, int x, int y,
                         WaveletNoiseEstimateDiagnostics& diagnostics, FlatSample& outSample);
std::vector<FlatSample> flatSamples(const cv::Mat& rgb, WaveletNoiseEstimateDiagnostics& diagnostics,
                                    ProcessingVersion version = ProcessingVersion::C5V2,
                                    ColorSpace sourceSpace = ColorSpace::sRGB);

#endif

} // namespace sony2fuji::noise_model
