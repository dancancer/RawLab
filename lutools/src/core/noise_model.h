#pragma once

// C5 的稀疏平坦样块噪声估计：样块选择（残差 MAD、平坦度门、周期图案剔除、首轮拟合后复查结构）
// 与非负线性方差拟合 var = a·mean + b。C5 小波降噪与 v4 捕获锐化共用这一份实现。
// 依赖 OpenCV；构建未启用 SONY2FUJI_ENABLE_WAVELET_DENOISE 时只保留 available() 查询。

#include "sony2fuji/common.h"
#include "sony2fuji/processing_version.h"
#include "wavelet_denoise.h"
#include <functional>
#include <vector>

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
#include <opencv2/core.hpp>
#endif

namespace sony2fuji::noise_model {

bool available();

// 亮度噪声模型 varY = a·Y + b（线性 sRGB 的 BT.709 亮度，单位与输入相同）。
struct LumaNoiseFit {
    float a = 0, b = 0;
    int candidateTiles = 0;
    int flatTiles = 0;
    // 平坦样块少于 8 个：a = 0，b 取全部完整样块亮度残差 MAD 的第 10 百分位的平方。
    bool constantFallback = false;
    // 没有任何完整 64×64 样块（图太小）时为 false，调用方应跳过依赖噪声模型的处理。
    bool available = false;
};

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)

struct FlatSample {
    int x, y;
    cv::Vec3f mean, variance, gradient{};
    // 只有 estimateLumaNoise 填写；C5 的样块选择与拟合不读取。
    float lumaMean = 0, lumaVariance = 0;
};

struct ChannelNoiseFit {
    cv::Vec3f a, b;
};

float quantile(std::vector<float> values, double fraction = .5);
float mad(std::vector<float> values);
// 沿一个方向均匀分布的最多 12 个 64 像素样块起点。
std::vector<int> tilePositions(int length);
bool periodicResidual(const cv::Mat& residual);
// patch 为 64×64 CV_32FC3 线性 sRGB。
bool evaluateFlatPatch64(const cv::Mat& patch, int x, int y,
                         WaveletNoiseEstimateDiagnostics& diagnostics, FlatSample& outSample);
void finalizeFlatSamples(std::vector<FlatSample>& samples, WaveletNoiseEstimateDiagnostics& diagnostics,
                         ProcessingVersion version);
std::vector<FlatSample> flatSamples(const cv::Mat& rgb, WaveletNoiseEstimateDiagnostics& diagnostics,
                                    ProcessingVersion version = ProcessingVersion::C5V2,
                                    ColorSpace sourceSpace = ColorSpace::sRGB);
ChannelNoiseFit fitChannelNoise(const std::vector<FlatSample>& samples);
void describeFit(const std::vector<FlatSample>& samples, const ChannelNoiseFit& model,
                 WaveletNoiseEstimateDiagnostics& diagnostics);

// 把 (x, y) 起的 64×64 区域写成 CV_32FC3 线性 sRGB；返回 false 表示读取失败。
using LinearSrgbTileLoader = std::function<bool(int x, int y, cv::Mat& patch64)>;

// 与 C5 相同的样块网格与选择规则，另在同一批样块上拟合亮度噪声。
LumaNoiseFit estimateLumaNoise(int width, int height, const LinearSrgbTileLoader& load,
                               ProcessingVersion version);

#endif

} // namespace sony2fuji::noise_model
