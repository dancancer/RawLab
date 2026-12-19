#include "base/hdr_sdr_bridge.h"

#include "base/geometry_types.h"
#include "base/parallel_pixels.h"
#include "base/scene_exposure.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <utility>

namespace sony2fuji {
namespace {

inline float luminance(const RGB& p) noexcept {
    return .2126f * p.r + .7152f * p.g + .0722f * p.b;
}

} // namespace

RGB cameraSdrPixel(const RGB& pixel) noexcept {
    const float y = luminance(pixel);
    if (y <= 0.0f) {
        return {0.0f, 0.0f, 0.0f};
    }
    const float mapped = neutralDisplayLinear(y);
    const float highest = std::max({pixel.r, pixel.g, pixel.b});
    const float lowest = std::min({pixel.r, pixel.g, pixel.b});
    // Reduce chroma about mapped luminance only as far as sRGB requires.
    float chroma = mapped / y;
    if (highest > y) {
        chroma = std::min(chroma, (1.0f - mapped) / (highest - y));
    }
    if (lowest < y) {
        chroma = std::min(chroma, mapped / (y - lowest));
    }
    auto component = [&](float value) { return std::clamp(mapped + (value - y) * chroma, 0.0f, 1.0f); };
    return {component(pixel.r), component(pixel.g), component(pixel.b)};
}

void deriveCameraSdrPixels(const RGB* hdr, RGB* sdr, size_t count) {
    if (!count) return;
    parallelPixelRanges(count, [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            sdr[i] = cameraSdrPixel(hdr[i]);
        }
    });
}

void deriveCameraSdrInPlace(ImageData& image) {
    deriveCameraSdrPixels(image.pixels.data(), image.pixels.data(), image.pixels.size());
}

ImageData materializeCameraSdr(const ImageData& hdr) {
    ImageData sdr(hdr.width, hdr.height);
    deriveCameraSdrPixels(hdr.pixels.data(), sdr.pixels.data(), hdr.pixels.size());
    return sdr;
}

RGB hdrRelativeWhiteBalance(float temperature, float tint) {
    if (temperature == 6500 && tint == 0) return {1, 1, 1};
    const float mired = 1 - 6500 / temperature;
    RGB gain{std::exp2(.5f * mired), std::exp2(-tint / 600), std::exp2(-.5f * mired)};
    const float y = luminance(gain);
    return {gain.r / y, gain.g / y, gain.b / y};
}

std::pair<int, int> hdrResizeSize(int width, int height, uint32_t longEdge) {
    if (width <= 0 || height <= 0 || longEdge > 65535) throw std::invalid_argument("Invalid HDR resize size");
    const int edge = std::max(width, height);
    if (!longEdge || longEdge >= uint32_t(edge)) return {width, height};
    const double scale = double(longEdge) / edge;
    return {std::max(1, int(std::lround(width * scale))), std::max(1, int(std::lround(height * scale)))};
}

bool applyExifOrientation(ImageData& image, uint32_t orientation) {
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return false;
    }
    if (orientation <= 1 || orientation > 8) {
        return orientation <= 1;
    }
    try {
        const int srcW = image.width;
        const int srcH = image.height;
        const bool swapped = orientation >= 5;
        const int dstW = swapped ? srcH : srcW;
        const int dstH = swapped ? srcW : srcH;
        ImageData result(dstW, dstH);
        const RGB* src = image.pixels.data();
        RGB* dst = result.pixels.data();
        parallelRowRanges(dstH, dstW, [&](int firstRow, int lastRow) {
            for (int dy = firstRow; dy < lastRow; ++dy) {
                RGB* outRow = dst + static_cast<size_t>(dy) * dstW;
                switch (orientation) {
                    case 2:
                        for (int dx = 0; dx < dstW; ++dx)
                            outRow[dx] = src[static_cast<size_t>(dy) * srcW + (srcW - 1 - dx)];
                        break;
                    case 3:
                        for (int dx = 0; dx < dstW; ++dx)
                            outRow[dx] = src[static_cast<size_t>(srcH - 1 - dy) * srcW + (srcW - 1 - dx)];
                        break;
                    case 4:
                        std::copy_n(src + static_cast<size_t>(srcH - 1 - dy) * srcW, dstW, outRow);
                        break;
                    case 5:
                        for (int dx = 0; dx < dstW; ++dx)
                            outRow[dx] = src[static_cast<size_t>(dx) * srcW + dy];
                        break;
                    case 6:
                        for (int dx = 0; dx < dstW; ++dx)
                            outRow[dx] = src[static_cast<size_t>(srcH - 1 - dx) * srcW + dy];
                        break;
                    case 7:
                        for (int dx = 0; dx < dstW; ++dx)
                            outRow[dx] = src[static_cast<size_t>(srcH - 1 - dx) * srcW + (srcW - 1 - dy)];
                        break;
                    case 8:
                        for (int dx = 0; dx < dstW; ++dx)
                            outRow[dx] = src[static_cast<size_t>(dx) * srcW + (srcW - 1 - dy)];
                        break;
                    default:
                        break;
                }
            }
        });
        image = std::move(result);
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

} // namespace sony2fuji
