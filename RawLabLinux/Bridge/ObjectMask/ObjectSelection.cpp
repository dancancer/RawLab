#include "ObjectSelection.h"

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

double clampUnit(double value) noexcept {
    if (!std::isfinite(value)) return 0.0;
    return std::clamp(value, 0.0, 1.0);
}

bool rectEqual(const std::optional<QRectF>& a, const std::optional<QRectF>& b) noexcept {
    if (a.has_value() != b.has_value()) return false;
    if (!a) return true;
    return a->left() == b->left() && a->top() == b->top() && a->width() == b->width() && a->height() == b->height();
}

}  // namespace

ObjectPrompt::Point::Point(double xIn, double yIn, bool addIn)
    : x(clampUnit(xIn)), y(clampUnit(yIn)), add(addIn) {}

bool ObjectPrompt::Point::operator==(const Point& other) const noexcept {
    return x == other.x && y == other.y && add == other.add;
}

bool ObjectPrompt::isEmpty() const noexcept {
    if (box.has_value()) return false;
    return std::none_of(points.begin(), points.end(), [](const Point& pt) { return pt.add; });
}

bool ObjectPrompt::operator==(const ObjectPrompt& other) const noexcept {
    return rectEqual(box, other.box) && points == other.points;
}

bool ObjectSelection::contains(double x, double y) const noexcept {
    if (!raster || !raster->isValid() || !std::isfinite(x) || !std::isfinite(y)) return false;
    const auto& edges = raster->rect;
    const double widthFrac = static_cast<double>(edges[2]) - static_cast<double>(edges[0]);
    const double heightFrac = static_cast<double>(edges[3]) - static_cast<double>(edges[1]);
    if (widthFrac <= 0.0 || heightFrac <= 0.0) return false;
    const double u = (x - static_cast<double>(edges[0])) / widthFrac;
    const double v = (y - static_cast<double>(edges[1])) / heightFrac;
    if (!(u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0)) return false;
    const int width = static_cast<int>(raster->width);
    const int height = static_cast<int>(raster->height);
    const int column = std::min(static_cast<int>(u * static_cast<double>(width)), width - 1);
    const int row = std::min(static_cast<int>(v * static_cast<double>(height)), height - 1);
    const qsizetype index = static_cast<qsizetype>(row) * static_cast<qsizetype>(width) + column;
    return index >= 0 && index < coverage.size() && static_cast<uint8_t>(coverage.at(index)) >= 128u;
}

bool ObjectSelection::operator==(const ObjectSelection& other) const noexcept {
    if (hasFineEdge != other.hasFineEdge || coverage != other.coverage) return false;
    if (raster == other.raster) return true;
    return raster && other.raster && raster->json == other.raster->json;
}

ObjectRasterBudget freeRasterBudget(const LocalMaskStackState& stack) noexcept {
    uint64_t usedPixels = 0u;
    uint64_t usedChars = 0u;
    for (const auto& layer : stack.layers) {
        for (const auto& component : layer.components) {
            if (component.kind != MaskComponentKind::Raster || !component.raster) continue;
            usedPixels += static_cast<uint64_t>(component.raster->width) * static_cast<uint64_t>(component.raster->height);
            usedChars += static_cast<uint64_t>(component.raster->dataChars);
        }
    }
    ObjectRasterBudget free{};
    free.pixels = usedPixels < kLocalMaskMaxStackRasterPixels ? (kLocalMaskMaxStackRasterPixels - usedPixels) : 0u;
    free.characters = usedChars < kLocalMaskMaxStackRasterDataChars ? (kLocalMaskMaxStackRasterDataChars - usedChars) : 0u;
    return free;
}

bool selectsOnlyObjects(const LocalMaskStackState& stack) {
    bool hasObject = false;
    bool hasSubject = false;
    for (const auto& layer : stack.layers) {
        for (const auto& component : layer.components) {
            if (component.kind != MaskComponentKind::Raster || !component.raster) continue;
            const QString source = component.raster->json.value(QStringLiteral("source")).toString();
            if (source.contains(QStringLiteral("/object/"))) hasObject = true;
            if (source.contains(QStringLiteral("/subject/"))) hasSubject = true;
        }
    }
    return hasObject && !hasSubject;
}

bool hasRoomForObjectMask(const LocalMaskStackState& stack) noexcept {
    const ObjectRasterBudget free = freeRasterBudget(stack);
    return stack.layers.size() < kLocalMaskMaxLayers && free.pixels >= 512u * 512u && free.characters >= 32768u;
}

}  // namespace rawlab
