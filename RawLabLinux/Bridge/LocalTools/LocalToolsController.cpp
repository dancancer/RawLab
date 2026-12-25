#include "LocalToolsController.h"
#include "../DevelopController.h"
#include "../SubjectMask/SubjectMaskController.h"

#include <algorithm>
#include <cmath>

namespace rawlab {

LocalToolsController::LocalToolsController(DevelopController* owner)
    : QObject(owner), owner_(owner) {}

const LocalMaskStackState& LocalToolsController::maskStack() const noexcept {
    return owner_->state_.params.localMasks;
}

const SpotHealStackState& LocalToolsController::spotStack() const noexcept {
    return owner_->state_.params.spotHeal;
}

LocalMaskStackState& LocalToolsController::mutableMaskStack() noexcept {
    return owner_->state_.params.localMasks;
}

SpotHealStackState& LocalToolsController::mutableSpotStack() noexcept {
    return owner_->state_.params.spotHeal;
}

QVariantList LocalToolsController::layers() const { return maskStack().toVariantList(); }
int LocalToolsController::layerCount() const noexcept { return static_cast<int>(maskStack().layers.size()); }
bool LocalToolsController::localMasksModified() const noexcept { return !maskStack().isDefault(); }

QVariantMap LocalToolsController::selectedLayer() const {
    if (!ensureValidLayer(selectedLayerIndex_)) return {};
    return maskStack().layers[static_cast<size_t>(selectedLayerIndex_)].toVariantMap();
}

QVariantMap LocalToolsController::selectedComponent() const {
    if (!ensureValidComponent(selectedLayerIndex_, selectedComponentIndex_)) return {};
    return maskStack().layers[static_cast<size_t>(selectedLayerIndex_)]
        .components[static_cast<size_t>(selectedComponentIndex_)].toVariantMap();
}

bool LocalToolsController::ensureValidLayer(int layerIndex) const noexcept {
    return layerIndex >= 0 && static_cast<size_t>(layerIndex) < maskStack().layers.size();
}

bool LocalToolsController::ensureValidComponent(int layerIndex, int compIndex) const noexcept {
    if (!ensureValidLayer(layerIndex)) return false;
    return compIndex >= 0 &&
           static_cast<size_t>(compIndex) < maskStack().layers[static_cast<size_t>(layerIndex)].components.size();
}

bool LocalToolsController::ensureValidSpot(int index) const noexcept {
    return index >= 0 && static_cast<size_t>(index) < spotStack().items.size();
}

void LocalToolsController::reconcileSelection() {
    const int lCount = layerCount();
    if (lCount == 0) {
        selectedLayerIndex_ = -1;
        selectedComponentIndex_ = -1;
    } else {
        if (selectedLayerIndex_ < 0 || selectedLayerIndex_ >= lCount) {
            selectedLayerIndex_ = lCount - 1;
        }
        const int cCount = static_cast<int>(maskStack().layers[static_cast<size_t>(selectedLayerIndex_)].components.size());
        if (cCount == 0) {
            selectedComponentIndex_ = -1;
        } else if (selectedComponentIndex_ < 0 || selectedComponentIndex_ >= cCount) {
            selectedComponentIndex_ = 0;
        }
    }
    const int sCount = spotCount();
    if (sCount == 0) {
        selectedSpotIndex_ = -1;
    } else if (selectedSpotIndex_ < 0 || selectedSpotIndex_ >= sCount) {
        selectedSpotIndex_ = sCount - 1;
    }
    if (!ensureValidComponent(selectedLayerIndex_, selectedComponentIndex_)) {
        rangeEyedropperActive_ = false;
    } else {
        const auto kind = maskStack().layers[static_cast<size_t>(selectedLayerIndex_)]
                              .components[static_cast<size_t>(selectedComponentIndex_)].kind;
        if (kind != MaskComponentKind::ColorRange && kind != MaskComponentKind::LuminanceRange) {
            rangeEyedropperActive_ = false;
        }
    }
}

void LocalToolsController::setActiveTool(int tool) {
    const int clamped = std::clamp(tool, static_cast<int>(ToolNone), static_cast<int>(ToolSpotHeal));
    if (clamped != ToolNone && (!owner_->hasPhoto() || (owner_->agent() && owner_->agent()->takeoverLocked()))) return;
    if (clamped == activeTool_) return;

    if (brushStrokeActive_) endBrushStroke();
    if (spotStrokeActive_) endSpotStroke();
    rangeEyedropperActive_ = false;
    ++rangeSampleRequestId_;

    if (clamped != ToolNone) {
        if (owner_->cropToolActive()) owner_->setCropToolActive(false);
        if (owner_->comparingBefore()) owner_->setComparingBefore(false);
        if (owner_->loupe() && owner_->loupe()->splitCompareActive()) owner_->loupe()->setSplitCompareActive(false);
        owner_->clearMaskPreviews(true);
    }
    activeTool_ = clamped;
    reconcileSelection();
    emit uiStateChanged();
    if (activeTool_ == ToolLocalMasks) {
        requestMaskOverlayRefresh(false);
    } else {
        clearMaskOverlayImage();
    }
}

void LocalToolsController::toggleMasksTool() {
    setActiveTool(activeTool_ == ToolLocalMasks ? ToolNone : ToolLocalMasks);
}

void LocalToolsController::toggleSpotHealTool() {
    setActiveTool(activeTool_ == ToolSpotHeal ? ToolNone : ToolSpotHeal);
}

void LocalToolsController::deactivateTools() {
    setActiveTool(ToolNone);
}

void LocalToolsController::setShowMaskOverlay(bool show) {
    if (showMaskOverlay_ == show) return;
    showMaskOverlay_ = show;
    emit uiStateChanged();
    if (showMaskOverlay_ && activeTool_ == ToolLocalMasks) {
        requestMaskOverlayRefresh(false);
    } else {
        clearMaskOverlayImage();
    }
}

void LocalToolsController::toggleMaskOverlay() { setShowMaskOverlay(!showMaskOverlay_); }

void LocalToolsController::setShowMaskPins(bool show) {
    if (showMaskPins_ == show) return;
    showMaskPins_ = show;
    emit uiStateChanged();
}

void LocalToolsController::setRangeEyedropperActive(bool active) {
    if (active) {
        if (!ensureValidComponent(selectedLayerIndex_, selectedComponentIndex_)) return;
        const auto kind = maskStack().layers[static_cast<size_t>(selectedLayerIndex_)]
                              .components[static_cast<size_t>(selectedComponentIndex_)].kind;
        if (kind != MaskComponentKind::ColorRange && kind != MaskComponentKind::LuminanceRange) return;
        if (activeTool_ != ToolLocalMasks) setActiveTool(ToolLocalMasks);
    }
    if (rangeEyedropperActive_ == active) return;
    rangeEyedropperActive_ = active;
    if (!active) ++rangeSampleRequestId_;
    emit uiStateChanged();
}

void LocalToolsController::setSelectedLayerIndex(int index) {
    const int clamped = (index >= 0 && index < layerCount()) ? index : -1;
    if (clamped == selectedLayerIndex_) return;
    selectedLayerIndex_ = clamped;
    selectedComponentIndex_ = (clamped >= 0 && !maskStack().layers[static_cast<size_t>(clamped)].components.empty()) ? 0 : -1;
    rangeEyedropperActive_ = false;
    emit uiStateChanged();
    emit masksChanged();
    requestMaskOverlayRefresh(false);
}

void LocalToolsController::setSelectedComponentIndex(int index) {
    if (!ensureValidLayer(selectedLayerIndex_)) return;
    const int count = static_cast<int>(maskStack().layers[static_cast<size_t>(selectedLayerIndex_)].components.size());
    const int clamped = (index >= 0 && index < count) ? index : -1;
    if (clamped == selectedComponentIndex_) return;
    selectedComponentIndex_ = clamped;
    reconcileSelection();
    emit uiStateChanged();
    emit masksChanged();
}

void LocalToolsController::setBrushRadius(double radius) {
    const double v = std::clamp(std::isfinite(radius) ? radius : 0.035,
                                static_cast<double>(kLocalMaskMinBrushRadius),
                                static_cast<double>(kLocalMaskMaxBrushRadius));
    if (std::abs(v - brushRadius_) < 1e-6) return;
    brushRadius_ = v;
    emit uiStateChanged();
}

void LocalToolsController::setBrushFeather(double feather) {
    const double v = std::clamp(std::isfinite(feather) ? feather : 50.0, 0.0, 100.0);
    if (std::abs(v - brushFeather_) < 1e-5) return;
    brushFeather_ = v;
    emit uiStateChanged();
}

void LocalToolsController::setBrushFlow(double flow) {
    const double v = std::clamp(std::isfinite(flow) ? flow : 100.0, 0.0, 100.0);
    if (std::abs(v - brushFlow_) < 1e-5) return;
    brushFlow_ = v;
    emit uiStateChanged();
}

void LocalToolsController::setBrushDensity(double density) {
    const double v = std::clamp(std::isfinite(density) ? density : 100.0, 0.0, 100.0);
    if (std::abs(v - brushDensity_) < 1e-5) return;
    brushDensity_ = v;
    emit uiStateChanged();
}

void LocalToolsController::setBrushAutoMask(bool enabled) {
    if (brushAutoMask_ == enabled) return;
    brushAutoMask_ = enabled;
    emit uiStateChanged();
}

void LocalToolsController::setBrushErase(bool erase) {
    if (brushErase_ == erase) return;
    brushErase_ = erase;
    emit uiStateChanged();
}

MaskComponentState LocalToolsController::makeDefaultComponent(MaskComponentKind kind, MaskBooleanOp op) const {
    MaskComponentState c{};
    c.id = generateLocalEditId("comp");
    c.kind = kind;
    c.op = op;
    c.enabled = true;
    c.inverted = false;
    c.opacity = 100.0f;
    switch (kind) {
        case MaskComponentKind::LinearGradient:
            c.linear.start = {0.5f, 0.25f};
            c.linear.end = {0.5f, 0.75f};
            c.linear.feather = 100.0f;
            break;
        case MaskComponentKind::RadialGradient:
            c.radial.center = {0.5f, 0.5f};
            c.radial.radiusX = 0.25f;
            c.radial.radiusY = 0.25f;
            c.radial.rotationDeg = 0.0f;
            c.radial.feather = 50.0f;
            c.radial.midpoint = 50.0f;
            break;
        case MaskComponentKind::Brush:
            break;
        case MaskComponentKind::LuminanceRange:
            c.luminanceRange.low = 0.55f;
            c.luminanceRange.high = 1.0f;
            c.luminanceRange.lowFeather = 0.12f;
            c.luminanceRange.highFeather = 0.05f;
            break;
        case MaskComponentKind::ColorRange:
            c.colorRange.srcHue = 210.0f;
            c.colorRange.srcSaturation = 0.5f;
            c.colorRange.srcLuminance = 0.5f;
            c.colorRange.range = 50.0f;
            c.colorRange.hueRange = 50.0f;
            c.colorRange.satRange = 50.0f;
            c.colorRange.lumRange = 50.0f;
            break;
        case MaskComponentKind::LowSatProtect:
            c.lowSatProtect.threshold = 0.35f;
            c.lowSatProtect.feather = 0.25f;
            c.lowSatProtect.strength = 100.0f;
            break;
        case MaskComponentKind::Raster:
            break;  // 只由“选择主体”生成
    }
    return c.normalized();
}

void LocalToolsController::finishInteractiveGesture(const QString& gestureKey, bool refreshOverlay) {
    owner_->finishHistoryGesture(gestureKey);
    if (owner_->hasPhoto()) {
        if (owner_->settleTimer_.isActive()) {
            owner_->scheduleRender(false);
        }
        if (refreshOverlay && maskOverlayInteractivePending_) {
            requestMaskOverlayRefresh(false);
        }
    }
}

void LocalToolsController::noteRenderScheduled() {
    renderedMasks_ = maskStack();
}

// 照片只有蒙版变了时调用：改动只落在不影响画面的图层上时，沿用已有或正在渲染的那一帧。
void LocalToolsController::scheduleRenderForMaskChange(bool interactive) {
    // 只认当前编辑的正式渲染；busy_ 不能作准，原图对比也会让它为真。拖动中可以等计时器补上，松手时不能。
    const bool hasRender = owner_->settledEpoch_ == owner_->paramEpoch_ ||
                           owner_->settlingEpoch_ == owner_->paramEpoch_ ||
                           (interactive && owner_->settleTimer_.isActive());
    if (hasRender && maskStack().rendersSamePixels(renderedMasks_)) {
        owner_->updateRenderIndicator();
        return;
    }
    owner_->scheduleRender(interactive);
}

void LocalToolsController::commitMaskMutation(bool interactive, bool refreshOverlay) {
    mutableMaskStack() = mutableMaskStack().normalized();
    reconcileSelection();
    owner_->finalizeHistoryAfter();
    emit owner_->adjustmentsChanged();
    emit masksChanged();
    emit uiStateChanged();
    if (owner_->hasPhoto()) {
        scheduleRenderForMaskChange(interactive);
        owner_->scheduleSave(interactive);
        if (refreshOverlay) {
            requestMaskOverlayRefresh(interactive);
        }
    }
}

int LocalToolsController::addLayerWithComponent(int kindInt) {
    if (!owner_->hasPhoto() || maskStack().layers.size() >= kLocalMaskMaxLayers) return -1;
    const auto kind = static_cast<MaskComponentKind>(std::clamp(kindInt, 0, 5));
    owner_->recordHistoryBefore(QStringLiteral("新增局部蒙版"), {}, false);
    LocalMaskLayerState layer{};
    layer.id = generateLocalEditId("mask");
    const QString name = QStringLiteral("%1 %2")
        .arg(owner_->trKey(QStringLiteral("蒙版")))
        .arg(static_cast<int>(maskStack().layers.size()) + 1);
    layer.name = sanitizeLocalEditUtf8(name.toStdString(), kLocalMaskMaxNameBytes);
    layer.components.push_back(makeDefaultComponent(kind, MaskBooleanOp::Add));
    mutableMaskStack().layers.push_back(std::move(layer));
    selectedLayerIndex_ = static_cast<int>(maskStack().layers.size()) - 1;
    selectedComponentIndex_ = 0;
    if (activeTool_ != ToolLocalMasks) {
        setActiveTool(ToolLocalMasks);
    }
    commitMaskMutation(false, true);
    return selectedLayerIndex_;
}

// 快捷键用：先选已有的同类组件（当前图层优先），一个都没有才新建图层，反复按不会越加越多。
void LocalToolsController::activateComponentKind(int kindInt) {
    setActiveTool(ToolLocalMasks);
    if (activeTool_ != ToolLocalMasks) return;
    const auto kind = static_cast<MaskComponentKind>(std::clamp(kindInt, 0, 5));
    const auto& layers = maskStack().layers;
    if (ensureValidComponent(selectedLayerIndex_, selectedComponentIndex_) &&
        layers[static_cast<size_t>(selectedLayerIndex_)].components[static_cast<size_t>(selectedComponentIndex_)].kind == kind) return;
    for (int i = -1; i < layerCount(); ++i) {
        const int layer = i < 0 ? selectedLayerIndex_ : i;
        if (!ensureValidLayer(layer)) continue;
        const auto& comps = layers[static_cast<size_t>(layer)].components;
        const auto found = std::find_if(comps.begin(), comps.end(), [kind](const MaskComponentState& c) { return c.kind == kind; });
        if (found == comps.end()) continue;
        setSelectedLayerIndex(layer);
        setSelectedComponentIndex(static_cast<int>(found - comps.begin()));
        return;
    }
    (void)addLayerWithComponent(kindInt);
}

int LocalToolsController::addComponentToSelectedLayer(int kindInt, int opInt) {
    if (!ensureValidLayer(selectedLayerIndex_)) return -1;
    auto& comps = mutableMaskStack().layers[static_cast<size_t>(selectedLayerIndex_)].components;
    if (comps.size() >= kLocalMaskMaxComponentsPerLayer) return -1;
    const auto kind = static_cast<MaskComponentKind>(std::clamp(kindInt, 0, 5));
    const auto op = static_cast<MaskBooleanOp>(std::clamp(opInt, 0, 2));
    owner_->recordHistoryBefore(QStringLiteral("添加蒙版组件"), {}, false);
    comps.push_back(makeDefaultComponent(kind, op));
    selectedComponentIndex_ = static_cast<int>(comps.size()) - 1;
    commitMaskMutation(false, true);
    return selectedComponentIndex_;
}

int LocalToolsController::duplicateSelectedLayer() {
    if (!ensureValidLayer(selectedLayerIndex_) || maskStack().layers.size() >= kLocalMaskMaxLayers) return -1;
    LocalMaskLayerState copy = maskStack().layers[static_cast<size_t>(selectedLayerIndex_)];
    LocalMaskStackState next = maskStack();
    next.layers.push_back(copy);
    // 超出图像蒙版总量上限的配方会被 lutools 整体拒绝，照片将无法显示。
    if (!next.rastersFitBudget()) return -1;
    owner_->recordHistoryBefore(QStringLiteral("复制蒙版"), {}, false);
    copy.id = generateLocalEditId("mask");
    copy.name = sanitizeLocalEditUtf8(
        copy.name + " " + owner_->trKey(QStringLiteral("副本")).toStdString(),
        kLocalMaskMaxNameBytes
    );
    for (auto& c : copy.components) {
        c.id = generateLocalEditId("comp");
    }
    mutableMaskStack().layers.push_back(std::move(copy));
    selectedLayerIndex_ = static_cast<int>(maskStack().layers.size()) - 1;
    selectedComponentIndex_ = maskStack().layers[static_cast<size_t>(selectedLayerIndex_)].components.empty() ? -1 : 0;
    commitMaskMutation(false, true);
    return selectedLayerIndex_;
}

void LocalToolsController::removeLayer(int layerIndex) {
    if (!ensureValidLayer(layerIndex)) return;
    ++rangeSampleRequestId_;
    owner_->recordHistoryBefore(QStringLiteral("删除局部蒙版"), {}, false);
    auto& layers = mutableMaskStack().layers;
    layers.erase(layers.begin() + layerIndex);
    commitMaskMutation(false, true);
}

void LocalToolsController::removeComponent(int layerIndex, int compIndex) {
    if (!ensureValidComponent(layerIndex, compIndex)) return;
    ++rangeSampleRequestId_;
    owner_->recordHistoryBefore(QStringLiteral("删除蒙版组件"), {}, false);
    auto& comps = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].components;
    comps.erase(comps.begin() + compIndex);
    commitMaskMutation(false, true);
}

