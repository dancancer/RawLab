#include "domain/effects/raster_mask_feather.h"

#include <algorithm>
#include <cmath>

namespace sony2fuji {
namespace {

constexpr int kPasses = 3;
constexpr float kSigmaPerUnit = 0.0003f;
constexpr float kMaxSigmaInPixels = 64.0f;  // 大于整张蒙版会用到的 2048 * 3%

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

// 每 step x step 个像素并成一个。照片外面不算没选中，所以贴着照片右边和下边的零头只按照片里的像素平均。
void shrink(RasterMaskImage& image, uint32_t step) {
    const uint32_t from[2]{image.gridWidth, image.gridHeight};
    uint32_t photoEnd[2];
    for (int axis = 0; axis < 2; ++axis) {
        photoEnd[axis] = static_cast<uint32_t>(std::max(
            static_cast<float>(from[axis]), std::round((1.0f - image.origin[axis]) * image.scale[axis])));
        image.scale[axis] /= static_cast<float>(step);
    }
    image.gridWidth = (from[0] + step - 1u) / step;
    image.gridHeight = (from[1] + step - 1u) / step;
    std::vector<uint32_t> sums(static_cast<size_t>(image.gridWidth) * image.gridHeight, 0u);
    for (size_t y = 0; y < from[1]; ++y) {
        uint32_t* row = sums.data() + y / step * image.gridWidth;
        for (size_t x = 0; x < from[0]; ++x) row[x / step] += image.pixels[y * from[0] + x];
    }
    image.pixels.resize(sums.size());
    for (uint32_t y = 0; y < image.gridHeight; ++y) {
        const uint32_t rows = std::min(step, photoEnd[1] - y * step);
        for (uint32_t x = 0; x < image.gridWidth; ++x) {
            const size_t at = static_cast<size_t>(y) * image.gridWidth + x;
            const float count = static_cast<float>(rows) * static_cast<float>(std::min(step, photoEnd[0] - x * step));
            image.pixels[at] = static_cast<uint8_t>(static_cast<float>(sums[at]) / count + 0.5f);
        }
    }
}

// 四周各补最多 reach 个 0；够到照片边时盖到边上，之后按最近像素延伸。
void padToPhoto(RasterMaskImage& image, uint32_t reach, RasterMaskRect& content) {
    const uint32_t from[2]{image.gridWidth, image.gridHeight};
    uint32_t before[2], to[2];
    for (int axis = 0; axis < 2; ++axis) {
        const float limit = static_cast<float>(reach), scale = image.scale[axis];
        const float room[2]{image.origin[axis] * scale,
                            std::max(0.0f, (1.0f - image.origin[axis]) * scale - static_cast<float>(from[axis]))};
        before[axis] = static_cast<uint32_t>(std::round(std::min(room[0], limit)));
        to[axis] = before[axis] + from[axis] + static_cast<uint32_t>(std::round(std::min(room[1], limit)));
        image.origin[axis] -= static_cast<float>(before[axis]) / scale;
        image.area[axis] = room[0] <= limit ? 0.0f : image.origin[axis];
        image.area[axis + 2] = room[1] <= limit ? 1.0f : image.origin[axis] + static_cast<float>(to[axis]) / scale;
    }
    if (to[0] == from[0] && to[1] == from[1]) return;
    std::vector<uint8_t> padded(static_cast<size_t>(to[0]) * to[1], uint8_t{0});
    for (size_t y = 0; y < from[1]; ++y) {
        std::copy_n(image.pixels.data() + y * from[0], from[0], padded.data() + (y + before[1]) * to[0] + before[0]);
    }
    image.pixels.swap(padded);
    image.gridWidth = to[0];
    image.gridHeight = to[1];
    content = {content.x0 + before[0], content.y0 + before[1], content.x1 + before[0], content.y1 + before[1]};
}

}

void featherRasterMask(RasterMaskImage& image, RasterMaskRect content) {
    if (!(image.feather > 0.0f)) return;
    const auto sigmaInPixels = [&] {
        return std::min(image.feather, 100.0f) * kSigmaPerUnit * std::round(std::max(image.scale[0], image.scale[1]));
    };
    // 只存一块的蒙版可以比整张蒙版的上限细很多，不先缩小，补的边和柔化就没有上限。
    const uint32_t step = static_cast<uint32_t>(std::ceil(sigmaInPixels() / kMaxSigmaInPixels));
    if (step > 1u) {
        shrink(image, step);
        content = {content.x0 / step, content.y0 / step, (content.x1 - 1u) / step + 1u, (content.y1 - 1u) / step + 1u};
    }
    const ExtendedBox box(sigmaInPixels());
    const size_t reach = static_cast<size_t>(kPasses * (box.radius + 1));
    padToPhoto(image, static_cast<uint32_t>(reach), content);
    const size_t width = image.gridWidth;
    const size_t x0 = content.x0 - std::min(content.x0, reach);
    const size_t y0 = content.y0 - std::min(content.y0, reach);
    const size_t w = std::min<size_t>(width, content.x1 + reach) - x0;
    const size_t h = std::min<size_t>(image.gridHeight, content.y1 + reach) - y0;

    std::vector<float> a(w * h), b(w * h);
    for (size_t y = 0; y < h; ++y) {
        const uint8_t* source = image.pixels.data() + (y + y0) * width + x0;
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
        uint8_t* target = image.pixels.data() + (y + y0) * width + x0;
        const float* source = b.data() + y * w;
        for (size_t x = 0; x < w; ++x) target[x] = static_cast<uint8_t>(std::clamp(source[x], 0.0f, 255.0f) + 0.5f);
    }
}

}
