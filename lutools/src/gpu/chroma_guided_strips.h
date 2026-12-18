#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

// Metal 与 D3D11 融合色度降噪共用的 guided filter 分条规划。
// 每个像素在暂存里占 17 个 float；每条上下各多读 2*radius 行 halo，条内输出才与整图逐像素一致。
namespace sony2fuji::chroma_gpu {

inline constexpr size_t kGuidedFloatsPerPixel = 17u;
inline constexpr size_t kGuidedTargetBytes = size_t(16u) << 20;
// 宽图按 16 MiB 放不下「halo + 输出行」时放大暂存，至少每条输出这么多行，避免越界或退化成逐行分条。
inline constexpr uint32_t kGuidedMinStepRows = 32u;

// 与 CPU chroma_denoise.cpp 相同：细尺度半径 8；去噪优先另跑 1/4、1/16 两个粗尺度，半径 4，边长至少 4。
inline constexpr uint32_t kFineRadius = 8u;
inline constexpr uint32_t kCoarseRadius = 4u;
inline constexpr uint32_t kCoarseScales[] = {4u, 16u};

inline uint32_t coarseExtent(uint32_t extent, uint32_t scale) noexcept {
    return std::max<uint32_t>(4u, extent / scale);
}

inline size_t guidedRowBytes(uint32_t width) noexcept {
    return size_t(width) * kGuidedFloatsPerPixel * sizeof(float);
}

struct GuidedStrip {
    uint32_t outY0 = 0;    // 本条写回的第一行（整图坐标）
    uint32_t outRows = 0;
    uint32_t srcY0 = 0;    // 暂存第 0 行对应的整图行
    uint32_t srcRows = 0;  // 本条在暂存里用到的行数（含 halo）
};

// 按暂存容量切条并逐条回调 encode(const GuidedStrip&) -> bool。容量连一条带 halo 的分条都放不下时
// 不回调并返回 false，调用方必须报错，不能越过暂存末尾读写。
template <typename Encode>
bool forEachGuidedStrip(size_t scratchBytes, uint32_t width, uint32_t height, uint32_t radius, Encode&& encode) {
    const size_t rowBytes = guidedRowBytes(width);
    if (rowBytes == 0 || height == 0) return false;
    const size_t capacityRows = scratchBytes / rowBytes;
    const uint32_t halo = 2u * radius;
    uint32_t stepRows = 0;
    if (capacityRows > 2u * size_t(halo)) {
        stepRows = static_cast<uint32_t>(std::min<size_t>(capacityRows - 2u * size_t(halo), height));
    } else if (capacityRows >= height) {
        stepRows = height;
    } else {
        return false;
    }
    for (uint32_t y0 = 0; y0 < height; y0 += stepRows) {
        const uint32_t rows = std::min(stepRows, height - y0);
        const uint32_t srcY0 = y0 > halo ? y0 - halo : 0u;
        const uint32_t srcY1 = std::min(height, y0 + rows + halo);
        if (!encode(GuidedStrip{y0, rows, srcY0, srcY1 - srcY0})) return false;
    }
    return true;
}

// 两块 guided 暂存各自的字节数：取所有要跑的分条遍历里最大的需求。目标 16 MiB（不超过 budget），
// 但至少装下 kGuidedMinStepRows 行加上下 halo；图更矮时整图一条。
inline size_t guidedScratchBytes(uint32_t width, uint32_t height, bool coarse, size_t budgetBytes) noexcept {
    const size_t targetBytes = std::min(budgetBytes, kGuidedTargetBytes);
    const auto passBytes = [targetBytes](uint32_t w, uint32_t h, uint32_t radius) {
        const size_t rowBytes = guidedRowBytes(w);
        if (rowBytes == 0 || h == 0) return size_t(0);
        const size_t targetRows = std::max<size_t>(1u, targetBytes / rowBytes);
        const size_t minRows = 4u * size_t(radius) + kGuidedMinStepRows;
        return std::min<size_t>(h, std::max(targetRows, minRows)) * rowBytes;
    };
    size_t bytes = passBytes(width, height, kFineRadius);
    if (coarse) {
        for (uint32_t scale : kCoarseScales)
            bytes = std::max(bytes, passBytes(coarseExtent(width, scale), coarseExtent(height, scale), kCoarseRadius));
    }
    return bytes;
}

} // namespace sony2fuji::chroma_gpu