void LocalToolsController::setLayerName(int layerIndex, const QString& name) {
    if (!ensureValidLayer(layerIndex)) return;
    const std::string clean = sanitizeLocalEditUtf8(name.toStdString(), kLocalMaskMaxNameBytes);
    auto& layer = mutableMaskStack().layers[static_cast<size_t>(layerIndex)];
    if (layer.name == clean) return;
    owner_->recordHistoryBefore(QStringLiteral("重命名蒙版"), {}, false);
    layer.name = clean;
    commitMaskMutation(false, false);
}

void LocalToolsController::setLayerEnabled(int layerIndex, bool enabled) {
    if (!ensureValidLayer(layerIndex)) return;
    auto& layer = mutableMaskStack().layers[static_cast<size_t>(layerIndex)];
    if (layer.enabled == enabled) return;
    owner_->recordHistoryBefore(QStringLiteral("局部蒙版"), {}, false);
    layer.enabled = enabled;
    commitMaskMutation(false, true);
}

void LocalToolsController::setLayerInverted(int layerIndex, bool inverted) {
    if (!ensureValidLayer(layerIndex)) return;
    auto& layer = mutableMaskStack().layers[static_cast<size_t>(layerIndex)];
    if (layer.inverted == inverted) return;
    owner_->recordHistoryBefore(QStringLiteral("反选蒙版"), {}, false);
    layer.inverted = inverted;
    commitMaskMutation(false, true);
}

