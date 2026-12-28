#pragma once

#include "domain/effects/object/object_prompt.h"
#include "domain/effects/subject_mask_plan.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// 选择物体：整理粗选区，用更细的蒙版修边缘，决定存多大。这里不碰模型和显卡。
namespace sony2fuji::object {

// 整理过的选区。原始值不是透明度，拿不准的地方会半透明，所以先定下选不选，再把边缘柔化不到半格。
struct Selection {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> inside;  // 0 或 1
    std::vector<float> soft;      // 0..1，柔化过边缘
    std::optional<Point> boxed;   // 用户框住的那一块上的一点。那一块和点过“加”一样：再小也留，修边缘时也听它

    bool empty() const noexcept;
    subject::MaskPixels pixels() const;
};
inline constexpr uint32_t kPreviewLongEdge = 512;
struct PreviewSize {
    uint32_t width, height;
};
PreviewSize previewSize(uint32_t width, uint32_t height) noexcept;
// 原始值放大到 width×height（整张照片，或 SAM 再跑一次时的那块裁切），去掉小碎块，补上小洞；
// 含“加”点的碎块和含“去”点的小洞留着，而且在点上看得出来：加的不小于一半，去的小于一半。
// 用户框住的那一块也一样，不管旁边还选中了什么。
// 选中了什么总是在预览大小上决定，照片大小照着放大，所以两边说法一样；选中了就至少有一处不小于一半。
Selection tidy(const float* logits, uint32_t width, uint32_t height, const std::vector<Point>& points,
               const std::optional<subject::Box>& box = std::nullopt);

// 系统识别一次给出好几个物体（裁切大小，0..1）：一半以上落在选区里，或盖住选区一半以上的才算。
bool belongsTo(const Selection& coarse, const float* instance, const subject::Crop& crop) noexcept;
// 模型输出（size×size，0..1）缩放到裁切的大小：缩小按面积平均，放大用双线性。
std::vector<float> fitToCrop(const float* network, int size, const subject::Crop& crop);

// SAM 看裁切时，照片边上最外一格常常少选。粗选区在那里选中的，改用里面一格的值。logits 是裁切上的原始值。
void mendPhotoBorder(float* logits, const Selection& coarse, const subject::Crop& crop) noexcept;

// 用细蒙版（裁切大小，0..1）换掉粗选区的边缘，但不让它改变选中的是什么：差别很细时听细蒙版，很粗时听粗选区；
// 用户的点落在差别上时听点。细蒙版丢了物体内部两成以上就不能用，返回空。裁切以外保持粗选区。
std::optional<subject::MaskPixels> refineEdges(const Selection& coarse, const float* fine, const subject::Crop& crop,
                                               const std::vector<Point>& points);

struct StorageLimits {
    uint64_t freePixels = 0, freeChars = 0;  // 这张照片的蒙版额度还剩多少
    bool canStoreRect = false;               // 蒙版组件能不能只存一块
};
struct StoredMask {
    uint32_t width = 0, height = 0;
    float rect[4]{0.0f, 0.0f, 1.0f, 1.0f};  // 这张图盖住照片的哪一块，左 上 右 下
    std::string data;
    std::vector<uint8_t> pixels;
};
enum class StoreStatus { Ok, TooLarge, Failed };
// 从长边 2048 起逐级缩小，取第一个放得下的。
StoreStatus store(const subject::MaskPixels& mask, const StorageLimits& limits, StoredMask& out);

}
