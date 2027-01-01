#include "LocalToolsController.h"
#include "../DevelopController.h"
#include "../SubjectMask/SubjectMaskController.h"

#include <algorithm>
#include <cmath>

namespace rawlab {

void LocalToolsController::setLuminanceRange(
    int layerIndex, int compIndex, double low, double high, double lowFeather, double highFeather, bool interactive
) {
    if (!ensureValidComponent(layerIndex, compIndex)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].components[static_cast<size_t>(compIndex)];
    if (comp.kind != MaskComponentKind::LuminanceRange) return;
    LuminanceRangeMaskParams next{};
    next.low = static_cast<float>(low);
    next.high = static_cast<float>(high);
    next.lowFeather = static_cast<float>(lowFeather);
    next.highFeather = static_cast<float>(highFeather);
    next = next.normalized();
    const QString gKey = QStringLiteral("mask.lumRange.%1").arg(QString::fromStdString(comp.id));
    if (next == comp.luminanceRange) {
        if (!interactive) finishInteractiveGesture(gKey, true);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("亮度范围"), gKey, interactive);
    comp.luminanceRange = next;
    commitMaskMutation(interactive, true);
}

void LocalToolsController::setColorRange(
    int layerIndex, int compIndex,
    double srcHue, double srcSat, double srcLum, double range, double hueRange, double satRange, double lumRange,
    bool interactive
) {
    if (!ensureValidComponent(layerIndex, compIndex)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].components[static_cast<size_t>(compIndex)];
    if (comp.kind != MaskComponentKind::ColorRange) return;
    ColorRangeMaskParams next{};
    next.srcHue = static_cast<float>(srcHue);
    next.srcSaturation = static_cast<float>(srcSat);
    next.srcLuminance = static_cast<float>(srcLum);
    next.range = static_cast<float>(range);
    next.hueRange = static_cast<float>(hueRange);
    next.satRange = static_cast<float>(satRange);
    next.lumRange = static_cast<float>(lumRange);
    next = next.normalized();
    const QString gKey = QStringLiteral("mask.colorRange.%1").arg(QString::fromStdString(comp.id));
    if (next == comp.colorRange) {
        if (!interactive) finishInteractiveGesture(gKey, true);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("色彩范围"), gKey, interactive);
    comp.colorRange = next;
    commitMaskMutation(interactive, true);
}

void LocalToolsController::setLowSatProtect(
    int layerIndex, int compIndex, double threshold, double feather, double strength, bool interactive
) {
    if (!ensureValidComponent(layerIndex, compIndex)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].components[static_cast<size_t>(compIndex)];
    if (comp.kind != MaskComponentKind::LowSatProtect) return;
    LowSatProtectMaskParams next{};
    next.threshold = static_cast<float>(threshold);
    next.feather = static_cast<float>(feather);
    next.strength = static_cast<float>(strength);
    next = next.normalized();
    const QString gKey = QStringLiteral("mask.lowSat.%1").arg(QString::fromStdString(comp.id));
    if (next == comp.lowSatProtect) {
        if (!interactive) finishInteractiveGesture(gKey, true);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("低饱和保护"), gKey, interactive);
    comp.lowSatProtect = next;
    commitMaskMutation(interactive, true);
}

void LocalToolsController::sampleRangeAtOutputNorm(double outX, double outY) {
    if (!owner_->hasPhoto() || !owner_->worker_ || !ensureValidComponent(selectedLayerIndex_, selectedComponentIndex_)) return;
    const auto& layer = maskStack().layers[static_cast<size_t>(selectedLayerIndex_)];
    const auto& comp = layer.components[static_cast<size_t>(selectedComponentIndex_)];
    if (comp.kind != MaskComponentKind::ColorRange && comp.kind != MaskComponentKind::LuminanceRange) return;

    rangeSampleLayerId_ = layer.id;
    rangeSampleCompId_ = comp.id;
    DevelopJob job{};
    job.type = DevelopJob::Type::RangeEyedropperSample;
    job.photoEpoch = owner_->photoEpoch_;
    job.paramEpoch = owner_->paramEpoch_;
    job.sampleRequestId = ++rangeSampleRequestId_;
    job.photoPath = owner_->currentPath_.toStdString();
    DarkroomState sampleState = owner_->state_;
    sampleState.params.localMasks.layers.clear();
    sampleState.params.rasterInput = owner_->isRasterPhoto_;
    sampleState.params.x3fInput = owner_->isX3fPhoto_;
    job.params = sampleState.params;
    if (sampleState.requiresJsonCommit()) {
        job.editStateJson = buildSessionEditStateJson(sampleState, owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, nullptr);
    }
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
    job.ai = owner_->ai_->sessionConfig();
    job.sampleNormX = std::clamp(std::isfinite(outX) ? outX : 0.5, 0.0, 1.0);
    job.sampleNormY = std::clamp(std::isfinite(outY) ? outY : 0.5, 0.0, 1.0);
    owner_->worker_->enqueueRangeSample(std::move(job));
}

void LocalToolsController::handleRangeSampleResult(const RangeSampleResult& sample) {
    if (!sample.valid || sample.photoEpoch != owner_->photoEpoch_ || sample.requestId != rangeSampleRequestId_) {
        return;
    }
    lastRangeSample_ = QVariantMap{
        {QStringLiteral("r"), static_cast<int>(sample.r)},
        {QStringLiteral("g"), static_cast<int>(sample.g)},
        {QStringLiteral("b"), static_cast<int>(sample.b)},
        {QStringLiteral("hueDeg"), sample.hueDeg},
        {QStringLiteral("saturationPct"), sample.saturationPct},
        {QStringLiteral("brightnessPct"), sample.brightnessPct},
        {QStringLiteral("luminance"), sample.luminance}
    };
    emit rangeSampleReady(lastRangeSample_);

    MaskComponentState* targetComp = nullptr;
    for (auto& layer : mutableMaskStack().layers) {
        if (layer.id != rangeSampleLayerId_) continue;
        for (auto& c : layer.components) {
            if (c.id == rangeSampleCompId_) {
                targetComp = &c;
                break;
            }
        }
        break;
    }
    if (targetComp == nullptr) return;
    auto& comp = *targetComp;
    if (comp.kind == MaskComponentKind::ColorRange) {
        owner_->recordHistoryBefore(QStringLiteral("采样颜色范围"), {}, false);
        comp.colorRange.srcHue = static_cast<float>(sample.hueDeg);
        comp.colorRange.srcSaturation = static_cast<float>(sample.saturationPct / 100.0);
        comp.colorRange.srcLuminance = static_cast<float>(sample.brightnessPct / 100.0);
        comp.colorRange = comp.colorRange.normalized();
        rangeEyedropperActive_ = false;
        commitMaskMutation(false, true);
    } else if (comp.kind == MaskComponentKind::LuminanceRange) {
        owner_->recordHistoryBefore(QStringLiteral("采样亮度范围"), {}, false);
        const float lum = static_cast<float>(std::clamp(sample.luminance, 0.0, 1.0));
        comp.luminanceRange.low = std::clamp(lum - 0.15f, 0.0f, 1.0f);
        comp.luminanceRange.high = std::clamp(lum + 0.15f, 0.0f, 1.0f);
        comp.luminanceRange = comp.luminanceRange.normalized();
        rangeEyedropperActive_ = false;
        commitMaskMutation(false, true);
    }
}

void LocalToolsController::setLocalAdjustment(int layerIndex, const QString& field, double value, bool interactive) {
    if (!ensureValidLayer(layerIndex)) return;
    auto& layer = mutableMaskStack().layers[static_cast<size_t>(layerIndex)];
    LocalAdjustmentsState next = layer.adjustments;
    const float fv = static_cast<float>(std::isfinite(value) ? value : 0.0);
    if (field == QStringLiteral("exposureEv")) next.exposureEv = fv;
    else if (field == QStringLiteral("contrast")) next.contrast = fv;
    else if (field == QStringLiteral("highlights")) next.highlights = fv;
    else if (field == QStringLiteral("shadows")) next.shadows = fv;
    else if (field == QStringLiteral("blackPoint")) next.blackPoint = fv;
    else if (field == QStringLiteral("whitePoint")) next.whitePoint = fv;
    else if (field == QStringLiteral("temperature")) next.temperature = fv;
    else if (field == QStringLiteral("tint")) next.tint = fv;
    else if (field == QStringLiteral("saturation")) next.saturation = fv;
    else if (field == QStringLiteral("hueShift")) next.hueShift = fv;
    else if (field == QStringLiteral("texture")) next.texture = fv;
    else if (field == QStringLiteral("clarity")) next.clarity = fv;
    else if (field == QStringLiteral("dehaze")) next.dehaze = fv;
    else if (field == QStringLiteral("sharpening")) next.sharpening = fv;
    else if (field == QStringLiteral("denoise")) next.denoise = fv;
    else return;

    next = next.normalized();
    const QString gKey = QStringLiteral("mask.%1.%2").arg(QString::fromStdString(layer.id), field);
    if (next == layer.adjustments) {
        if (!interactive) finishInteractiveGesture(gKey, false);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("局部调整"), gKey, interactive);
    layer.adjustments = next;
    commitMaskMutation(interactive, false);
}

void LocalToolsController::setLocalToneCurveCustom(int layerIndex, bool custom) {
    if (!ensureValidLayer(layerIndex)) return;
    auto& tc = mutableMaskStack().layers[static_cast<size_t>(layerIndex)].adjustments.toneCurve;
    const ToneCurveShape next = custom ? (tc.mode == ToneCurveMode::Custom ? tc.normalized() : ToneCurveShape::identityCustom())
                                       : ToneCurveShape::legacy();
    if (next == tc) return;
    owner_->recordHistoryBefore(QStringLiteral("局部曲线"), {}, false);
    tc = next;
    commitMaskMutation(false, false);
}

int LocalToolsController::insertLocalToneCurvePoint(int layerIndex, double x, double y, bool interactive) {
    if (!ensureValidLayer(layerIndex)) return -1;
    auto& layer = mutableMaskStack().layers[static_cast<size_t>(layerIndex)];
    int insertedIdx = -1;
    const ToneCurveShape next = layer.adjustments.toneCurve.inserting(x, y, &insertedIdx);
    const QString gKey = QStringLiteral("mask.%1.curve").arg(QString::fromStdString(layer.id));
    if (next == layer.adjustments.toneCurve) {
        if (!interactive) finishInteractiveGesture(gKey, false);
        return insertedIdx;
    }
    owner_->recordHistoryBefore(QStringLiteral("局部曲线"), gKey, interactive);
    layer.adjustments.toneCurve = next;
    commitMaskMutation(interactive, false);
    return insertedIdx;
}

void LocalToolsController::moveLocalToneCurvePoint(int layerIndex, int ptIndex, double x, double y, bool interactive) {
    if (!ensureValidLayer(layerIndex)) return;
    auto& layer = mutableMaskStack().layers[static_cast<size_t>(layerIndex)];
    const ToneCurveShape next = layer.adjustments.toneCurve.moving(ptIndex, x, y);
    const QString gKey = QStringLiteral("mask.%1.curve").arg(QString::fromStdString(layer.id));
    if (next == layer.adjustments.toneCurve) {
        if (!interactive) finishInteractiveGesture(gKey, false);
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("局部曲线"), gKey, interactive);
    layer.adjustments.toneCurve = next;
    commitMaskMutation(interactive, false);
}

void LocalToolsController::removeLocalToneCurvePoint(int layerIndex, int ptIndex) {
    if (!ensureValidLayer(layerIndex)) return;
    auto& layer = mutableMaskStack().layers[static_cast<size_t>(layerIndex)];
    const ToneCurveShape next = layer.adjustments.toneCurve.removing(ptIndex);
    if (next == layer.adjustments.toneCurve) return;
    owner_->recordHistoryBefore(QStringLiteral("局部曲线"), {}, false);
    layer.adjustments.toneCurve = next;
    commitMaskMutation(false, false);
}

void LocalToolsController::resetLocalToneCurve(int layerIndex) {
    setLocalToneCurveCustom(layerIndex, false);
}

QVariantList LocalToolsController::sampleLocalToneCurvePolyline(int layerIndex, int sampleCount) const {
    ToneCurveState tmp{};
    if (ensureValidLayer(layerIndex)) {
        tmp.master = maskStack().layers[static_cast<size_t>(layerIndex)].adjustments.toneCurve;
    }
    const auto pts = sampleToneCurvePolyline(tmp, ToneCurveChannel::Rgb, std::clamp(sampleCount, 17, 257));
    QVariantList out;
    out.reserve(static_cast<qsizetype>(pts.size()));
    for (const auto& pt : pts) {
        out.append(QVariantMap{{QStringLiteral("x"), pt.x}, {QStringLiteral("y"), pt.y}});
    }
    return out;
}

void LocalToolsController::resetLayerAdjustments(int layerIndex) {
    if (!ensureValidLayer(layerIndex)) return;
    auto& layer = mutableMaskStack().layers[static_cast<size_t>(layerIndex)];
    if (layer.adjustments == LocalAdjustmentsState{}) return;
    owner_->recordHistoryBefore(QStringLiteral("重置局部调整"), {}, false);
    layer.adjustments = LocalAdjustmentsState{};
    commitMaskMutation(false, false);
}

void LocalToolsController::clearAllLocalMasks() {
    if (maskStack().isDefault()) return;
    if (subject_) subject_->clearStackFullNotice();
    owner_->recordHistoryBefore(QStringLiteral("清空全部蒙版"), {}, false);
    mutableMaskStack().layers.clear();
    commitMaskMutation(false, true);
}

}  // namespace rawlab
