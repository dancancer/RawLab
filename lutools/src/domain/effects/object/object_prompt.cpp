#include "domain/effects/object/object_prompt.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace sony2fuji::object {
namespace {

using subject::Box;
using subject::Crop;

constexpr size_t kLogits = static_cast<size_t>(kLogitSize) * kLogitSize;
constexpr float kBoxGrowth = 0.03f;     // 贴着画的框容易切掉一点边
constexpr float kLogitLimit = 32.0f;    // 训练时喂回去的原始值就夹在这个范围
constexpr float kStableRatio = 0.7f;
constexpr double kCropMargin = 0.12;
constexpr double kCropRatio = 2.0;
constexpr double kCropTrim = 0.002;     // 每边不管最外面千分之二的像素，免得零星碎块把裁切撑大
constexpr uint32_t kCropMinPixels = 50;

Box grown(const Box& box) noexcept {
    const float dx = kBoxGrowth * (box.x1 - box.x0), dy = kBoxGrowth * (box.y1 - box.y0);
    return {std::max(0.0f, box.x0 - dx), std::max(0.0f, box.y0 - dy), std::min(1.0f, box.x1 + dx), std::min(1.0f, box.y1 + dy)};
}

void putPoint(Question& question, size_t slot, float x, float y, float label) noexcept {
    question.points[slot * 2] = x * kNetworkSize;
    question.points[slot * 2 + 1] = y * kNetworkSize;
    question.labels[slot] = label;
}

void putBox(Question& question, const Box& box) noexcept {
    putPoint(question, 0, box.x0, box.y0, 2.0f);
    putPoint(question, 1, box.x1, box.y1, 3.0f);
}

void limitMask(Question& question) noexcept {
    for (float& logit : question.mask) logit = std::clamp(logit, -kLogitLimit, kLogitLimit);
}

// 每行、每列选中了多少个照片像素。
struct Histogram {
    std::vector<uint32_t> columns, rows;
    uint32_t total = 0;

    Histogram(const float* logits, uint32_t width, uint32_t height) : columns(width, 0u), rows(height, 0u) {
        LogitRows source(logits, {0, 0, width, height}, width, height, static_cast<int>(width), static_cast<int>(height));
        for (uint32_t y = 0; y < height; ++y) {
            const float* row = source.row(static_cast<int>(y));
            uint32_t count = 0;
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t selected = row[x] > 0.0f ? 1u : 0u;
                columns[x] += selected;
                count += selected;
            }
            rows[y] = count;
            total += count;
        }
    }
};

// 把一条边上的选中像素从小到大排好，第 rank 个在哪里；rank 不是整数时取两个之间。
double positionAt(const std::vector<uint32_t>& counts, double rank) noexcept {
    const auto at = [&counts](double index) {
        double passed = 0.0;
        for (size_t i = 0; i < counts.size(); ++i) {
            passed += counts[i];
            if (passed > index) return static_cast<double>(i);
        }
        return static_cast<double>(counts.size()) - 1.0;
    };
    const double low = std::floor(rank);
    const double from = at(low);
    return from + (at(low + 1.0) - from) * (rank - low);
}

// 什么都没选中时左右、上下是反的，和别的框合并后就只剩别的框。
Box selectedBox(const Histogram& selected) noexcept {
    const auto edges = [](const std::vector<uint32_t>& counts) {
        const auto used = [](uint32_t count) { return count != 0u; };
        const auto first = std::find_if(counts.begin(), counts.end(), used);
        const auto last = std::find_if(counts.rbegin(), counts.rend(), used).base();
        const float size = static_cast<float>(counts.size());
        return std::pair<float, float>{(first - counts.begin()) / size, (last - counts.begin()) / size};
    };
    const auto [x0, x1] = edges(selected.columns);
    const auto [y0, y1] = edges(selected.rows);
    return {x0, y0, x1, y1};
}

}

