#pragma once

// 处理版本 4 普通三色 Bayer 的双去马赛克权重与混合（用户 2026-12-12 目视选定的原型 C4，
// .cache/shared/dual-demosaic-2026-12/candidates.md 的“调整轮”）。
//
// 同一张 RAW 跑 VNG 与 AAHD 两次插值，逐像素按 AAHD 权重 w 在相机空间线性混合：
//   out = VNG + w·(AAHD − VNG)
// 平坦噪声区取 VNG（没有 AAHD 逐像素横/竖选向留下的蠕虫纹），纹理与边缘取 AAHD。
// w 只看 VNG 结果的亮度 Y，梯度能量用照片自身的噪声模型（noise_model.h 的 estimateLumaNoise，
// varY(L) = a·max(L, 0) + b）换算成信噪比：
//   Ys = G1(Y)，gx、gy 为 Ys 的中心差分；
//   r = (gx² + gy²) / (kPixel·varY(Ys))，r_c = min(r, 16)；M = G2(r_c)；z = sqrt(M / kWindow)；
//   w0 = smoothstep((z − 1.5) / 1.5)；w = clamp(G1(w0), 0, 1)。
// kPixel、kWindow 是拟合噪声用的平坦样块上未封顶的 (gx² + gy²)/varY 与 M 的中位数，使平坦区的 z 中位数约为 1。
// 噪声模型是常数回退（平坦样块不足 8 个）时不混合，权重恒为 1（AAHD），见 estimateNoiseParams。
// 先封顶再开窗，强边缘的权重最多外扩约 9 像素（噪声 30 倍到 30000 倍的阶跃实测 7–9 像素），与边缘反差
// 基本无关（不会在灯光周围留下一圈 AAHD 纹理）。
// Gσ 为截断到 round(4σ) 的高斯（OpenCV 浮点图的默认核长），边界按 reflect-101。
//
// 每一步都是局部滤波：一个权重只依赖 VNG 亮度 ±kReach 像素，所以按条带（光晕 kReach 行）、
// ROI 窗口或整幅计算，结果逐位相同；与工作线程数无关。本文件不依赖 LibRaw，可单独测试。

#include "sony2fuji/common.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace sony2fuji::dual_demosaic {

inline constexpr float kPreSigma = 1.f;
inline constexpr float kWindowSigma = 2.f;
inline constexpr float kPostSigma = 1.f;
inline constexpr float kEnergyCap = 16.f;
inline constexpr float kRampLow = 1.5f;
inline constexpr float kRampHigh = 3.f;
// 方差下限只让无噪声合成图保持有限值；标定中位数为 0 时同样按下限处理。
inline constexpr float kVarianceFloor = 1e-10f;
inline constexpr float kCalibrationFloor = 1e-12f;

// OpenCV 对浮点图的默认核长 round(8σ + 1) | 1，取半径。
constexpr int gaussianRadius(float sigma) { return (int(sigma * 8 + 1.5f) | 1) / 2; }
// 一个权重依赖的 VNG 亮度范围（每侧像素数）：后高斯 + 能量窗 + 中心差分 + 前高斯 = 4 + 8 + 1 + 4。
inline constexpr int kReach =
    gaussianRadius(kPostSigma) + gaussianRadius(kWindowSigma) + 1 + gaussianRadius(kPreSigma);
static_assert(kReach == 17, "C4 reach");
// 与 AAHD 并行补丁相同的 256 行条带；只影响临时内存与并行粒度，不影响结果。
inline constexpr int kDefaultBandRows = 256;

struct NoiseParams {
    float a = 0, b = 0;            // VNG 亮度噪声 varY(L) = a·max(L, 0) + b
    float kPixel = 0, kWindow = 0; // 标定中位数
    int flatTiles = 0;
    int calibrationTiles = 0;
    bool constantFallback = false;
    // false：噪声模型不是由平坦样块拟合出来的（常数回退或图小于 64×64），权重恒为 1，结果就是 AAHD。
    bool available = false;
};

// 参数可用于混合：available 且四个数都是有限值。否则权重恒为 1（AAHD），不会把 NaN 带进 16 位取整。
bool usable(const NoiseParams& params);

// 去马赛克后的相机 RGB（LibRaw image 布局：每像素 4 个 uint16，前 3 个是已乘白平衡的相机通道），传感器方向。
struct CameraView {
    const uint16_t (*pixels)[4] = nullptr;
    int width = 0, height = 0;
    float toRgb[3][3]{};  // 相机通道 → 线性 sRGB，已含输出比例
};

// 第 y 行 [x0, x1) 的亮度：每个 sRGB 通道先夹到 ≥ 0（原型读的是 LibRaw 夹过的 16 位输出），再按 BT.709 加权。
void lumaRow(const CameraView& view, int y, int x0, int x1, float* out);

// 亮度来源：写出第 y 行 [x0, x1) 的亮度；会被多个工作线程同时调用。
using LumaSource = std::function<void(int y, int x0, int x1, float* out)>;

// 每张照片一次：在 VNG 结果上拟合亮度噪声并求两个标定中位数。取消时抛 ProcessingCancelled。
NoiseParams estimateNoiseParams(const CameraView& vng);

// 纯函数：width×height 图像第 [first, last) 行的 AAHD 权重（行优先，width 列）写入 out。
void weightRows(const LumaSource& luma, int width, int height, const NoiseParams& params, int first, int last,
                std::vector<float>& out);

struct BlendStats {
    size_t pixels = 0;
    double meanWeight = 0;
    size_t aahdPixels = 0;  // w == 1
    size_t vngPixels = 0;   // w == 0
    int bands = 0;
};

// 每个条带开始前在调用线程上调用（进度与取消）；参数为从 1 起的条带序号与条带总数。
using BandHook = std::function<void(int band, int bands)>;
// 测试与诊断：每个输出行的权重，按行序在调用线程上调用。
using WeightRowSink = std::function<void(int y, const float* weights)>;

// 原地混合：image 传入 AAHD 结果，返回 round(VNG + w·(AAHD − VNG))（前 3 个通道，第 4 个通道不动）。
// 额外内存只有一个条带的几个浮点平面。
void blend(const CameraView& vng, uint16_t (*image)[4], const NoiseParams& params, int bandRows,
           const BandHook& beforeBand = {}, BlendStats* stats = nullptr, const WeightRowSink& sink = {});

} // namespace sony2fuji::dual_demosaic
