#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace sony2fuji::chroma_gpu {

inline constexpr size_t kGuidedFloatsPerPixel = 17u;
inline constexpr size_t kGuidedTargetBytes = size_t(16u) << 20;
inline constexpr uint32_t kGuidedMinStepRows = 32u;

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
    uint32_t outY0 = 0;
    uint32_t outRows = 0;
    uint32_t srcY0 = 0;
    uint32_t srcRows = 0;
};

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

}