void LocalToolsController::setLayerAmount(int layerIndex, double amount, bool interactive) {
    if (!ensureValidLayer(layerIndex)) return;
    auto& layer = mutableMaskStack().layers[static_cast<size_t>(layerIndex)];
    const float next = static_cast<float>(std::clamp(std::isfinite(amount) ? amount : 100.0, 0.0, 100.0));
    const QString gKey = QStringLiteral("mask.%1.amount").arg(QString::fromStdString(layer.id));
    if (std::abs(next - layer.amount) < 1e-4f) {
        if (!interactive) finishInteractiveGesture(gKey, true);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("蒙版强度"), gKey, interactive);
    layer.amount = next;
    commitMaskMutation(interactive, true);
}

void LocalToolsController::setComponentEnabled(int layerIndex, int compIndex, bool enabled) {
    if (!ensureValidComponent(layerIndex, compIndex)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].components[static_cast<size_t>(compIndex)];
    if (comp.enabled == enabled) return;
    owner_->recordHistoryBefore(QStringLiteral("蒙版组件"), {}, false);
    comp.enabled = enabled;
    commitMaskMutation(false, true);
}

void LocalToolsController::setComponentInverted(int layerIndex, int compIndex, bool inverted) {
    if (!ensureValidComponent(layerIndex, compIndex)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].components[static_cast<size_t>(compIndex)];
    if (comp.inverted == inverted) return;
    owner_->recordHistoryBefore(QStringLiteral("反选组件"), {}, false);
    comp.inverted = inverted;
    commitMaskMutation(false, true);
}

