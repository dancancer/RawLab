#include "domain/effects/raster_mask_feather.h"

#include <algorithm>
#include <cmath>

namespace sony2fuji {
namespace {

constexpr int kPasses = 3;
constexpr float kSigmaPerUnit = 0.0003f;

// 扩展盒式模糊：两端各带一个权重为 edge 的像素，小半径时强度也能连续变化。
struct ExtendedBox {
    int radius = 0;
    float edge = 0.0f;
    float scale = 1.0f;

    explicit ExtendedBox(float sigma) {
        const float variance = sigma * sigma / static_cast<float>(kPasses);
        radius = static_cast<int>(0.5f * std::sqrt(12.0f * variance + 1.0f) - 0.5f);
        const float r = static_cast<float>(radius);
        edge = (2.0f * r + 1.0f) * (r * (r + 1.0f) - 3.0f * variance) / (6.0f * (variance - (r + 1.0f) * (r + 1.0f)));
        scale = 1.0f / (2.0f * r + 1.0f + 2.0f * edge);
    }
};

// 沿列方向处理，整行一起累加，便于编译器向量化。
void blurColumns(const std::vector<float>& in, std::vector<float>& out, size_t width, size_t height, const ExtendedBox& box) {
    const auto row = [&](std::ptrdiff_t y) {
        return in.data() + static_cast<size_t>(std::clamp<std::ptrdiff_t>(y, 0, static_cast<std::ptrdiff_t>(height) - 1)) * width;
    };
    std::vector<float> sum(width, 0.0f);
    for (int k = -box.radius; k <= box.radius; ++k) {
        const float* source = row(k);
        for (size_t x = 0; x < width; ++x) sum[x] += source[x];
    }
    for (size_t y = 0; y < height; ++y) {
        const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(y);
        const float* before = row(at - box.radius - 1);
        const float* after = row(at + box.radius + 1);
        const float* leaving = row(at - box.radius);
        float* target = out.data() + y * width;
        for (size_t x = 0; x < width; ++x) {
            target[x] = (sum[x] + box.edge * (before[x] + after[x])) * box.scale;
            sum[x] += after[x] - leaving[x];
        }
    }
}

void transpose(const std::vector<float>& in, std::vector<float>& out, size_t width, size_t height) {
    constexpr size_t block = 32;
    for (size_t top = 0; top < height; top += block) {
        for (size_t left = 0; left < width; left += block) {
            for (size_t y = top; y < std::min(top + block, height); ++y) {
                for (size_t x = left; x < std::min(left + block, width); ++x) out[x * height + y] = in[y * width + x];
            }
        }
    }
}

}

void featherRasterMask(std::vector<uint8_t>& pixels, uint32_t width, uint32_t height,
                       const RasterMaskRect& content, float feather) {
    if (!(feather > 0.0f)) return;
    const float sigma = std::min(feather, 100.0f) * kSigmaPerUnit * static_cast<float>(std::max(width, height));
    const ExtendedBox box(sigma);
    const size_t reach = static_cast<size_t>(kPasses * (box.radius + 1));
    const size_t x0 = content.x0 - std::min(content.x0, reach);
    const size_t y0 = content.y0 - std::min(content.y0, reach);
    const size_t w = std::min<size_t>(width, content.x1 + reach) - x0;
    const size_t h = std::min<size_t>(height, content.y1 + reach) - y0;

    std::vector<float> a(w * h), b(w * h);
    for (size_t y = 0; y < h; ++y) {
        const uint8_t* source = pixels.data() + (y + y0) * width + x0;
        std::copy_n(source, w, a.data() + y * w);
    }
    const auto blur = [&](size_t across, size_t along) {
        for (int pass = 0; pass < kPasses; ++pass) {
            blurColumns(a, b, across, along, box);
            a.swap(b);
        }
    };
    blur(w, h);
    transpose(a, b, w, h);
    a.swap(b);
    blur(h, w);
    transpose(a, b, h, w);
    for (size_t y = 0; y < h; ++y) {
        uint8_t* target = pixels.data() + (y + y0) * width + x0;
        const float* source = b.data() + y * w;
        for (size_t x = 0; x < w; ++x) target[x] = static_cast<uint8_t>(std::clamp(source[x], 0.0f, 255.0f) + 0.5f);
    }
}

}
