#pragma once

#include "domain/effects/subject_mask_plan.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// 选择物体：用户的框和点怎样变成模型的输入，模型给的几张候选取哪一张，修边缘时裁哪一块。
// 这里不碰模型和显卡。没有写明的坐标都是蒙版坐标 0..1，左上原点。
namespace sony2fuji::object {

inline constexpr int kNetworkSize = 1024;   // 照片不保持比例，缩成这么大的正方形再给模型看
inline constexpr int kLogitSize = 256;      // 模型输出的边长，每个数大于 0 算选中，下面都叫“原始值”
inline constexpr int kCandidates = 4;       // 模型一次给 4 张：0 号是综合的，1–3 号从部分到整体
inline constexpr size_t kPromptSlots = 32;  // 框占 2 个
inline constexpr size_t kMaxPoints = 30;

struct Point {
    float x = 0.0f, y = 0.0f;
    bool add = true;  // false 表示去掉
};
struct Prompt {
    std::optional<subject::Box> box;  // 用户画的原样，放大在这里做
    std::vector<Point> points;        // 按放下的顺序
};

// 只有“去”的点时，模型会选到不相干的地方，所以至少要有框或一个“加”的点。
bool valid(const Prompt& prompt) noexcept;

// 模型是一个点一个点问的，每次带上前一次的结果。没有框时必须从“加”的点问起，
// 所以把第一个“加”的点提到最前；去掉中间的点以后，“去”的点可能排在最前面。
Prompt askingOrder(Prompt prompt);

struct Question {
    std::array<float, kPromptSlots * 2> points{};  // kNetworkSize 图上的像素
    std::array<float, kPromptSlots> labels{};      // 1 加，0 去，2 和 3 是框的两角，-1 空位
    std::vector<float> mask;                       // 前一次的原始值；空表示没有
    bool firstClick = false;                       // 只有一个点，还不知道用户要部分还是整体
};
// 问前 count 个点；有框时 count 从 0 开始，没有框时从 1 开始。prompt 要先经过 askingOrder。
// previous 是问前 count - 1 个点时选中的那张原始值，第一次问时传空。
Question ask(const Prompt& prompt, size_t count, const float* previous, uint32_t pictureWidth, uint32_t pictureHeight);
// masks 有 kCandidates 张，quality 是模型给每张的自评。
int pickCandidate(const float* masks, const float* quality, bool firstClick) noexcept;

// 选区外接框每边加长边的 12%，太长的形状把短边补宽。选区不到 50 个像素时没有。
std::optional<subject::Crop> cropAround(const float* logits, uint32_t pictureWidth, uint32_t pictureHeight);
// SAM 只看裁切再跑一次时的输入：框是选区的外接框，再带上这一块的原始值。
Question askInCrop(const float* logits, const subject::Crop& crop, uint32_t pictureWidth, uint32_t pictureHeight);

// 把照片里 area 这一块的原始值双线性放大成 columns×rows，一行一行给出。
class LogitRows {
public:
    LogitRows(const float* logits, const subject::Crop& area, uint32_t pictureWidth, uint32_t pictureHeight,
              int columns, int rows);
    // 下一次调用后失效。
    const float* row(int y);

private:
    const float* stretched(int line);

    const float* logits_;
    double top_, stepY_;
    std::vector<int> left_;
    std::vector<float> right_;  // 右边那个数的比重
    std::vector<float> lines_[2], blended_;
    int held_[2] = {-1, -1};
};

}