void LocalToolsController::setComponentOp(int layerIndex, int compIndex, int opInt) {
    if (!ensureValidComponent(layerIndex, compIndex)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].components[static_cast<size_t>(compIndex)];
    const auto op = static_cast<MaskBooleanOp>(std::clamp(opInt, 0, 2));
    if (comp.op == op) return;
    owner_->recordHistoryBefore(QStringLiteral("布尔运算"), {}, false);
    comp.op = op;
    commitMaskMutation(false, true);
}

void LocalToolsController::setComponentOpacity(int layerIndex, int compIndex, double opacity, bool interactive) {
    if (!ensureValidComponent(layerIndex, compIndex)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].components[static_cast<size_t>(compIndex)];
    const float next = static_cast<float>(std::clamp(std::isfinite(opacity) ? opacity : 100.0, 0.0, 100.0));
    const QString gKey = QStringLiteral("mask.comp.%1.opacity").arg(QString::fromStdString(comp.id));
    if (std::abs(next - comp.opacity) < 1e-4f) {
        if (!interactive) finishInteractiveGesture(gKey, true);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("组件不透明度"), gKey, interactive);
    comp.opacity = next;
    commitMaskMutation(interactive, true);
}

void LocalToolsController::setLinearParams(
    int layerIndex, int compIndex,
    double startX, double startY, double endX, double endY, double feather,
    bool interactive
) {
    if (!ensureValidComponent(layerIndex, compIndex)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].components[static_cast<size_t>(compIndex)];
    if (comp.kind != MaskComponentKind::LinearGradient) return;
    LinearGradientMaskParams next{};
    next.start = {static_cast<float>(startX), static_cast<float>(startY)};
    next.end = {static_cast<float>(endX), static_cast<float>(endY)};
    next.feather = static_cast<float>(feather);
    next = next.normalized();
    const QString gKey = QStringLiteral("mask.linear.%1").arg(QString::fromStdString(comp.id));
    if (next == comp.linear) {
        if (!interactive) finishInteractiveGesture(gKey, true);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("线性渐变"), gKey, interactive);
    comp.linear = next;
    commitMaskMutation(interactive, true);
}

