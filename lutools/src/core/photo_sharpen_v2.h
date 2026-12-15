#pragma once

#include "sony2fuji/common.h"
#include <vector>

namespace sony2fuji {

struct SharpenV2Options {
    bool luminanceV2 = false;
    float radius = 1.0f;   // [0.5, 3.0]
    float detail = 25.0f;  // [0, 100]
    float masking = 0.0f;  // [0, 100]

    bool valid() const;
    bool active() const { return luminanceV2; }
    bool isDefault() const {
        return !luminanceV2 && radius == 1.0f && detail == 25.0f && masking == 0.0f;
    }

    bool operator==(const SharpenV2Options& other) const {
        return luminanceV2 == other.luminanceV2 && radius == other.radius &&
               detail == other.detail && masking == other.masking;
    }
};

// 由滑块值派生的逐像素常量。CPU 与三个 GPU 后端共用这一份推导，着色器只读取结果：
// 在托管 macOS x86_64 runner 的虚拟化 Intel GPU（Apple Paravirtualized Graphics Device）上，
// 观测到着色器里的 clamp(x / 100, 0, 1) 被错误折叠成 clamp(x, 0, 1) / 100（#695）。
struct SharpenMaskRange {
    float low = 0.0f;   // 边缘遮罩 smoothstep 起点
    float span = 0.0f;  // 0 表示不启用遮罩
};

SharpenMaskRange sharpenMaskRange(float masking);

struct SharpenV2Coefficients {
    float coring = 0.0f;      // |diff| 低于此值时细节权重平滑衰减
    float detailGain = 0.0f;  // GPU 锐化 v2 各 pass 用参数块的 strength 槽传递它
    float maskLow = 0.0f;
    float maskSpan = 0.0f;
};

SharpenV2Coefficients sharpenV2Coefficients(float amount, const SharpenV2Options& options);

// Computes the edge-protection mask from a per-pixel luminance plane.
// Finite luma samples are expected; non-finite entries are sanitized to 0.0f on read
// so SIMD min/max reductions remain deterministic across NEON, SSE2, and scalar builds.
void computeSharpenEdgeMask(
    const std::vector<float>& luma,
    int width,
    int height,
    float radius,
    float masking,
    std::vector<float>& outMask
);

void applySharpenV2(ImageData& image, float amount, const SharpenV2Options& options, bool unbounded = false);

} // namespace sony2fuji
