#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// 选择主体的全部几何和取舍规则：档位、内存够不够、裁剪框、像素进出模型，以及蒙版上的镜头记录。
// 这里不碰模型和显卡，各平台共用，测试也不需要模型。
namespace sony2fuji::subject {

enum class Level : int32_t { Fast = 0, Balanced = 1, Fine = 2 };
inline constexpr int kLevelCount = 3;

struct LevelSpec {
    int inputSize;       // 模型是正方形输入，边长固定在模型里
    uint64_t peakBytes;  // 建会话到跑完的峰值，取各平台实测的较大值
};
inline constexpr uint64_t kMiB = uint64_t(1) << 20;
// 骁龙 8+ Gen 1（WebGPU）：1.1 / 2.4 / 3.4 GB；RTX 4090 D（DirectML，关闭整图融合）：1.2 / 未测 / 3.6 GB。
inline constexpr std::array<LevelSpec, kLevelCount> kLevels{{
    {512, 1300 * kMiB}, {768, 2500 * kMiB}, {1024, 3700 * kMiB}}};
constexpr const LevelSpec& spec(Level level) noexcept { return kLevels[static_cast<size_t>(level)]; }

using LevelSet = std::array<bool, kLevelCount>;

struct LevelChoice {
    enum class Kind { Run, ModelMissing, OutOfMemory } kind = Kind::OutOfMemory;
    Level level = Level::Fast;  // Run：用哪一档；ModelMissing：该下载哪一档
};
// 从 highest 往下找第一个放得下的档位。available 为空表示系统查不到，按放得下处理。
// 放得下但没下载时报告缺模型，不会悄悄换成用户没选的更低档。
LevelChoice chooseLevel(Level highest, const LevelSet& installed, std::optional<uint64_t> available) noexcept;
// 运行中剩余内存低于这条线就停下降档，赶在 Android 杀进程之前。
inline constexpr uint64_t kRunFloorBytes = 160 * kMiB;

// 归一化坐标，原点在左上。
struct Box {
    float x0 = 0.0f, y0 = 0.0f, x1 = 1.0f, y1 = 1.0f;
    bool valid() const noexcept;
};

// 8 位 sRGB 图，每像素 3 或 4 字节；bgr 表示蓝在前。
struct Picture {
    const uint8_t* pixels = nullptr;
    uint32_t width = 0, height = 0;
    size_t rowBytes = 0;
    int channels = 4;
    bool bgr = false;
};

struct Crop {
    uint32_t x = 0, y = 0, width = 0, height = 0;
};
// 没有框就是整张图；有框时四周各多带 25%，让模型看到主体周围的环境。
Crop cropFor(uint32_t width, uint32_t height, const std::optional<Box>& box) noexcept;

// 裁剪区缩放成 size×size、归一化成模型输入（3 个平面，RGB 顺序）。out 有 3*size*size 个数。
void fillNetworkInput(const Picture& picture, const Crop& crop, int size, float* out);

struct MaskPixels {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> values;
};
// 模型输出（size×size）放回整张图的位置，长边不超过 longEdge，也不超过原图。框外为 0。
MaskPixels maskFromNetwork(const float* network, int size, uint32_t pictureWidth, uint32_t pictureHeight,
                           const Crop& crop, const std::optional<Box>& box, uint32_t longEdge);
// 没有任何一处达到五成把握，就当作没找到主体。
bool hasSubject(const MaskPixels& mask) noexcept;

// 苹果系统识别（Vision）的蒙版在四边约半个百分点里会淡出，贴着照片边的物体在边上只剩一半。原地补回来：
// 软边按同样的比例恢复，靠近边但没碰到的物体不会被拉过去。mask 是 0..1，rowBytes 是一行的字节数。
void restoreVisionBorder(float* mask, uint32_t width, uint32_t height, size_t rowBytes);

// 见 sony2fuji_subject_lens_mark。结果是 ";lens=off"，或 ";lens=" 加 8 位十六进制数。
std::string lensMark(bool distortionActive, bool autoCrop, const std::string& profileId, std::optional<double> focal,
                     std::optional<double> cropFactor);

}
