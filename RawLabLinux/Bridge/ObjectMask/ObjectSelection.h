#pragma once

#include "../LocalTools/LocalMaskTypes.h"

#include <QByteArray>
#include <QRectF>
#include <QString>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace rawlab {

// 用户画的框和点的点。坐标是蒙版坐标 0..1：镜头校正之后、裁剪旋转透视之前，左上原点。
struct ObjectPrompt {
    struct Point {
        double x = 0.0;
        double y = 0.0;
        bool add = true;

        Point() = default;
        Point(double xIn, double yIn, bool addIn);

        bool operator==(const Point& other) const noexcept;
        bool operator!=(const Point& other) const noexcept { return !(*this == other); }
    };

    static constexpr size_t kMaxPoints = 30u;

    std::optional<QRectF> box;
    std::vector<Point> points;

    // 只有“去”点时模型会选到不相干的地方，当作还没有开始。
    bool isEmpty() const noexcept;

    bool operator==(const ObjectPrompt& other) const noexcept;
    bool operator!=(const ObjectPrompt& other) const noexcept { return !(*this == other); }
};

// 识别出来的一张蒙版。
struct ObjectSelection {
    std::shared_ptr<const RasterMaskParams> raster;
    // 与 raster 相同的蒙版，一个像素一个字节。
    QByteArray coverage;
    // false 表示边缘没能修细，还是粗选区的边。
    bool hasFineEdge = false;

    // 蒙版坐标里的这一点选中了没有。界面按它决定下一次点是加还是去。
    bool contains(double x, double y) const noexcept;

    bool operator==(const ObjectSelection& other) const noexcept;
    bool operator!=(const ObjectSelection& other) const noexcept { return !(*this == other); }
};

// 识别用的是哪张照片的哪种画面。其中一项变了，画面内容就会移动，旧的框、点和蒙版都对不上。
struct ObjectMaskPhoto {
    QString path;
    uint64_t photoEpoch = 0u;
    QString lens;
    uint32_t x3fMode = 0u;

    bool operator==(const ObjectMaskPhoto& other) const noexcept {
        return path == other.path && photoEpoch == other.photoEpoch && lens == other.lens && x3fMode == other.x3fMode;
    }
    bool operator!=(const ObjectMaskPhoto& other) const noexcept { return !(*this == other); }
};

enum class ObjectMaskFailure {
    ModelMissing,
    Unsupported,
    DeviceMissing,
    OutOfMemory,
    MaskTooLarge,
    Cancelled,
    Failed
};

struct ObjectRasterBudget {
    uint64_t pixels = 0u;
    uint64_t characters = 0u;
};

// 这张照片的蒙版额度还剩多少像素和字符。
ObjectRasterBudget freeRasterBudget(const LocalMaskStackState& stack) noexcept;

// 识别出来的蒙版都来自「选择物体」，没有一个是主体。
bool selectsOnlyObjects(const LocalMaskStackState& stack);

// 还能不能再加一个物体：图层没满，剩下的额度放得下一张长边 512 的蒙版。
bool hasRoomForObjectMask(const LocalMaskStackState& stack) noexcept;

}  // namespace rawlab