void LocalToolsController::setRadialParams(
    int layerIndex, int compIndex,
    double cx, double cy, double rx, double ry, double rotDeg, double feather, double midpoint,
    bool interactive
) {
    if (!ensureValidComponent(layerIndex, compIndex)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].components[static_cast<size_t>(compIndex)];
    if (comp.kind != MaskComponentKind::RadialGradient) return;
    RadialGradientMaskParams next{};
    next.center = {static_cast<float>(cx), static_cast<float>(cy)};
    next.radiusX = static_cast<float>(rx);
    next.radiusY = static_cast<float>(ry);
    next.rotationDeg = static_cast<float>(rotDeg);
    next.feather = static_cast<float>(feather);
    next.midpoint = static_cast<float>(midpoint);
    next = next.normalized();
    const QString gKey = QStringLiteral("mask.radial.%1").arg(QString::fromStdString(comp.id));
    if (next == comp.radial) {
        if (!interactive) finishInteractiveGesture(gKey, true);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("径向渐变"), gKey, interactive);
    comp.radial = next;
    commitMaskMutation(interactive, true);
}

void LocalToolsController::beginBrushStroke(double srcX, double srcY) {
    if (!ensureValidComponent(selectedLayerIndex_, selectedComponentIndex_)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(selectedLayerIndex_)]
                     .components[static_cast<size_t>(selectedComponentIndex_)];
    if (comp.kind != MaskComponentKind::Brush) return;
    if (comp.brush.strokes.size() >= kLocalMaskMaxStrokesPerBrush ||
        maskStack().totalBrushPoints() >= kLocalMaskMaxTotalBrushPoints) {
        return;
    }
    const QString gKey = QStringLiteral("mask.brush.%1").arg(QString::fromStdString(comp.id));
    owner_->recordHistoryBefore(QStringLiteral("笔刷蒙版"), gKey, true);
    BrushStrokeParams stroke{};
    stroke.radius = static_cast<float>(brushRadius_);
    stroke.feather = static_cast<float>(brushFeather_);
    stroke.flow = static_cast<float>(brushFlow_);
    stroke.density = static_cast<float>(brushDensity_);
    stroke.autoMask = brushAutoMask_;
    stroke.erase = brushErase_;
    stroke.points.push_back(MaskPoint{static_cast<float>(srcX), static_cast<float>(srcY)});
    comp.brush.strokes.push_back(stroke.normalized());
    brushStrokeActive_ = true;
    brushStrokeLayer_ = selectedLayerIndex_;
    brushStrokeComp_ = selectedComponentIndex_;
    brushStrokeIdx_ = static_cast<int>(comp.brush.strokes.size()) - 1;
    commitMaskMutation(true, true);
}

