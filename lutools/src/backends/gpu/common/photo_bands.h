#pragma once

#include "sony2fuji/common.h"
#include "backends/gpu/common/photo_gpu.h"
#include <algorithm>
#include <stdexcept>

namespace sony2fuji {

inline constexpr size_t kPhotoTileBytes = 16 * 1024 * 1024;
inline constexpr size_t kMetalDesktopBandBytes = 32 * 1024 * 1024;

// 分带工作缓冲上限与整幅常驻预算解耦：桌面 Metal 在 100 MP+ 图片上不再按 1 GiB/缓冲
// 分配最多 6 个分带缓冲（最高 6 GiB）。实测 GFX100S/IQ4 上 32 MiB 处于速度-内存拐点（最多 192 MiB，
// 16 MiB 在 151 MP 上因 halo 重算慢约 11%）；超宽单行或大 halo 时仅抬高到可容纳一行及 halo。
inline constexpr size_t metalSdrBandBytes(
    size_t residentBudgetBytes,
    size_t maxRowBytes,
    uint32_t haloRows,
    size_t targetBandBytes = kMetalDesktopBandBytes
) noexcept {
    if (residentBudgetBytes == 0) return 0;
    const size_t minRows = static_cast<size_t>(haloRows) * 2u + 4u;
    size_t requiredBytes = targetBandBytes;
    if (maxRowBytes > 0) {
        const size_t rowNeed = (minRows > residentBudgetBytes / maxRowBytes)
            ? residentBudgetBytes
            : minRows * maxRowBytes;
        requiredBytes = std::max(requiredBytes, rowNeed);
    }
    return std::min(residentBudgetBytes, requiredBytes);
}

struct PhotoBand {
    uint32_t rows, first, last;
};

// GLES 和 D3D11 共用输出分带与双线性采样 halo 决策；尺寸始终为整图坐标。
class PhotoBands {
public:
    PhotoBands(uint32_t sourceWidth, uint32_t sourceHeight, uint32_t width, uint32_t height,
               size_t byteLimit, size_t dispatchLimit)
        : sourceHeight_(sourceHeight), height_(height), limit_(byteLimit),
          sourceRowBytes_(size_t(sourceWidth) * sizeof(RGB)),
          scale_(height == 1 ? 0.f : float(sourceHeight - 1) / float(height - 1)) {
        const size_t outputRowBytes = size_t(width) * sizeof(RGB);
        if (!sourceWidth || !sourceHeight || !width || !height ||
            sourceRowBytes_ > limit_ / 2 || outputRowBytes > limit_ || width > dispatchLimit)
            throw GpuCapabilityLimitError("Image row exceeds compute limits");
        maxRows_ = static_cast<uint32_t>(std::min<size_t>(height, std::min(limit_ / outputRowBytes, dispatchLimit / width)));
    }

    PhotoBand at(uint32_t row, uint32_t halo = 0) const {
        auto rows = std::min(maxRows_, height_ - row);
        // 两边各多读一行，覆盖 CPU/GPU 浮点舍入在双线性采样边界上的差异；空间滤波另加 halo 行。
        const uint32_t padBefore = 1u + halo;
        const uint32_t padAfter = 2u + halo;
        const uint32_t scaledStart = uint32_t(float(row) * scale_);
        const uint32_t first = scaledStart > padBefore ? scaledStart - padBefore : 0u;
        auto lastRow = [&](uint32_t n) {
            return std::min(sourceHeight_ - 1, uint32_t(float(row + n - 1) * scale_) + padAfter);
        };
        while (rows > 1 && size_t(lastRow(rows) - first + 1) * sourceRowBytes_ > limit_) rows = (rows + 1) / 2;
        const auto last = lastRow(rows);
        if (size_t(last - first + 1) * sourceRowBytes_ > limit_)
            throw GpuCapabilityLimitError("Source halo exceeds the bounded upload budget");
        return {rows, first, last};
    }

private:
    uint32_t sourceHeight_, height_, maxRows_;
    size_t limit_, sourceRowBytes_;
    float scale_;
};

} // namespace sony2fuji