bool valid(const Prompt& prompt) noexcept {
    if (prompt.box && !prompt.box->valid()) return false;
    if (prompt.points.size() > kMaxPoints) return false;
    // 写成肯定形式，NaN 也会被拒绝。
    const bool inside = std::all_of(prompt.points.begin(), prompt.points.end(), [](const Point& point) {
        return point.x >= 0.0f && point.x <= 1.0f && point.y >= 0.0f && point.y <= 1.0f;
    });
    return inside && (prompt.box || std::any_of(prompt.points.begin(), prompt.points.end(), [](const Point& point) { return point.add; }));
}

Prompt askingOrder(Prompt prompt) {
    if (prompt.box) return prompt;
    const auto first = std::find_if(prompt.points.begin(), prompt.points.end(), [](const Point& point) { return point.add; });
    if (first != prompt.points.end()) std::rotate(prompt.points.begin(), first, first + 1);
    return prompt;
}

Question ask(const Prompt& prompt, size_t count, const float* previous, uint32_t pictureWidth, uint32_t pictureHeight) {
    Question question;
    question.labels.fill(-1.0f);
    question.firstClick = !prompt.box && count == 1;
    std::optional<Box> box = prompt.box;
    if (!box && previous) box = selectedBox(Histogram(previous, pictureWidth, pictureHeight));
    if (!question.firstClick) {
        // 点在框外时模型不太听话，所以框要包住每个“加”的点（连同它所在的像素）。
        for (size_t i = 0; i < count; ++i) {
            const Point& point = prompt.points[i];
            if (!point.add) continue;
            const Box pixel{point.x, point.y, std::min(1.0f, point.x + 1.0f / pictureWidth), std::min(1.0f, point.y + 1.0f / pictureHeight)};
            box = !box ? pixel : Box{std::min(box->x0, pixel.x0), std::min(box->y0, pixel.y0), std::max(box->x1, pixel.x1), std::max(box->y1, pixel.y1)};
        }
    }
    if (box) putBox(question, grown(*box));
    const size_t first = box ? 2 : 0;
    for (size_t i = 0; i < count; ++i) putPoint(question, first + i, prompt.points[i].x, prompt.points[i].y, prompt.points[i].add ? 1.0f : 0.0f);
    if (previous) {
        question.mask.assign(previous, previous + kLogits);
        limitMask(question);
    }
    return question;
}

int pickCandidate(const float* masks, const float* quality, bool firstClick) noexcept {
    const auto countAbove = [masks](int candidate, float value) {
        const float* mask = masks + static_cast<size_t>(candidate) * kLogits;
        return static_cast<double>(std::count_if(mask, mask + kLogits, [value](float logit) { return logit > value; }));
    };
    const int best = static_cast<int>(std::max_element(quality + 1, quality + kCandidates) - quality);
    if (!firstClick) {
        const double around = countAbove(0, -0.05f);
        return around == 0.0 || countAbove(0, 0.05f) / around >= 0.98 ? 0 : best;
    }
    // 一个点分不清是部分还是整体：边缘稳定的里面取最大的，比模型的自评更常猜对。
    int largest = 0;
    double largestArea = -1.0;
    for (int candidate = 1; candidate < kCandidates; ++candidate) {
        if (countAbove(candidate, 1.0f) <= kStableRatio * std::max(1.0, countAbove(candidate, -1.0f))) continue;
        const double area = countAbove(candidate, 0.0f);
        if (area > largestArea) {
            largest = candidate;
            largestArea = area;
        }
    }
    return largest > 0 ? largest : best;
}

