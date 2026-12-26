#pragma once

#include "domain/effects/photo_local_masks.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace sony2fuji {

// 渲染网格与 ROI 映射键：完整刻画像素坐标 (ix, iy) 到归一化画布 (u, v) 与度量空间 (px, py) 的全部几何参数。
struct BrushGridKey {
    int width = 0;
    int height = 0;
    float roiOffsetX = 0.0f;
    float roiOffsetY = 0.0f;
    float roiScaleX = 1.0f;
    float roiScaleY = 1.0f;
    float fullWorkW = 1.0f;
    float fullWorkH = 1.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;

    static BrushGridKey make(int width, int height, const SubRectMap& roiMap) noexcept;
    static BrushGridKey makeFromRoiRect(int width, int height, const float roiRect[4]) noexcept;
};

// 笔触单段在度量空间中的预计算数据与紧致包围盒。
struct PreparedBrushSegment {
    float ax = 0.0f;
    float ay = 0.0f;
    float abx = 0.0f;
    float aby = 0.0f;
    float ab2 = 0.0f;
    float minPx = 0.0f;
    float maxPx = 0.0f;
    float minPy = 0.0f;
    float maxPy = 0.0f;
};

// 单笔笔触在目标网格上的预计算几何（每笔仅构建一次）。
struct PreparedBrushStroke {
    const BrushStroke* source = nullptr;
    size_t pointStartOffset = 0u;
    float radius = 0.001f;
    float inner = 0.0f;
    float invSpan = 1.0f;
    float flowNorm = 1.0f;
    float densityNorm = 1.0f;
    bool erase = false;
    bool autoMask = false;
    float minU = 1.0f;
    float maxU = 0.0f;
    float minV = 1.0f;
    float maxV = 0.0f;
    int bx0 = 0;
    int by0 = 0;
    int bx1 = 0;
    int by1 = 0;
    std::vector<PreparedBrushSegment> segments;

    bool hasPixels() const noexcept { return bx1 > bx0 && by1 > by0; }
};

// 不可变的紧致包围盒浮点 alpha 前缀缓冲（供 CPU / 蒙版叠加线程无锁只读共享）。
struct BrushAlphaBuffer {
    int bx0 = 0;
    int by0 = 0;
    int bx1 = 0;
    int by1 = 0;
    std::vector<float> alpha;

    int width() const noexcept { return bx1 > bx0 ? (bx1 - bx0) : 0; }
    int height() const noexcept { return by1 > by0 ? (by1 - by0) : 0; }
    bool empty() const noexcept { return alpha.empty() || width() <= 0 || height() <= 0; }
    size_t memoryBytes() const noexcept { return alpha.size() * sizeof(float); }

    inline float sampleExact(int ix, int iy) const noexcept {
        if (ix < bx0 || ix >= bx1 || iy < by0 || iy >= by1 || alpha.empty()) return 0.0f;
        return alpha[static_cast<size_t>(iy - by0) * static_cast<size_t>(bx1 - bx0) +
                     static_cast<size_t>(ix - bx0)];
    }
};

// 自动蒙版锚点只读视图（由调用方预先或按需采样）。
struct PreparedBrushAnchorSlice {
    std::vector<float> localStorage;
    const float* data = nullptr;
    size_t count = 0u;
};

// CPU 单画笔组件解析结果：已缓存的前缀 + 少量未缓存后缀（通常为 0 或 1 笔）。
struct ResolvedCpuBrushComponent {
    std::shared_ptr<const BrushAlphaBuffer> prefix;
    std::vector<PreparedBrushStroke> suffix;
    int suffixBx0 = 0;
    int suffixBy0 = 0;
    int suffixBx1 = 0;
    int suffixBy1 = 0;
    bool hasSuffix = false;

    inline bool hasSuffixAt(int ix, int iy) const noexcept {
        return hasSuffix && ix >= suffixBx0 && ix < suffixBx1 && iy >= suffixBy0 && iy < suffixBy1;
    }
};

// 供测试断言的确定性缓存与工作量统计（不依赖机器快慢）。
struct LocalMaskBrushCacheStats {
    uint64_t prefixHits = 0u;
    uint64_t prefixMisses = 0u;
    uint64_t incrementalUpdates = 0u;
    uint64_t strokesRasterized = 0u;
    uint64_t exportBypasses = 0u;
    uint64_t evictions = 0u;
    size_t cachedBytes = 0u;
    size_t cachedEntries = 0u;
    size_t budgetBytes = 0u;
};

// CPU 路径默认缓存字节上限（全尺寸导出 > 8MP 时自动旁路不缓存）。
#if defined(__APPLE__) && TARGET_OS_IPHONE
inline constexpr size_t kDefaultCpuBrushPrefixCacheBytes = 32u * 1024u * 1024u;
#elif defined(__ANDROID__)
inline constexpr size_t kDefaultCpuBrushPrefixCacheBytes = 32u * 1024u * 1024u;
#else
inline constexpr size_t kDefaultCpuBrushPrefixCacheBytes = 128u * 1024u * 1024u;
#endif
inline constexpr size_t kCpuBrushPrefixMaxCachePixels = 8u * 1024u * 1024u;

// 共享的 IEEE-754 精确点-线段平方距离与羽化函数，确保 CPU 缓存路径与未缓存后缀逐比特一致（0 ULP）。
inline float evalBrushSegmentDist2Exact(float px, float py, const PreparedBrushSegment& seg) noexcept {
    const float tSeg = (seg.ab2 <= 1.0e-12f)
        ? 0.0f
        : std::clamp(((px - seg.ax) * seg.abx + (py - seg.ay) * seg.aby) / seg.ab2, 0.0f, 1.0f);
    const float dx = px - (seg.ax + tSeg * seg.abx);
    const float dy = py - (seg.ay + tSeg * seg.aby);
    return dx * dx + dy * dy;
}

inline float evalBrushPixelCoordU(const BrushGridKey& grid, int x) noexcept {
    return grid.roiOffsetX + ((static_cast<float>(x) + 0.5f) / static_cast<float>(grid.width)) * grid.roiScaleX;
}

inline float evalBrushPixelCoordV(const BrushGridKey& grid, int y) noexcept {
    return grid.roiOffsetY + ((static_cast<float>(y) + 0.5f) / static_cast<float>(grid.height)) * grid.roiScaleY;
}

PreparedBrushStroke prepareBrushStrokeGeometry(
    const BrushStroke& stroke,
    size_t pointStartOffset,
    const BrushGridKey& grid
);

bool layerReadsPixelColorCpu(const LocalMaskLayer& layer) noexcept;

std::vector<ResolvedCpuBrushComponent> prepareLayerBrushesCpu(
    const LocalMaskLayer& layer,
    const BrushGridKey& grid,
    size_t layerPointOffset
);

ResolvedCpuBrushComponent resolveCpuBrushComponent(
    const BrushMask& brush,
    const BrushGridKey& grid,
    size_t pointStartOffset,
    bool isTrailingComponent = true
);

// 清空全部 CPU 画笔前缀缓存（切照片与内存吃紧时调用）。
void clearLocalMaskBrushPrefixCache() noexcept;

// 测试与诊断接口（仅内部头，不暴露到 C ABI）。
LocalMaskBrushCacheStats getLocalMaskBrushCacheStats() noexcept;
void resetLocalMaskBrushCacheStats() noexcept;
void setLocalMaskBrushCacheEnabledForTesting(bool enabled) noexcept;
void setLocalMaskBrushCacheBudgetForTesting(size_t budgetBytes) noexcept;

} // namespace sony2fuji
