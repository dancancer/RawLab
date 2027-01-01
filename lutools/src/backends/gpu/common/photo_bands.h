#pragma once

#include "sony2fuji/common.h"
#include "base/area_resample.h"
#include "backends/gpu/common/photo_gpu.h"
#include <algorithm>
#include <stdexcept>

namespace sony2fuji {

inline constexpr size_t kPhotoTileBytes = 16 * 1024 * 1024;
inline constexpr size_t kMetalDesktopBandBytes = 32 * 1024 * 1024;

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

class PhotoBands {
public:
    PhotoBands(uint32_t sourceWidth, uint32_t sourceHeight, uint32_t width, uint32_t height,
               size_t byteLimit, size_t dispatchLimit, bool areaDownscale = false)
        : sourceHeight_(sourceHeight), height_(height), limit_(byteLimit),
          sourceRowBytes_(size_t(sourceWidth) * sizeof(RGB)),
          scale_(height == 1 ? 0.f : float(sourceHeight - 1) / float(height - 1)),
          areaDownscale_(areaDownscale && sourceHeight > height) {
        const size_t outputRowBytes = size_t(width) * sizeof(RGB);
        if (!sourceWidth || !sourceHeight || !width || !height ||
            sourceRowBytes_ > limit_ / 2 || outputRowBytes > limit_ || width > dispatchLimit)
            throw GpuCapabilityLimitError("Image row exceeds compute limits");
        maxRows_ = static_cast<uint32_t>(std::min<size_t>(height, std::min(limit_ / outputRowBytes, dispatchLimit / width)));
    }

    PhotoBand at(uint32_t row, uint32_t halo = 0) const {
        auto rows = std::min(maxRows_, height_ - row);
        const uint32_t padBefore = 1u + halo;
        const uint32_t padAfter = 2u + halo;
        const uint32_t scaledStart = uint32_t(float(row) * scale_);
        const uint32_t first = areaDownscale_
            ? areaResizeSourceRowRange(row, 1u, sourceHeight_, height_, halo).first
            : (scaledStart > padBefore ? scaledStart - padBefore : 0u);
        auto lastRow = [&](uint32_t n) {
            return areaDownscale_
                ? areaResizeSourceRowRange(row, n, sourceHeight_, height_, halo).second
                : std::min(sourceHeight_ - 1, uint32_t(float(row + n - 1) * scale_) + padAfter);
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
    bool areaDownscale_ = false;
};

}