std::optional<Crop> cropAround(const float* logits, uint32_t pictureWidth, uint32_t pictureHeight) {
    const Histogram selected(logits, pictureWidth, pictureHeight);
    if (selected.total < kCropMinPixels) return std::nullopt;
    const double last = selected.total - 1.0;
    const double x0 = positionAt(selected.columns, last * kCropTrim), x1 = positionAt(selected.columns, last * (1.0 - kCropTrim)) + 1.0;
    const double y0 = positionAt(selected.rows, last * kCropTrim), y1 = positionAt(selected.rows, last * (1.0 - kCropTrim)) + 1.0;
    const double margin = 2.0 * kCropMargin * std::max(x1 - x0, y1 - y0);
    const double wide = x1 - x0 + margin, tall = y1 - y0 + margin;
    const auto axis = [](double center, double length, uint32_t size) {
        const auto start = static_cast<uint32_t>(std::max(0.0, center - length / 2.0));
        const auto end = static_cast<uint32_t>(std::min(static_cast<double>(size), center + length / 2.0 + 1.0));
        return std::pair<uint32_t, uint32_t>{start, end - start};
    };
    const auto [x, width] = axis((x0 + x1) / 2.0, std::max(wide, tall / kCropRatio), pictureWidth);
    const auto [y, height] = axis((y0 + y1) / 2.0, std::max(tall, wide / kCropRatio), pictureHeight);
    return Crop{x, y, width, height};
}

Question askInCrop(const float* logits, const Crop& crop, uint32_t pictureWidth, uint32_t pictureHeight) {
    Question question;
    question.labels.fill(-1.0f);
    const Box box = selectedBox(Histogram(logits, pictureWidth, pictureHeight));
    const auto moved = [](float at, uint32_t size, uint32_t start, uint32_t length) {
        return std::clamp((at * size - start) / length, 0.0f, 1.0f);
    };
    putBox(question, {moved(box.x0, pictureWidth, crop.x, crop.width), moved(box.y0, pictureHeight, crop.y, crop.height),
                      moved(box.x1, pictureWidth, crop.x, crop.width), moved(box.y1, pictureHeight, crop.y, crop.height)});
    LogitRows rows(logits, crop, pictureWidth, pictureHeight, kLogitSize, kLogitSize);
    for (int y = 0; y < kLogitSize; ++y) {
        const float* row = rows.row(y);
        question.mask.insert(question.mask.end(), row, row + kLogitSize);
    }
    limitMask(question);
    return question;
}

LogitRows::LogitRows(const float* logits, const Crop& area, uint32_t pictureWidth, uint32_t pictureHeight, int columns, int rows)
    : logits_(logits),
      top_(static_cast<double>(area.y) * kLogitSize / pictureHeight),
      stepY_(static_cast<double>(area.height) * kLogitSize / pictureHeight / rows),
      left_(static_cast<size_t>(columns)),
      right_(static_cast<size_t>(columns)),
      blended_(static_cast<size_t>(columns)) {
    lines_[0].resize(static_cast<size_t>(columns));
    lines_[1].resize(static_cast<size_t>(columns));
    const double start = static_cast<double>(area.x) * kLogitSize / pictureWidth;
    const double step = static_cast<double>(area.width) * kLogitSize / pictureWidth / columns;
    for (size_t x = 0; x < left_.size(); ++x) {
        const double at = std::clamp(start + (x + 0.5) * step - 0.5, 0.0, kLogitSize - 1.0);
        left_[x] = std::min(static_cast<int>(at), kLogitSize - 2);
        right_[x] = static_cast<float>(at - left_[x]);
    }
}

const float* LogitRows::stretched(int line) {
    std::vector<float>& out = lines_[line & 1];
    if (held_[line & 1] != line) {
        held_[line & 1] = line;
        const float* source = logits_ + static_cast<size_t>(line) * kLogitSize;
        for (size_t x = 0; x < out.size(); ++x) out[x] = source[left_[x]] + (source[left_[x] + 1] - source[left_[x]]) * right_[x];
    }
    return out.data();
}

const float* LogitRows::row(int y) {
    const double at = std::clamp(top_ + (y + 0.5) * stepY_ - 0.5, 0.0, kLogitSize - 1.0);
    const int line = std::min(static_cast<int>(at), kLogitSize - 2);
    const float below = static_cast<float>(at - line);
    const float* upper = stretched(line);
    const float* lower = stretched(line + 1);
    for (size_t x = 0; x < blended_.size(); ++x) blended_[x] = upper[x] + (lower[x] - upper[x]) * below;
    return blended_.data();
}

}