void LocalToolsController::appendBrushPoint(double srcX, double srcY) {
    if (!brushStrokeActive_ || !ensureValidComponent(brushStrokeLayer_, brushStrokeComp_)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(brushStrokeLayer_)]
                     .components[static_cast<size_t>(brushStrokeComp_)];
    if (comp.kind != MaskComponentKind::Brush ||
        brushStrokeIdx_ < 0 || static_cast<size_t>(brushStrokeIdx_) >= comp.brush.strokes.size()) {
        return;
    }
    auto& pts = comp.brush.strokes[static_cast<size_t>(brushStrokeIdx_)].points;
    const float fx = static_cast<float>(std::clamp(srcX, static_cast<double>(kLocalMaskBrushMinCoord), static_cast<double>(kLocalMaskBrushMaxCoord)));
    const float fy = static_cast<float>(std::clamp(srcY, static_cast<double>(kLocalMaskBrushMinCoord), static_cast<double>(kLocalMaskBrushMaxCoord)));
    if (!pts.empty()) {
        const float dx = fx - pts.back().x;
        const float dy = fy - pts.back().y;
        const float minStep = std::max(0.0015f, static_cast<float>(brushRadius_) * 0.18f);
        if (dx * dx + dy * dy < minStep * minStep) return;
    }
    if (maskStack().totalBrushPoints() >= kLocalMaskMaxTotalBrushPoints) return;
    pts.push_back(MaskPoint{fx, fy});
    if (pts.size() > kLocalMaskMaxPointsPerStroke) {
        pts = decimateMaskStrokePoints(pts, kLocalMaskMaxPointsPerStroke);
    }
    commitMaskMutation(true, true);
}

