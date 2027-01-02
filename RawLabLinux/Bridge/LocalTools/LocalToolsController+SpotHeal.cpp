#include "LocalToolsController.h"
#include "../DevelopController.h"
#include "../Ui/LocalMaskCurveController.h"

#include <algorithm>
#include <cmath>

namespace rawlab {

QVariantList LocalToolsController::spotItems() const { return spotStack().toVariantList(); }
int LocalToolsController::spotCount() const noexcept { return static_cast<int>(spotStack().items.size()); }
bool LocalToolsController::spotHealModified() const noexcept { return !spotStack().isDefault(); }

QVariantMap LocalToolsController::selectedSpot() const {
    if (!ensureValidSpot(selectedSpotIndex_)) return {};
    return spotStack().items[static_cast<size_t>(selectedSpotIndex_)].toVariantMap();
}

void LocalToolsController::setSelectedSpotIndex(int index) {
    const int clamped = (index >= 0 && index < spotCount()) ? index : -1;
    if (clamped == selectedSpotIndex_) return;
    selectedSpotIndex_ = clamped;
    emit uiStateChanged();
    emit spotHealChanged();
}

void LocalToolsController::setSpotMode(int mode) {
    const int clamped = std::clamp(mode, 0, 1);
    if (clamped == spotMode_) return;
    spotMode_ = clamped;
    emit uiStateChanged();
}

void LocalToolsController::setSpotRadius(double radius) {
    const double v = std::clamp(std::isfinite(radius) ? radius : 0.018,
                                static_cast<double>(kSpotHealMinRadius),
                                static_cast<double>(kSpotHealMaxRadius));
    if (std::abs(v - spotRadius_) < 1e-6) return;
    spotRadius_ = v;
    emit uiStateChanged();
}

void LocalToolsController::setSpotFeather(double feather) {
    const double v = std::clamp(std::isfinite(feather) ? feather : 50.0, 0.0, 100.0);
    if (std::abs(v - spotFeather_) < 1e-5) return;
    spotFeather_ = v;
    emit uiStateChanged();
}

void LocalToolsController::setSpotOpacity(double opacity) {
    const double v = std::clamp(std::isfinite(opacity) ? opacity : 100.0, 0.0, 100.0);
    if (std::abs(v - spotOpacity_) < 1e-5) return;
    spotOpacity_ = v;
    emit uiStateChanged();
}

void LocalToolsController::commitSpotMutation(bool interactive) {
    mutableSpotStack() = mutableSpotStack().normalized();
    reconcileSelection();
    owner_->finalizeHistoryAfter();
    emit owner_->adjustmentsChanged();
    emit spotHealChanged();
    emit uiStateChanged();
    if (owner_->hasPhoto()) {
        owner_->scheduleRender(interactive);
        owner_->scheduleSave(interactive);
    }
}

int LocalToolsController::addSpotCircle(double srcX, double srcY) {
    if (!owner_->hasPhoto() || spotStack().items.size() >= kSpotHealMaxItems) return -1;
    owner_->recordHistoryBefore(QStringLiteral("污点修复"), {}, false);
    SpotHealItemState item{};
    item.id = generateLocalEditId("spot");
    item.mode = static_cast<SpotHealMode>(spotMode_);
    item.shape = SpotHealShape::Circle;
    item.sourceMode = SpotHealSourceMode::Auto;
    item.enabled = true;
    item.radius = static_cast<float>(spotRadius_);
    item.feather = static_cast<float>(spotFeather_);
    item.opacity = static_cast<float>(spotOpacity_);
    item.target = {static_cast<float>(srcX), static_cast<float>(srcY)};
    item.source = {0.5f, 0.5f};
    mutableSpotStack().items.push_back(item.normalized());
    selectedSpotIndex_ = static_cast<int>(spotStack().items.size()) - 1;
    commitSpotMutation(false);
    return selectedSpotIndex_;
}

void LocalToolsController::beginSpotStroke(double srcX, double srcY) {
    if (!owner_->hasPhoto() || spotStack().items.size() >= kSpotHealMaxItems ||
        spotStack().totalStrokePoints() + 2u > kSpotHealMaxTotalPoints) {
        return;
    }
    const std::string newId = generateLocalEditId("spot");
    owner_->recordHistoryBefore(QStringLiteral("污点修复"), QStringLiteral("spot.stroke.%1").arg(QString::fromStdString(newId)), true);
    SpotHealItemState item{};
    item.id = newId;
    item.mode = static_cast<SpotHealMode>(spotMode_);
    item.shape = SpotHealShape::Stroke;
    item.sourceMode = SpotHealSourceMode::Auto;
    item.enabled = true;
    item.radius = static_cast<float>(spotRadius_);
    item.feather = static_cast<float>(spotFeather_);
    item.opacity = static_cast<float>(spotOpacity_);
    const SpotHealPoint p0{
        static_cast<float>(std::clamp(srcX, 0.0, 1.0)),
        static_cast<float>(std::clamp(srcY, 0.0, 1.0))
    };
    const SpotHealPoint p1{
        std::clamp(p0.x + 0.0005f, 0.0f, 1.0f),
        p0.y
    };
    item.target = p0;
    item.source = {0.5f, 0.5f};
    item.points = {p0, p1};
    mutableSpotStack().items.push_back(item.normalized());
    selectedSpotIndex_ = static_cast<int>(spotStack().items.size()) - 1;
    spotStrokeActive_ = true;
    spotStrokeItemIdx_ = selectedSpotIndex_;
    commitSpotMutation(true);
}

void LocalToolsController::appendSpotStrokePoint(double srcX, double srcY) {
    if (!spotStrokeActive_ || !ensureValidSpot(spotStrokeItemIdx_)) return;
    auto& item = mutableSpotStack().items[static_cast<size_t>(spotStrokeItemIdx_)];
    if (item.shape != SpotHealShape::Stroke) return;
    const float fx = static_cast<float>(std::clamp(srcX, 0.0, 1.0));
    const float fy = static_cast<float>(std::clamp(srcY, 0.0, 1.0));
    if (!item.points.empty()) {
        const float dx = fx - item.points.back().x;
        const float dy = fy - item.points.back().y;
        const float minStep = std::max(0.0015f, item.radius * 0.22f);
        if (dx * dx + dy * dy < minStep * minStep) return;
    }
    if (spotStack().totalStrokePoints() >= kSpotHealMaxTotalPoints) return;
    item.points.push_back(SpotHealPoint{fx, fy});
    if (item.points.size() > kSpotHealMaxPointsPerStroke) {
        item.points = decimateSpotHealStrokePoints(item.points, kSpotHealMaxPointsPerStroke);
    }
    commitSpotMutation(true);
}

void LocalToolsController::endSpotStroke() {
    if (!spotStrokeActive_) return;
    const int idx = spotStrokeItemIdx_;
    spotStrokeActive_ = false;
    spotStrokeItemIdx_ = -1;
    if (ensureValidSpot(idx)) {
        const auto& item = spotStack().items[static_cast<size_t>(idx)];
        owner_->finishHistoryGesture(QStringLiteral("spot.stroke.%1").arg(QString::fromStdString(item.id)));
    }
    if (owner_->hasPhoto()) {
        owner_->scheduleRender(false);
        owner_->scheduleSave(false);
    }
}

void LocalToolsController::moveSpotTarget(int index, double srcX, double srcY, bool interactive) {
    if (!ensureValidSpot(index)) return;
    auto& item = mutableSpotStack().items[static_cast<size_t>(index)];
    const SpotHealPoint nextTarget{
        static_cast<float>(std::clamp(srcX, 0.0, 1.0)),
        static_cast<float>(std::clamp(srcY, 0.0, 1.0))
    };
    const QString gKey = QStringLiteral("spot.target.%1").arg(QString::fromStdString(item.id));
    if (nextTarget == item.target) {
        if (!interactive) finishInteractiveGesture(gKey, false);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("移动修复点"), gKey, interactive);
    const float dx = nextTarget.x - item.target.x;
    const float dy = nextTarget.y - item.target.y;
    item.target = nextTarget;
    if (item.shape == SpotHealShape::Stroke) {
        for (auto& pt : item.points) {
            pt.x = std::clamp(pt.x + dx, 0.0f, 1.0f);
            pt.y = std::clamp(pt.y + dy, 0.0f, 1.0f);
        }
    }
    commitSpotMutation(interactive);
}

void LocalToolsController::moveSpotSource(int index, double srcX, double srcY, bool interactive) {
    if (!ensureValidSpot(index)) return;
    auto& item = mutableSpotStack().items[static_cast<size_t>(index)];
    const SpotHealPoint nextSrc{
        static_cast<float>(std::clamp(srcX, 0.0, 1.0)),
        static_cast<float>(std::clamp(srcY, 0.0, 1.0))
    };
    const QString gKey = QStringLiteral("spot.source.%1").arg(QString::fromStdString(item.id));
    if (item.sourceMode == SpotHealSourceMode::Manual && nextSrc == item.source) {
        if (!interactive) finishInteractiveGesture(gKey, false);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("移动采样源"), gKey, interactive);
    item.sourceMode = SpotHealSourceMode::Manual;
    item.source = nextSrc;
    commitSpotMutation(interactive);
}

void LocalToolsController::setSpotItemMode(int index, int mode) {
    if (!ensureValidSpot(index)) return;
    auto& item = mutableSpotStack().items[static_cast<size_t>(index)];
    const auto next = (mode == 1) ? SpotHealMode::Clone : SpotHealMode::Heal;
    if (item.mode == next) return;
    owner_->recordHistoryBefore(QStringLiteral("修复模式"), {}, false);
    item.mode = next;
    commitSpotMutation(false);
}

void LocalToolsController::setSpotItemSourceMode(int index, int sourceMode) {
    if (!ensureValidSpot(index)) return;
    auto& item = mutableSpotStack().items[static_cast<size_t>(index)];
    const auto next = (sourceMode == 1) ? SpotHealSourceMode::Manual : SpotHealSourceMode::Auto;
    if (item.sourceMode == next) return;
    owner_->recordHistoryBefore(QStringLiteral("采样源模式"), {}, false);
    item.sourceMode = next;
    if (next == SpotHealSourceMode::Manual) {
        const float offset = std::clamp(item.radius * 2.5f, 0.03f, 0.14f);
        const float dirX = (item.target.x < 0.5f) ? 1.0f : -1.0f;
        item.source = {std::clamp(item.target.x + dirX * offset, 0.02f, 0.98f), item.target.y};
    } else {
        item.source = {0.5f, 0.5f};
    }
    commitSpotMutation(false);
}

void LocalToolsController::setSpotItemEnabled(int index, bool enabled) {
    if (!ensureValidSpot(index)) return;
    auto& item = mutableSpotStack().items[static_cast<size_t>(index)];
    if (item.enabled == enabled) return;
    owner_->recordHistoryBefore(QStringLiteral("污点修复"), {}, false);
    item.enabled = enabled;
    commitSpotMutation(false);
}

void LocalToolsController::setSpotItemRadius(int index, double radius, bool interactive) {
    if (!ensureValidSpot(index)) return;
    auto& item = mutableSpotStack().items[static_cast<size_t>(index)];
    const float next = static_cast<float>(std::clamp(std::isfinite(radius) ? radius : 0.018,
                                                     static_cast<double>(kSpotHealMinRadius),
                                                     static_cast<double>(kSpotHealMaxRadius)));
    const QString gKey = QStringLiteral("spot.radius.%1").arg(QString::fromStdString(item.id));
    if (std::abs(next - item.radius) < 1e-6f) {
        if (!interactive) finishInteractiveGesture(gKey, false);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("修复半径"), gKey, interactive);
    item.radius = next;
    spotRadius_ = static_cast<double>(next);
    commitSpotMutation(interactive);
}

void LocalToolsController::setSpotItemFeather(int index, double feather, bool interactive) {
    if (!ensureValidSpot(index)) return;
    auto& item = mutableSpotStack().items[static_cast<size_t>(index)];
    const float next = static_cast<float>(std::clamp(std::isfinite(feather) ? feather : 50.0, 0.0, 100.0));
    const QString gKey = QStringLiteral("spot.feather.%1").arg(QString::fromStdString(item.id));
    if (std::abs(next - item.feather) < 1e-4f) {
        if (!interactive) finishInteractiveGesture(gKey, false);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("修复羽化"), gKey, interactive);
    item.feather = next;
    spotFeather_ = static_cast<double>(next);
    commitSpotMutation(interactive);
}

void LocalToolsController::setSpotItemOpacity(int index, double opacity, bool interactive) {
    if (!ensureValidSpot(index)) return;
    auto& item = mutableSpotStack().items[static_cast<size_t>(index)];
    const float next = static_cast<float>(std::clamp(std::isfinite(opacity) ? opacity : 100.0, 0.0, 100.0));
    const QString gKey = QStringLiteral("spot.opacity.%1").arg(QString::fromStdString(item.id));
    if (std::abs(next - item.opacity) < 1e-4f) {
        if (!interactive) finishInteractiveGesture(gKey, false);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("修复不透明度"), gKey, interactive);
    item.opacity = next;
    spotOpacity_ = static_cast<double>(next);
    commitSpotMutation(interactive);
}

void LocalToolsController::removeSpotItem(int index) {
    if (!ensureValidSpot(index)) return;
    owner_->recordHistoryBefore(QStringLiteral("删除修复点"), {}, false);
    mutableSpotStack().items.erase(mutableSpotStack().items.begin() + index);
    commitSpotMutation(false);
}

void LocalToolsController::clearAllSpotHeal() {
    if (spotStack().isDefault()) return;
    owner_->recordHistoryBefore(QStringLiteral("清空污点修复"), {}, false);
    mutableSpotStack().items.clear();
    commitSpotMutation(false);
}

void LocalToolsController::stepActiveToolRadius(bool increase) {
    if (activeTool_ == ToolLocalMasks) {
        setBrushRadius(stepLocalToolRadius(brushRadius_, increase, kLocalMaskMinBrushRadius, kLocalMaskMaxBrushRadius));
    } else if (activeTool_ == ToolSpotHeal) {
        const double next = stepLocalToolRadius(
            ensureValidSpot(selectedSpotIndex_) ? spotStack().items[static_cast<size_t>(selectedSpotIndex_)].radius : spotRadius_,
            increase, kSpotHealMinRadius, kSpotHealMaxRadius
        );
        setSpotRadius(next);
        if (ensureValidSpot(selectedSpotIndex_)) {
            setSpotItemRadius(selectedSpotIndex_, next, false);
        }
    }
}

void LocalToolsController::stepActiveToolFeather(bool increase) {
    if (activeTool_ == ToolLocalMasks) {
        setBrushFeather(stepLocalToolFeather(brushFeather_, increase));
    } else if (activeTool_ == ToolSpotHeal) {
        const double next = stepLocalToolFeather(
            ensureValidSpot(selectedSpotIndex_) ? spotStack().items[static_cast<size_t>(selectedSpotIndex_)].feather : spotFeather_,
            increase
        );
        setSpotFeather(next);
        if (ensureValidSpot(selectedSpotIndex_)) {
            setSpotItemFeather(selectedSpotIndex_, next, false);
        }
    }
}

bool LocalToolsController::handleEscape() {
    if (maskCurve_ && maskCurve_->cancelActiveDrag()) {
        return true;
    }
    if (rangeEyedropperActive_) {
        setRangeEyedropperActive(false);
        return true;
    }
    if (activeTool_ != ToolNone) {
        deactivateTools();
        return true;
    }
    return false;
}

}  // namespace rawlab
