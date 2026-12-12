#pragma once

// 处理版本 4 RAW 前端的捕获锐化（“RAW 细节优化”，默认开、按照片可关）。
//
// 方法：在线性工作空间亮度 Y 上做 Richardson–Lucy 去卷积，点扩散函数取高斯：
//   W. H. Richardson, "Bayesian-Based Iterative Method of Image Restoration", JOSA 62(1):55–59, 1972;
//   L. B. Lucy, "An iterative technique for the rectification of observed distributions", AJ 79:745–754, 1974.
// 细节遮罩用共享的平坦样块噪声模型（noise_model.h）把梯度换算成信噪比，避免放大平坦区噪声；
// 3×3 局部范围钳制防止过冲；调用方给出的过曝位图（RAWProcessor 按传感器真实饱和生成）外扩 3 像素内不改动。
// 结果按 Y'/Y 同比缩放每个像素的全部相机通道，色度比例不变。
// 净室实现：未阅读或移植 RawTherapee、darktable、librtprocess、ART 的源码。

#include "sony2fuji/common.h"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sony2fuji {

struct CaptureSharpeningParams {
    float sigma = 0.8f;            // 高斯点扩散函数标准差（像素）
    int iterations = 3;            // Richardson–Lucy 迭代次数
    float maskLow = 2, maskHigh = 4;  // 梯度信噪比的 smoothstep 区间
    float rangeTolerance = 0;      // 3×3 局部范围钳制的放宽比例；小于 0 关闭钳制
    int clipGuardRadius = 3;       // 过曝像素外扩半径（像素），其内严格不改动
    int bandRows = 0;              // 每个条带的行数；0 按宽度自动选择（工作集约 40 MB）
};

struct CaptureSharpeningStats {
    bool applied = false;
    float aY = 0, bY = 0;          // 亮度噪声模型 varY = aY·Y + bY（与 cameraToRgb 输出同单位）
    int noiseTiles = 0;
    bool constantNoiseFallback = false;
    double meanMask = 0;
    int bands = 0;
    size_t clippedPixels = 0;
};

// 像素级过曝位图（行优先，每行 rowBytes 字节，位序：x % 8 为字节内第几位）。
// RAWProcessor 的标记：像素 3×3 邻域内有达到白电平的原始 CFA 样本。
struct CaptureClipMask {
    int width = 0, height = 0;
    size_t rowBytes = 0;
    std::vector<uint8_t> bits;

    void reset(int w, int h) {
        width = w;
        height = h;
        rowBytes = (size_t(w) + 7) / 8;
        bits.assign(rowBytes * size_t(h), 0);
    }
    bool test(int x, int y) const { return (bits[size_t(y) * rowBytes + size_t(x >> 3)] >> (x & 7)) & 1u; }
    void set(int x, int y) { bits[size_t(y) * rowBytes + size_t(x >> 3)] |= uint8_t(1u << (x & 7)); }
};

// 能力探测：构建未启用共享噪声模型（SONY2FUJI_ENABLE_WAVELET_DENOISE）时为 false。
bool captureSharpeningAvailable();

// 原地处理去马赛克并已白平衡的相机 RGB（LibRaw image 布局，每像素 4 个 uint16，传感器方向）。
// cameraToRgb：相机通道到线性工作 RGB 的矩阵，已乘输出比例；只用前 channels（必须为 3）列。
// clip 可为空；否则尺寸必须与图像一致。
// 取消：噪声模型阶段与第一个条带写回前观察到取消时抛出 ProcessingCancelled 且输入不变；
// 一旦开始写回，就处理完全部条带再抛出，输入为完整处理后的结果（调用方随后丢弃）。
ErrorCode applyCaptureSharpening(uint16_t (*image)[4], int width, int height, int channels,
                                 const float cameraToRgb[3][4], const CaptureClipMask* clip,
                                 const CaptureSharpeningParams& params, CaptureSharpeningStats* stats = nullptr);

} // namespace sony2fuji