void LocalToolsController::endBrushStroke() {
    if (!brushStrokeActive_) return;
    const int li = brushStrokeLayer_;
    const int ci = brushStrokeComp_;
    brushStrokeActive_ = false;
    brushStrokeLayer_ = -1;
    brushStrokeComp_ = -1;
    brushStrokeIdx_ = -1;
    if (ensureValidComponent(li, ci)) {
        const auto& comp = maskStack().layers[static_cast<size_t>(li)].components[static_cast<size_t>(ci)];
        owner_->finishHistoryGesture(QStringLiteral("mask.brush.%1").arg(QString::fromStdString(comp.id)));
    }
    if (owner_->hasPhoto()) {
        scheduleRenderForMaskChange(false);
        owner_->scheduleSave(false);
        requestMaskOverlayRefresh(false);
    }
}

// 上一步编辑还在等自动保存时先存掉，免得计时器在拖动中途把拖了一半的样子写进去。
void LocalToolsController::beginCanvasDrag() {
    if (owner_->saveTimer_.isActive()) owner_->enqueueAsyncSaveCurrent();
    generationBeforeDrag_ = owner_->editGeneration_;
    spotBeforeDrag_ = selectedSpotIndex_;
}

// 没等到松手就结束的手柄拖动。挪动过的位置早已在编辑里，这里只收尾，不再按序号写一遍：
// 拖动期间编辑可能已经换成别的照片或外部写入的内容，同一个序号指的不再是原来那个手柄。
void LocalToolsController::finishCanvasDrag() {
    finishInteractiveGesture({}, true);
}

// 放弃进行中的拖动，编辑、撤销历史和画面都回到拖动之前。
// 拖动已经被撤销或别的编辑打断时没有手势可退，只清掉没画完的笔触。
void LocalToolsController::cancelCanvasDrag() {
    brushStrokeActive_ = false;
    spotStrokeActive_ = false;
    if (!owner_->history_.cancelGesture(owner_->state_)) return;
    selectedSpotIndex_ = spotBeforeDrag_;
    // 拖动前的编辑已经写盘，就没有要保存的；没写完，或拖动中途写过、正在写，则照常保存。
    owner_->dirtySave_ = owner_->lastCommittedGeneration_ != generationBeforeDrag_ ||
                         owner_->handledSaveEpoch_ != owner_->queuedSaveEpoch_;
    ++owner_->editGeneration_;  // 正在写的可能是拖了一半的样子，写完后不能当成已是最新
    if (!owner_->dirtySave_) owner_->lastCommittedGeneration_ = owner_->editGeneration_;
    owner_->finishHistoryGesture({});
    emit owner_->adjustmentsChanged();
    emit owner_->historyChanged();
    onExternalStateReplaced();
    if (activeTool_ == ToolLocalMasks) scheduleRenderForMaskChange(false);
    else owner_->scheduleRender(false);
    // 拖动期间别的程序改了这份编辑。手里已经没有未保存的改动，照平常那样直接采用。
    if (!owner_->dirtySave_ && owner_->externalReloadBannerVisible_) owner_->evaluateExternalEditsChange();
}

