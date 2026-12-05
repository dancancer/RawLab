#include "gpu/image_stats.h"
#include "core/parallel_pixels.h"

#include <array>
#include <cstddef>
#include <limits>
#include <mutex>
#include <utility>

namespace {

struct ImageLayout {
    const uint8_t* data = nullptr;
    size_t requiredBytes = 0;
    size_t pixelCount = 0;
    size_t maskBytes = 0;
    uint32_t channels = 0;
};

bool checkedMultiply(size_t left, size_t right, size_t& result) {
    if (left != 0 && right > std::numeric_limits<size_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

bool checkedAdd(size_t left, size_t right, size_t& result) {
    if (right > std::numeric_limits<size_t>::max() - left) {
        return false;
    }
    result = left + right;
    return true;
}

bool validateBuffer(const sony2fuji::PixelBufferView& buffer, ImageLayout& layout) {
    if (!buffer.data || buffer.width == 0 || buffer.height == 0) {
        return false;
    }

    if (buffer.format == sony2fuji::PixelBufferFormat::RGB8) {
        layout.channels = 3;
    } else if (buffer.format == sony2fuji::PixelBufferFormat::RGBA8 ||
               buffer.format == sony2fuji::PixelBufferFormat::BGRA8) {
        layout.channels = 4;
    } else {
        return false;
    }

    size_t widthBytes = 0;
    if (!checkedMultiply(static_cast<size_t>(buffer.width), layout.channels, widthBytes) ||
        buffer.strideBytes < widthBytes) {
        return false;
    }

    size_t lastRowOffset = 0;
    if (!checkedMultiply(static_cast<size_t>(buffer.height - 1),
                         static_cast<size_t>(buffer.strideBytes), lastRowOffset) ||
        !checkedAdd(lastRowOffset, widthBytes, layout.requiredBytes) ||
        layout.requiredBytes > buffer.sizeBytes) {
        return false;
    }

    if (!checkedMultiply(static_cast<size_t>(buffer.width),
                         static_cast<size_t>(buffer.height), layout.pixelCount) ||
        layout.pixelCount > std::numeric_limits<uint32_t>::max() ||
        !checkedMultiply(layout.pixelCount, 4, layout.maskBytes)) {
        return false;
    }

    layout.data = static_cast<const uint8_t*>(buffer.data);
    return true;
}

} // namespace

namespace sony2fuji {

bool computeImageStatsCPU(const PixelBufferView& buffer, ImageStats& output, bool includeClipping) {
    ImageLayout layout;
    if (!validateBuffer(buffer, layout)) {
        return false;
    }

    try {
        ImageStats result;
        if (includeClipping) result.clipping.assign(layout.maskBytes, 0);

        const bool bgra = buffer.format == PixelBufferFormat::BGRA8;
        auto processRow = [&](uint32_t y, std::array<uint32_t, 768>& hist,
                              uint32_t& highlights, uint32_t& shadows) {
            const uint8_t* row = layout.data +
                static_cast<size_t>(y) * static_cast<size_t>(buffer.strideBytes);
            uint8_t* maskRow = includeClipping
                ? result.clipping.data() + static_cast<size_t>(y) * buffer.width * 4
                : nullptr;
            for (uint32_t x = 0; x < buffer.width; ++x) {
                const size_t pixelOffset = static_cast<size_t>(x) * layout.channels;
                const uint8_t r = row[pixelOffset + (bgra ? 2 : 0)];
                const uint8_t g = row[pixelOffset + 1];
                const uint8_t b = row[pixelOffset + (bgra ? 0 : 2)];
                ++hist[r];
                ++hist[256 + g];
                ++hist[512 + b];

                if (r == 255 || g == 255 || b == 255) {
                    ++highlights;
                    if (maskRow) {
                        uint8_t* mask = maskRow + static_cast<size_t>(x) * 4;
                        mask[0] = 255;
                        mask[3] = 160;
                    }
                } else if (r == 0 && g == 0 && b == 0) {
                    ++shadows;
                    if (maskRow) {
                        uint8_t* mask = maskRow + static_cast<size_t>(x) * 4;
                        mask[1] = 130;
                        mask[2] = 255;
                        mask[3] = 160;
                    }
                }
            }
        };

        if (buffer.height <= static_cast<uint32_t>(std::numeric_limits<int>::max()) &&
            buffer.width <= static_cast<uint32_t>(std::numeric_limits<int>::max())) {
            std::mutex mergeMutex;
            parallelRowRanges(static_cast<int>(buffer.height), static_cast<int>(buffer.width),
                [&](int firstRow, int lastRow) {
                    std::array<uint32_t, 768> localHist{};
                    uint32_t localHighlights = 0;
                    uint32_t localShadows = 0;
                    for (int y = firstRow; y < lastRow; ++y) {
                        processRow(static_cast<uint32_t>(y), localHist, localHighlights, localShadows);
                    }
                    std::lock_guard<std::mutex> lock(mergeMutex);
                    for (size_t i = 0; i < 768; ++i) {
                        result.histogram[i] += localHist[i];
                    }
                    result.highlights += localHighlights;
                    result.shadows += localShadows;
                });
        } else {
            for (uint32_t y = 0; y < buffer.height; ++y) {
                processRow(y, result.histogram, result.highlights, result.shadows);
            }
        }

        output = std::move(result);
        return true;
    } catch (...) {
        return false;
    }
}

#if !defined(SONY2FUJI_ENABLE_METAL)
bool computeImageStatsMetal(const PixelBufferView&, ImageStats&, bool) {
    return false;
}

bool computeImageStatsMetalResident(void*, void*, uint32_t, uint32_t, bool, ImageStats&) {
    return false;
}

bool encodeImageStatsMetalTexture(void*, void*, void*, uint32_t, uint32_t, bool, MetalImageStatsJob&) {
    return false;
}

bool readImageStatsMetalJob(const MetalImageStatsJob&, ImageStats&) {
    return false;
}
#endif

} // namespace sony2fuji
