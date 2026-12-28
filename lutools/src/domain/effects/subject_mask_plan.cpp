#include "domain/effects/subject_mask_plan.h"

#include "base/sha256.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <iterator>
#include <utility>

namespace sony2fuji::subject {
namespace {

constexpr float kBoxMargin = 0.25f;
constexpr float kMean[3] = {0.485f, 0.456f, 0.406f};
constexpr float kStd[3] = {0.229f, 0.224f, 0.225f};
constexpr double kWeightOne = 4194304.0;
// Vision 把 512×512 的蒙版放大到照片大小，途中把图外当成 0。全选时，图外一格和第 0、1、2 格的中心剩下这么多，
// 相邻两格之间是直线；macOS 27 上换了 6 种边长，误差都不到 0.0011。
constexpr double kVisionGrid = 512.0, kVisionLeft[] = {0.0, 0.766, 0.9847, 1.0};

// Swift 的 "\(Double)"：能还原原值的最短写法，整数带 ".0"；小于 0.0001 或大于 2^53 时用指数，如 1e-05。
std::string swiftText(double value) {
    if (!std::isfinite(value)) return std::isnan(value) ? "nan" : value > 0.0 ? "inf" : "-inf";
    const double size = std::abs(value);
    const bool exponent = size > 0x1p53 || (size < 1e-4 && size != 0.0);
    char text[32];
    std::string out(text, std::to_chars(text, std::end(text), value,
                                        exponent ? std::chars_format::scientific : std::chars_format::fixed).ptr);
    if (!exponent && out.find('.') == std::string::npos) out += ".0";
    return out;
}

// 三角滤波：缩小时按比例加宽（抗锯齿），放大时就是双线性，与导出模型时用的 Pillow BILINEAR 相同。
struct Axis {
    int taps = 0;
    std::vector<int> first;
    std::vector<double> weights;  // 每个目标像素 taps 个
};

// 目标的 [0, count) 对应来源的 [start, start + count * step)。
Axis triangleAxis(double start, double step, int count, int sourceSize) {
    const double support = std::max(1.0, step);
    Axis axis;
    axis.taps = std::min(sourceSize, static_cast<int>(std::ceil(support)) * 2 + 1);
    axis.first.resize(static_cast<size_t>(count));
    axis.weights.assign(static_cast<size_t>(count) * axis.taps, 0.0);
    for (int i = 0; i < count; ++i) {
        const double center = start + (i + 0.5) * step;
        const int low = std::clamp(static_cast<int>(std::floor(center - support + 0.5)), 0, sourceSize - axis.taps);
        double* row = &axis.weights[static_cast<size_t>(i) * axis.taps];
        double sum = 0.0;
        for (int t = 0; t < axis.taps; ++t) {
            const double weight = std::max(0.0, 1.0 - std::abs((low + t + 0.5 - center) / support));
            row[t] = weight;
            sum += weight;
        }
        if (sum <= 0.0) {
            // 中心落在来源之外（框贴着图边时的舍入），取最近的一个像素。
            row[center < low + axis.taps * 0.5 ? 0 : axis.taps - 1] = 1.0;
            sum = 1.0;
        }
        // 权重取 22 位定点，与 Pillow 相同；否则恰好 .5 的和会取整到另一边。
        for (int t = 0; t < axis.taps; ++t) row[t] = std::round(row[t] / sum * kWeightOne) / kWeightOne;
        axis.first[static_cast<size_t>(i)] = low;
    }
    return axis;
}

// load(y, x) 读一个来源像素，store(y, x, value) 写一个结果。先横后竖，每一步的结果都经过 settle；
// 中间只留竖向需要的行。
template <typename Load, typename Settle, typename Store>
void resample(const Axis& horizontal, const Axis& vertical, Load load, Settle settle, Store store) {
    const int width = static_cast<int>(horizontal.first.size());
    const int height = static_cast<int>(vertical.first.size());
    const int kept = vertical.taps;
    std::vector<float> rows(static_cast<size_t>(kept) * width);
    int ready = 0;  // 已经横向处理过的来源行数（上界）
    for (int y = 0; y < height; ++y) {
        const int first = vertical.first[static_cast<size_t>(y)];
        for (int sy = std::max(ready, first); sy < first + kept; ++sy) {
            float* row = &rows[static_cast<size_t>(sy % kept) * width];
            for (int x = 0; x < width; ++x) {
                const double* weights = &horizontal.weights[static_cast<size_t>(x) * horizontal.taps];
                const int sx = horizontal.first[static_cast<size_t>(x)];
                double sum = 0.0;
                for (int t = 0; t < horizontal.taps; ++t) sum += weights[t] * load(sy, sx + t);
                row[x] = settle(sum);
            }
        }
        ready = std::max(ready, first + kept);
        const double* weights = &vertical.weights[static_cast<size_t>(y) * kept];
        for (int x = 0; x < width; ++x) {
            double sum = 0.0;
            for (int t = 0; t < kept; ++t) sum += weights[t] * rows[static_cast<size_t>((first + t) % kept) * width + x];
            store(y, x, settle(sum));
        }
    }
}

// 中心落在 [from, to) 里的像素。
struct PixelRange {
    int first, count;
    PixelRange(double from, double to, uint32_t size)
        : first(std::clamp(static_cast<int>(std::ceil(from * size - 0.5)), 0, static_cast<int>(size))),
          count(std::clamp(static_cast<int>(std::ceil(to * size - 0.5)), first, static_cast<int>(size)) - first) {}
};

}

LevelChoice chooseLevel(Level highest, const LevelSet& installed, std::optional<uint64_t> available) noexcept {
    for (int index = static_cast<int>(highest); index >= 0; --index) {
        const auto level = static_cast<Level>(index);
        if (available && *available < spec(level).peakBytes) continue;
        const bool present = installed[static_cast<size_t>(index)];
        return {present ? LevelChoice::Kind::Run : LevelChoice::Kind::ModelMissing, level};
    }
    return {};
}

bool Box::valid() const noexcept {
    // 写成肯定形式，NaN 也会被拒绝。
    return x0 >= 0.0f && y0 >= 0.0f && x1 <= 1.0f && y1 <= 1.0f && x0 < x1 && y0 < y1;
}

Crop cropFor(uint32_t width, uint32_t height, const std::optional<Box>& box) noexcept {
    if (!box) return {0, 0, width, height};
    const auto axis = [](float from, float to, uint32_t size) {
        const float margin = (to - from) * kBoxMargin;
        const auto low = static_cast<uint32_t>(std::floor(std::max(0.0f, from - margin) * size));
        const auto high = static_cast<uint32_t>(std::ceil(std::min(1.0f, to + margin) * size));
        const uint32_t start = std::min(low, size - 1u);
        return std::pair<uint32_t, uint32_t>{start, std::max(start + 1u, std::min(high, size)) - start};
    };
    const auto [x, w] = axis(box->x0, box->x1, width);
    const auto [y, h] = axis(box->y0, box->y1, height);
    return {x, y, w, h};
}

void fillNetworkInput(const Picture& picture, const Crop& crop, int size, float* out) {
    const Axis horizontal = triangleAxis(0.0, static_cast<double>(crop.width) / size, size, static_cast<int>(crop.width));
    const Axis vertical = triangleAxis(0.0, static_cast<double>(crop.height) / size, size, static_cast<int>(crop.height));
    const uint8_t* origin = picture.pixels + crop.y * picture.rowBytes + static_cast<size_t>(crop.x) * picture.channels;
    for (int c = 0; c < 3; ++c) {
        const uint8_t* plane = origin + (picture.bgr ? 2 - c : c);
        float* target = out + static_cast<size_t>(c) * size * size;
        resample(horizontal, vertical,
            [&](int y, int x) {
                return static_cast<float>(plane[y * picture.rowBytes + static_cast<size_t>(x) * picture.channels]);
            },
            // 训练时用的是 8 位图，横竖两步各取整一次。这里必须一样：输入差 1 级，拿不准的物体就可能整个选上或漏掉。
            [](double value) { return static_cast<float>(std::floor(value + 0.5)); },
            [&](int y, int x, float value) {
                target[static_cast<size_t>(y) * size + x] = (value / 255.0f - kMean[c]) / kStd[c];
            });
    }
}

MaskPixels maskFromNetwork(const float* network, int size, uint32_t pictureWidth, uint32_t pictureHeight,
                           const Crop& crop, const std::optional<Box>& box, uint32_t longEdge) {
    const double scale = std::min(1.0, static_cast<double>(longEdge) / std::max(pictureWidth, pictureHeight));
    MaskPixels mask;
    mask.width = std::max(1u, static_cast<uint32_t>(std::lround(pictureWidth * scale)));
    mask.height = std::max(1u, static_cast<uint32_t>(std::lround(pictureHeight * scale)));
    mask.values.assign(static_cast<size_t>(mask.width) * mask.height, 0);

    const Box area = box.value_or(Box{});
    const PixelRange columns(area.x0, area.x1, mask.width);
    const PixelRange rows(area.y0, area.y1, mask.height);
    if (columns.count == 0 || rows.count == 0) return mask;
    // 蒙版像素 -> 原图像素 -> 裁剪区里的位置 -> 模型输出像素
    const auto axis = [size](const PixelRange& range, uint32_t maskSize, uint32_t pictureSize, uint32_t cropStart, uint32_t cropSize) {
        const double step = static_cast<double>(pictureSize) / maskSize * size / cropSize;
        return triangleAxis(range.first * step - static_cast<double>(cropStart) * size / cropSize, step, range.count, size);
    };
    resample(axis(columns, mask.width, pictureWidth, crop.x, crop.width), axis(rows, mask.height, pictureHeight, crop.y, crop.height),
        [&](int y, int x) { return network[static_cast<size_t>(y) * size + x]; },
        [](double value) { return static_cast<float>(value); },
        [&](int y, int x, float value) {
            mask.values[static_cast<size_t>(y + rows.first) * mask.width + (x + columns.first)] =
                static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
        });
    return mask;
}

bool hasSubject(const MaskPixels& mask) noexcept {
    return std::any_of(mask.values.begin(), mask.values.end(), [](uint8_t value) { return value >= 128; });
}

void restoreVisionBorder(float* mask, uint32_t width, uint32_t height, size_t rowBytes) {
    const auto gains = [](uint32_t size) {
        std::vector<float> gain(size, 1.0f);
        for (uint32_t i = 0; i < size; ++i) {
            const double at = (std::min(i, size - 1u - i) + 0.5) / size * kVisionGrid + 0.5;  // 从图外那一格的中心数起
            const auto cell = static_cast<size_t>(at);
            if (cell + 1u < std::size(kVisionLeft)) gain[i] = static_cast<float>(1.0 / (kVisionLeft[cell] + (kVisionLeft[cell + 1u] - kVisionLeft[cell]) * (at - cell)));
        }
        return gain;
    };
    const std::vector<float> columns = gains(width), rows = gains(height);
    for (uint32_t y = 0; y < height; ++y) {
        auto* row = reinterpret_cast<float*>(reinterpret_cast<char*>(mask) + y * rowBytes);
        for (uint32_t x = 0; x < width; ++x) row[x] = std::min(1.0f, row[x] * (columns[x] * rows[y]));
    }
}

std::string lensMark(bool distortionActive, bool autoCrop, const std::string& profileId, std::optional<double> focal,
                     std::optional<double> cropFactor) {
    if (!distortionActive) return ";lens=off";
    const std::string settings = std::string(autoCrop ? "true" : "false") + "\n" + profileId + "\n" +
                                 (focal ? swiftText(*focal) : "") + "\n" + (cropFactor ? swiftText(*cropFactor) : "");
    return ";lens=" + hash::sha256Bytes(settings.data(), settings.size()).substr(0, 8);
}

}