void LocalToolsController::onPhotoReset() {
    brushStrokeActive_ = false;
    spotStrokeActive_ = false;
    rangeEyedropperActive_ = false;
    ++rangeSampleRequestId_;
    rangeSampleLayerId_.clear();
    rangeSampleCompId_.clear();
    activeTool_ = ToolNone;
    lastRangeSample_.clear();
    clearMaskOverlayImage();
    reconcileSelection();
    emit uiStateChanged();
    emit masksChanged();
    emit spotHealChanged();
}

void LocalToolsController::onExternalStateReplaced() {
    brushStrokeActive_ = false;
    spotStrokeActive_ = false;
    ++rangeSampleRequestId_;
    reconcileSelection();
    emit uiStateChanged();
    emit masksChanged();
    emit spotHealChanged();
    if (activeTool_ == ToolLocalMasks && showMaskOverlay_) {
        requestMaskOverlayRefresh(false);
    } else {
        clearMaskOverlayImage();
    }
}

void LocalToolsController::clearMaskOverlayImage() {
    ++localOverlayEpoch_;
    maskOverlayRequestedPhotoEpoch_ = 0u;
    maskOverlayInteractivePending_ = false;
    if (owner_->worker_) {
        owner_->worker_->cancelLocalMaskOverlay(localOverlayEpoch_);
    }
    if (!maskOverlayImage_.isNull()) {
        maskOverlayImage_ = QImage();
        maskOverlayPhotoEpoch_ = 0u;
        ++overlayRevision_;
        emit overlayImageChanged();
    }
}

void LocalToolsController::requestMaskOverlayRefresh(bool interactive) {
    if (!owner_->hasPhoto() || !owner_->worker_ ||
        activeTool_ != ToolLocalMasks || !showMaskOverlay_ ||
        owner_->comparingBefore() || owner_->cropToolActive() ||
        !ensureValidLayer(selectedLayerIndex_)) {
        clearMaskOverlayImage();
        return;
    }

    const auto& layer = maskStack().layers[static_cast<size_t>(selectedLayerIndex_)];
    DevelopJob job{};
    job.type = DevelopJob::Type::LocalMaskOverlay;
    job.photoEpoch = owner_->photoEpoch_;
    job.paramEpoch = owner_->paramEpoch_;
    job.overlayEpoch = ++localOverlayEpoch_;
    job.photoPath = owner_->currentPath_.toStdString();
    DarkroomState overlayState = owner_->state_;
    overlayState.params.rasterInput = owner_->isRasterPhoto_;
    overlayState.params.x3fInput = owner_->isX3fPhoto_;
    job.params = overlayState.params;
    if (overlayState.requiresJsonCommit()) {
        job.editStateJson = buildSessionEditStateJson(overlayState, owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, nullptr);
    }
    job.previewLongEdge = static_cast<uint32_t>(std::clamp(owner_->previewLongEdge_ > 0 ? owner_->previewLongEdge_ : 1024, 256, 1024));
    job.interactive = interactive;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
    job.ai = owner_->ai_->sessionConfig();
    job.maskOverlayLayerIndex = selectedLayerIndex_;
    job.maskOverlayLayerId = layer.id;
    maskOverlayInteractivePending_ = interactive;
    maskOverlayRequestedPhotoEpoch_ = owner_->photoEpoch_;
    owner_->worker_->enqueueLocalMaskOverlay(std::move(job));
}

void LocalToolsController::handleLocalMaskOverlayFrame(const std::shared_ptr<const LocalMaskOverlayFrame>& frame) {
    if (!frame || frame->photoEpoch != owner_->photoEpoch_ || frame->overlayEpoch != localOverlayEpoch_) {
        return;
    }
    if (activeTool_ != ToolLocalMasks || !showMaskOverlay_ || owner_->comparingBefore() || owner_->cropToolActive()) {
        return;
    }
    maskOverlayImage_ = frame->image;
    maskOverlayPhotoEpoch_ = frame->photoEpoch;
    ++overlayRevision_;
    emit overlayImageChanged();
}

}  // namespace rawlab
