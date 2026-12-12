#pragma once

// C5 的稀疏平坦样块噪声估计：样块选择（残差 MAD、平坦度门、周期图案剔除、首轮拟合后复查结构）
// 与非负线性方差拟合 var = a·mean + b。C5 小波降噪与 v4 捕获锐化共用这些规则。
// 规则本身是纯 C++，任何构建都可用；只有两个底层运算各有两份实现：C5 继续用 OpenCV 的 σ=3 高斯与 DFT
// （输出逐位不变，仅在 SONY2FUJI_ENABLE_WAVELET_DENOISE 构建中存在），捕获锐化用本文件的纯 C++ 高斯与 FFT，
// 让 v4 不依赖可选的降噪构建。

#include "sony2fuji/common.h"
#include "sony2fuji/processing_version.h"
#include "wavelet_denoise.h"
#include <array>
#include <functional>
#include <vector>

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
#include <opencv2/core.hpp>
#endif

namespace sony2fuji::noise_model {

using Vec3 = std::array<float, 3>;
constexpr int kTileSize = 64;
constexpr int kTileValues = kTileSize * kTileSize * 3;

struct FlatSample {
    int x = 0, y = 0;
    Vec3 mean{}, variance{}, gradient{};
    // 只有 estimateLumaNoise 填写；C5 的样块选择与拟合不读取。
    float lumaMean = 0, lumaVariance = 0;
};

struct ChannelNoiseFit {
    Vec3 a{}, b{};
};

// 亮度噪声模型 varY = a·Y + b（线性 sRGB 的 BT.709 亮度，单位与输入相同）。
struct LumaNoiseFit {
    float a = 0, b = 0;
    int candidateTiles = 0;
    int flatTiles = 0;
    // 平坦样块少于 8 个：a = 0，b 取全部完整样块亮度残差 MAD 的第 10 百分位的平方。
    bool constantFallback = false;
    // 没有任何完整 64×64 样块（图太小）时为 false，调用方应跳过依赖噪声模型的处理。
    bool available = false;
    // 通过全部平坦门的样块左上角（64×64），即拟合用的样块；常数回退时照常列出（少于 8 个，可能为空）。
    // v4 双去马赛克在这些样块上标定信噪比。
    std::vector<std::array<int, 2>> flatTileOrigins;
};

float quantile(std::vector<float> values, double fraction = .5);
float mad(std::vector<float> values);
// 沿一个方向均匀分布的最多 12 个 64 像素样块起点。
std::vector<int> tilePositions(int length);

// 样块的平坦度、低噪声与周期图案判定。patch 与 smooth 都是 64×64 行优先交错 RGB；smooth 是 patch 的
// σ=3 高斯；periodic 在前两道门都通过后才对残差（patch − smooth）调用。
bool evaluateFlatTile(const float* patch, const float* smooth, int x, int y,
                      WaveletNoiseEstimateDiagnostics& diagnostics, FlatSample& outSample,
                      const std::function<bool(const float* residual)>& periodic);
void finalizeFlatSamples(std::vector<FlatSample>& samples, WaveletNoiseEstimateDiagnostics& diagnostics,
                         ProcessingVersion version);
ChannelNoiseFit fitChannelNoise(const std::vector<FlatSample>& samples);
void describeFit(const std::vector<FlatSample>& samples, const ChannelNoiseFit& model,
                 WaveletNoiseEstimateDiagnostics& diagnostics);

// 纯 C++ 底层运算：64×64 平面上的 σ=3 高斯（25 抽头，镜像边界，与 OpenCV 的默认边界相同）
// 与基 2 FFT 的周期图案判定（阈值与 C5 相同）。
void gaussianBlurTile(const float* source, float* destination, int channels);
bool periodicResidualTile(const float* residual);

// 把 (x, y) 起的 64×64 区域写成交错的线性 sRGB（kTileValues 个 float）；返回 false 表示跳过该样块。
using TileLoader = std::function<bool(int x, int y, float* rgb)>;

// 与 C5 相同的样块网格与选择规则，用纯 C++ 底层运算；另在同一批样块上拟合亮度噪声。
// outSamples（可选）返回最终留下的平坦样块，供测试检查通道拟合。
LumaNoiseFit estimateLumaNoise(int width, int height, const TileLoader& load, ProcessingVersion version,
                               std::vector<FlatSample>* outSamples = nullptr);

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
