#include "DevelopController.h"
#include "DisplayV5RelativeWhiteBalance.h"

#include <algorithm>
#include <cmath>

namespace rawlab {

QString DevelopController::undoActionText() const {
    const QString base = trKey(QStringLiteral("撤销"));
    if (!canUndo()) return base;
    const QString labelKey = history_.topUndoLabelKey();
    if (labelKey.isEmpty()) return base;
    return QStringLiteral("%1 · %2").arg(base, trKey(labelKey));
}

QString DevelopController::redoActionText() const {
    const QString base = trKey(QStringLiteral("重做"));
    if (!canRedo()) return base;
    const QString labelKey = history_.topRedoLabelKey();
    if (labelKey.isEmpty()) return base;
    return QStringLiteral("%1 · %2").arg(base, trKey(labelKey));
}

void DevelopController::recordHistoryBefore(
    const QString& labelKey,
    const QString& gestureKey,
    bool interactive
) {
    if (!hasPhoto_) return;
    history_.recordBeforeMutation(state_, labelKey, gestureKey, interactive);
}

void DevelopController::finalizeHistoryAfter() {
    if (!hasPhoto_) return;
    history_.finalizeMutation(state_);
    emit historyChanged();
}

void DevelopController::finishHistoryGesture(const QString& gestureKey) {
    if (!hasPhoto_) return;
    if (history_.endGesture(gestureKey, state_)) {
        emit historyChanged();
    }
    updateRenderIndicator();
    if (dirtySave_ && autoSaveTimerEnabled_ && !externalReloadBannerVisible_ && !saveTimer_.isActive()) {
        saveTimer_.start();
    }
}

void DevelopController::clearHistory() {
    const bool hadAny = history_.canUndo() || history_.canRedo();
    history_.clear();
    if (hadAny) {
        emit historyChanged();
    }
}

void DevelopController::undo() {
    if (!hasPhoto_ || (agent_ && agent_->takeoverLocked())) {
        return;
    }
    const EditableSnapshot before = EditableSnapshot::fromState(state_);
    std::vector<std::string> prevLayerIds;
    prevLayerIds.reserve(state_.params.localMasks.layers.size());
    for (const auto& layer : state_.params.localMasks.layers) prevLayerIds.push_back(layer.id);
    const GeometryState prevGeom = state_.params.geometry;
    const LensCorrectionState prevLens = state_.params.lensCorrection;
    const uint32_t prevPv = state_.params.processingVersion;
    const uint32_t prevEm = state_.params.exposureMode;
    const uint32_t prevXm = state_.params.x3fMode;
    const int prevUndo = history_.undoCount();
    if (!history_.undo(state_)) {
        if (history_.undoCount() != prevUndo) {
            emit historyChanged();
        }
        return;
    }
    if (captureSharpeningMaskPreviewActive_ &&
        (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion) ||
         !state_.params.captureSharpening.enabled)) {
        clearMaskPreviews(false);
    }
    emit adjustmentsChanged();
    emit historyChanged();
    if (localTools_) localTools_->onHistoryStateReplaced(prevLayerIds);
    if (loupe_) {
        if (!(prevGeom == state_.params.geometry) || !(prevLens == state_.params.lensCorrection)) {
            loupe_->onGeometryOrLensChanged();
        } else if (prevPv != state_.params.processingVersion ||
                   prevEm != state_.params.exposureMode ||
                   prevXm != state_.params.x3fMode) {
            loupe_->onProcessingSettingsChanged();
        }
    }
    if (localTools_ && before.sameExceptLocalMasks(EditableSnapshot::fromState(state_))) {
        localTools_->scheduleRenderForMaskChange(false);
    } else {
        scheduleRender(false);
    }
    scheduleSave(false);
}

void DevelopController::redo() {
    if (!hasPhoto_ || (agent_ && agent_->takeoverLocked())) {
        return;
    }
    const EditableSnapshot before = EditableSnapshot::fromState(state_);
    std::vector<std::string> prevLayerIds;
    prevLayerIds.reserve(state_.params.localMasks.layers.size());
    for (const auto& layer : state_.params.localMasks.layers) prevLayerIds.push_back(layer.id);
    const GeometryState prevGeom = state_.params.geometry;
    const LensCorrectionState prevLens = state_.params.lensCorrection;
    const uint32_t prevPv = state_.params.processingVersion;
    const uint32_t prevEm = state_.params.exposureMode;
    const uint32_t prevXm = state_.params.x3fMode;
    const int prevUndo = history_.undoCount();
    if (!history_.redo(state_)) {
        if (history_.undoCount() != prevUndo) {
            emit historyChanged();
        }
        return;
    }
    if (captureSharpeningMaskPreviewActive_ &&
        (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion) ||
         !state_.params.captureSharpening.enabled)) {
        clearMaskPreviews(false);
    }
    emit adjustmentsChanged();
    emit historyChanged();
    if (localTools_) localTools_->onHistoryStateReplaced(prevLayerIds);
    if (loupe_) {
        if (!(prevGeom == state_.params.geometry) || !(prevLens == state_.params.lensCorrection)) {
            loupe_->onGeometryOrLensChanged();
        } else if (prevPv != state_.params.processingVersion ||
                   prevEm != state_.params.exposureMode ||
                   prevXm != state_.params.x3fMode) {
            loupe_->onProcessingSettingsChanged();
        }
    }
    if (localTools_ && before.sameExceptLocalMasks(EditableSnapshot::fromState(state_))) {
        localTools_->scheduleRenderForMaskChange(false);
    } else {
        scheduleRender(false);
    }
    scheduleSave(false);
}

void DevelopController::setExposureEv(double value, bool interactive) {
    const double clean = std::isfinite(value) ? value : 0.0;
    const float clamped = static_cast<float>(std::clamp(clean, exposureMinEv(), exposureMaxEv()));
    const QString gKey = QStringLiteral("light.exposure");
    if (std::abs(clamped - state_.params.exposureEv) < 1e-6f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("曝光"), gKey, interactive);
    state_.params.exposureEv = clamped;
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::applyUnitSlider(
    float& field,
    double value,
    bool interactive,
    const QString& labelKey,
    const QString& gestureKey
) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - field) < 1e-6f) {
        if (!interactive) {
            finishHistoryGesture(gestureKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(labelKey, gestureKey, interactive);
    field = clamped;
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setContrast(double value, bool interactive) {
    applyUnitSlider(state_.params.contrast, value, interactive, QStringLiteral("对比度"), QStringLiteral("light.contrast"));
}
void DevelopController::setHighlights(double value, bool interactive) {
    applyUnitSlider(state_.params.highlights, value, interactive, QStringLiteral("高光"), QStringLiteral("light.highlights"));
}
void DevelopController::setShadows(double value, bool interactive) {
    applyUnitSlider(state_.params.shadows, value, interactive, QStringLiteral("阴影"), QStringLiteral("light.shadows"));
}
void DevelopController::setSCurve(double value, bool interactive) {
    if (state_.params.toneCurve.master.mode == ToneCurveMode::Custom) {
        if (!interactive) finishHistoryGesture(QStringLiteral("light.sCurve"));
        return;
    }
    applyUnitSlider(state_.params.sCurve, value, interactive, QStringLiteral("色调曲线"), QStringLiteral("light.sCurve"));
}
void DevelopController::setWhitePoint(double value, bool interactive) {
    applyUnitSlider(state_.params.whitePoint, value, interactive, QStringLiteral("白色色阶"), QStringLiteral("light.whitePoint"));
}
void DevelopController::setBlackPoint(double value, bool interactive) {
    applyUnitSlider(state_.params.blackPoint, value, interactive, QStringLiteral("黑色色阶"), QStringLiteral("light.blackPoint"));
}
void DevelopController::setVibrance(double value, bool interactive) {
    applyUnitSlider(state_.params.vibrance, value, interactive, QStringLiteral("自然饱和度"), QStringLiteral("color.vibrance"));
}
void DevelopController::setSaturation(double value, bool interactive) {
    applyUnitSlider(state_.params.saturation, value, interactive, QStringLiteral("饱和度"), QStringLiteral("color.saturation"));
}

void DevelopController::setWbMode(int mode) {
    const uint32_t nextMode = (mode == static_cast<int>(SONY2FUJI_WB_TEMPERATURE))
        ? static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE)
        : 0u;
    if (nextMode == state_.params.wbMode) {
        return;
    }
    recordHistoryBefore(QStringLiteral("白平衡"), {}, false);
    state_.params.wbMode = nextMode;
    const bool isRecipe = (state_.lookKind == QStringLiteral("recipe"));
    if (nextMode == 0u) {
        state_.params.wbTempKelvin = (!isRasterPhoto_ && hasAsShotWb_) ? asShotTempKelvin_ : 6500.0f;
        if (isRecipe) {
            const MasterRecipeInfo* recipe = catalog_.findMasterRecipe(state_.lookId);
            state_.params.wbTint = (!isRasterPhoto_ && recipe != nullptr)
                ? static_cast<float>(recipe->tintDelta)
                : 0.0f;
        } else {
            state_.params.wbTint = (!isRasterPhoto_ && hasAsShotWb_) ? asShotTint_ : 0.0f;
        }
    } else if (!isRasterPhoto_ && hasAsShotWb_ &&
               std::abs(state_.params.wbTempKelvin - 6500.0f) < 1e-2f &&
               std::abs(state_.params.wbTint) < 1e-3f) {
        state_.params.wbTempKelvin = asShotTempKelvin_;
        if (!isRecipe) {
            state_.params.wbTint = asShotTint_;
        }
    }
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::setWbTempKelvin(double kelvin, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(kelvin) ? kelvin : 6500.0, 2000.0, 50000.0));
    const bool switchingToCustom = (!isRasterPhoto_ && state_.params.wbMode == 0u);
    const QString gKey = QStringLiteral("color.wbTemp");
    if (!switchingToCustom && std::abs(clamped - state_.params.wbTempKelvin) < 1e-3f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("色温"), gKey, interactive);
    if (switchingToCustom) {
        state_.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
        if (hasAsShotWb_ && state_.lookKind != QStringLiteral("recipe")) {
            state_.params.wbTint = asShotTint_;
        }
    }
    state_.params.wbTempKelvin = clamped;
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setWbTint(double tint, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(tint) ? tint : 0.0, -150.0, 150.0));
    const bool switchingToCustom = (!isRasterPhoto_ && state_.params.wbMode == 0u);
    const QString gKey = QStringLiteral("color.wbTint");
    if (!switchingToCustom && std::abs(clamped - state_.params.wbTint) < 1e-4f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("色调"), gKey, interactive);
    if (switchingToCustom) {
        state_.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
        if (hasAsShotWb_) {
            state_.params.wbTempKelvin = asShotTempKelvin_;
        }
    }
    state_.params.wbTint = clamped;
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

QVariantMap DevelopController::wbDisplayState() const {
    using namespace rawlab::display_v5_wb;
    const bool relative = usesRelativeSlider(!isRasterPhoto_, false, static_cast<int>(state_.params.processingVersion));
    QVariantMap m;
    m.insert(QStringLiteral("relative"), relative);
    m.insert(QStringLiteral("tempValue"), relative ? sliderFromKelvin(state_.params.wbTempKelvin) : static_cast<double>(state_.params.wbTempKelvin));
    m.insert(QStringLiteral("tempMin"), relative ? kSliderMin : 2000.0);
    m.insert(QStringLiteral("tempMax"), relative ? kSliderMax : 15000.0);
    m.insert(QStringLiteral("tempStep"), relative ? 1.0 : 10.0);
    m.insert(QStringLiteral("tempDefault"), relative ? 0.0 : 6500.0);
    m.insert(QStringLiteral("tempUnit"), relative ? QString() : QStringLiteral("K"));
    m.insert(QStringLiteral("tintValue"), relative ? clampedTint(state_.params.wbTint) : static_cast<double>(state_.params.wbTint));
    m.insert(QStringLiteral("tintMin"), relative ? kSliderMin : -150.0);
    m.insert(QStringLiteral("tintMax"), relative ? kSliderMax : 150.0);
    return m;
}

void DevelopController::setWbTempDisplayValue(double value, bool interactive) {
    const bool relative = rawlab::display_v5_wb::usesRelativeSlider(
        !isRasterPhoto_, false, static_cast<int>(state_.params.processingVersion));
    setWbTempKelvin(relative ? rawlab::display_v5_wb::kelvinFromSlider(value) : value, interactive);
}

void DevelopController::setWbTintDisplayValue(double value, bool interactive) {
    const bool relative = rawlab::display_v5_wb::usesRelativeSlider(
        !isRasterPhoto_, false, static_cast<int>(state_.params.processingVersion));
    setWbTint(relative ? rawlab::display_v5_wb::clampedTint(value) : value, interactive);
}

void DevelopController::clearRecipeAdjustmentsIfNeeded() {
    if (state_.lookKind != QStringLiteral("recipe")) {
        return;
    }
    state_.params.exposureEv = 0.0f;
    state_.params.contrast = 0.0f;
    state_.params.highlights = 0.0f;
    state_.params.shadows = 0.0f;
    state_.params.sCurve = 0.0f;
    state_.params.toneCurve = ToneCurveState{};
    state_.params.blackPoint = 0.0f;
    state_.params.whitePoint = 0.0f;
    state_.params.vibrance = 0.0f;
    state_.params.saturation = 0.0f;
    state_.params.colorGrading = ColorGradingState{};
    state_.params.hsl = HslState{};
    state_.params.effects.resetAtmosphere();
    state_.params.effects.resetGrain();
    state_.params.effects.resetHalation();
    state_.params.effects.resetBloom();
    if (state_.params.wbMode == 0u) {
        state_.params.wbTempKelvin = (!isRasterPhoto_ && hasAsShotWb_) ? asShotTempKelvin_ : 6500.0f;
        state_.params.wbTint = (!isRasterPhoto_ && hasAsShotWb_) ? asShotTint_ : 0.0f;
    }
}

void DevelopController::setNeutralLook() {
    if (state_.lookKind == QStringLiteral("neutral") && state_.lookId.isEmpty() && state_.params.lookPath.empty()) {
        return;
    }
    recordHistoryBefore(QStringLiteral("中性"), {}, false);
    clearRecipeAdjustmentsIfNeeded();
    state_.lookKind = QStringLiteral("neutral");
    state_.lookId.clear();
    state_.params.lookPath.clear();
    state_.params.lookStrength = 1.0f;
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::applyBundledLook(const QString& lookId) {
    const BundledLookInfo* look = catalog_.findBundledLook(lookId);
    if (look == nullptr || !look->available || look->lutPath.isEmpty()) {
        setErrorMessage(trKey(QStringLiteral("外观不可用")));
        return;
    }
    recordHistoryBefore(QStringLiteral("外观"), {}, false);
    clearRecipeAdjustmentsIfNeeded();
    state_.lookKind = QStringLiteral("builtin");
    state_.lookId = look->id;
    state_.params.lookPath = look->lutPath.toStdString();
    state_.params.lookStrength = 1.0f;
    setErrorMessage({});
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::applyMasterRecipe(const QString& recipeId) {
    const MasterRecipeInfo* recipe = catalog_.findMasterRecipe(recipeId);
    if (recipe == nullptr || recipe->rawRecipe.isEmpty()) {
        setErrorMessage(trKey(QStringLiteral("外观不可用")));
        return;
    }
    recordHistoryBefore(QStringLiteral("外观"), {}, false);
    state_.lookKind = QStringLiteral("recipe");
    state_.lookId = recipe->id;
    state_.masterRecipeSettingsVersion = recipe->settingsVersion;
    state_.params.lookPath.clear();
    state_.params.lookStrength = 1.0f;
    state_.params.exposureEv = static_cast<float>(recipe->exposureDelta);
    state_.params.shadows = static_cast<float>(recipe->shadowsDelta / 100.0);
    state_.params.highlights = static_cast<float>(recipe->highlightsDelta / 100.0);
    state_.params.contrast = static_cast<float>(recipe->contrastDelta / 100.0);
    state_.params.saturation = static_cast<float>(recipe->saturationDelta / 100.0);
    state_.params.sCurve = 0.0f;
    state_.params.wbMode = 0u;
    state_.params.wbTempKelvin = (!isRasterPhoto_ && hasAsShotWb_) ? asShotTempKelvin_ : 6500.0f;
    state_.params.wbTint = isRasterPhoto_ ? 0.0f : static_cast<float>(recipe->tintDelta);
    const QJsonObject tone = recipe->rawRecipe.value(QStringLiteral("tone")).toObject();
    state_.params.blackPoint = static_cast<float>(tone.value(QStringLiteral("blackPoint")).toDouble(0.0) / 100.0);
    state_.params.whitePoint = static_cast<float>(tone.value(QStringLiteral("whitePoint")).toDouble(0.0) / 100.0);
    state_.params.vibrance = static_cast<float>(tone.value(QStringLiteral("vibrance")).toDouble(0.0) / 100.0);

    if (recipe->settingsVersion >= 3 && recipe->rawRecipe.value(QStringLiteral("hsl")).isObject()) {
        state_.params.hsl = HslState::fromStoreJson(recipe->rawRecipe.value(QStringLiteral("hsl")).toObject());
    } else {
        state_.params.hsl = HslState{};
    }
    if (recipe->settingsVersion >= 4 && recipe->rawRecipe.value(QStringLiteral("grading")).isObject()) {
        state_.params.colorGrading = ColorGradingState::fromStoreJson(recipe->rawRecipe.value(QStringLiteral("grading")).toObject());
    } else {
        state_.params.colorGrading = ColorGradingState{};
    }
    if (recipe->settingsVersion >= 4 && recipe->rawRecipe.value(QStringLiteral("curve")).isObject()) {
        state_.params.toneCurve = ToneCurveState::fromStoreJson(recipe->rawRecipe.value(QStringLiteral("curve")).toObject());
    } else {
        state_.params.toneCurve = ToneCurveState{};
    }

    const QJsonObject atm = recipe->rawRecipe.value(QStringLiteral("atmosphere")).toObject();
    state_.params.effects.clarity = static_cast<float>(atm.value(QStringLiteral("clarity")).toDouble(0.0));
    state_.params.effects.dehaze = static_cast<float>(atm.value(QStringLiteral("dehaze")).toDouble(0.0));
    state_.params.effects.texture = static_cast<float>(atm.value(QStringLiteral("texture")).toDouble(0.0));
    const QJsonObject gr = recipe->rawRecipe.value(QStringLiteral("grain")).toObject();
    state_.params.effects.grainAmount = static_cast<float>(gr.value(QStringLiteral("amount")).toDouble(0.0));
    state_.params.effects.grainSize = static_cast<float>(gr.value(QStringLiteral("size")).toDouble(25.0));
    state_.params.effects.grainRoughness = static_cast<float>(gr.value(QStringLiteral("roughness")).toDouble(50.0));
    state_.params.effects.grainToneCurve = EffectsState::parseGrainToneCurve(gr.value(QStringLiteral("toneCurve")).toString());
    state_.params.effects.grainFormatPreset = EffectsState::parseGrainFormatPreset(gr.value(QStringLiteral("formatPreset")).toString());
    const QJsonObject fo = recipe->rawRecipe.value(QStringLiteral("filmOptics")).toObject();
    state_.params.effects.halationAmount = static_cast<float>(fo.value(QStringLiteral("halationAmount")).toDouble(0.0));
    state_.params.effects.halationThreshold = static_cast<float>(fo.value(QStringLiteral("halationThreshold")).toDouble(75.0));
    state_.params.effects.halationRadius = static_cast<float>(fo.value(QStringLiteral("halationRadius")).toDouble(35.0));
    state_.params.effects.halationHue = static_cast<float>(fo.value(QStringLiteral("halationHue")).toDouble(0.0));
    state_.params.effects.bloomAmount = static_cast<float>(fo.value(QStringLiteral("bloomAmount")).toDouble(0.0));
    state_.params.effects.bloomThreshold = static_cast<float>(fo.value(QStringLiteral("bloomThreshold")).toDouble(70.0));
    state_.params.effects.bloomRadius = static_cast<float>(fo.value(QStringLiteral("bloomRadius")).toDouble(40.0));

    setErrorMessage({});
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::setLookStrength(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 1.0, 0.0, 2.0));
    const QString gKey = QStringLiteral("looks.strength");
    if (std::abs(clamped - state_.params.lookStrength) < 1e-6f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("强度"), gKey, interactive);
    state_.params.lookStrength = clamped;
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::updateAnalogOpticalDiffusion(const QVariantMap& patch, bool interactive) {
    const AnalogDiffusionState next = AnalogDiffusionState::fromVariantMap(patch, state_.opticalDiffusion);
    const QString gKey = QStringLiteral("analog.diffusion");
    if (next.toJson(false) == state_.opticalDiffusion.toJson(false)) {
        if (!interactive) finishHistoryGesture(gKey);
        return;
    }
    recordHistoryBefore(QStringLiteral("光学柔焦"), gKey, interactive);
    state_.opticalDiffusion = next;
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::updateAnalogFilmEmulsion(const QVariantMap& patch, bool interactive) {
    const AnalogFilmState next = AnalogFilmState::fromVariantMap(patch, state_.filmEmulsion);
    const QString gKey = QStringLiteral("analog.film");
    if (next.toJson(false) == state_.filmEmulsion.toJson(false)) {
        if (!interactive) finishHistoryGesture(gKey);
        return;
    }
    recordHistoryBefore(QStringLiteral("胶片模拟"), gKey, interactive);
    state_.filmEmulsion = next;
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setProcessingVersion(int version) {
    if (agent_ && agent_->takeoverLocked()) return;
    const uint32_t clamped = static_cast<uint32_t>(std::clamp(version, 1, static_cast<int>(kMaxProcessingVersion)));
    if (clamped == state_.params.processingVersion) return;
    recordHistoryBefore(QStringLiteral("处理版本"), {}, false);
    const bool prevFrontEndV4 = rawlab::supportsRawFrontEndV4(state_.params.processingVersion);
    state_.params.processingVersion = clamped;
    if (!rawlab::supportsRawFrontEndV4(clamped)) {
        state_.params.captureSharpening = CaptureSharpeningSettings::v4LegacyDefault();
        state_.params.rawDetail = true;
        clearMaskPreviews(true);
    } else if (!prevFrontEndV4 && supportsCaptureSharpening()) {
        state_.params.captureSharpening = openBaselineCaptureSharpening_;
        state_.params.rawDetail = openBaselineCaptureSharpening_.enabled;
    }
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (loupe_) loupe_->onProcessingSettingsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        updateRenderIndicator(true);
        scheduleSave(false);
    }
}

void DevelopController::setRawDetail(bool enabled) {
    setCaptureSharpeningEnabled(enabled);
}

void DevelopController::setExposureMode(int mode) {
    if (agent_ && agent_->takeoverLocked()) return;
    const uint32_t clamped = static_cast<uint32_t>(std::clamp(mode, 0, 3));
    if (clamped == state_.params.exposureMode) return;
    recordHistoryBefore(QStringLiteral("曝光基准"), {}, false);
    state_.params.exposureMode = clamped;
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (loupe_) loupe_->onProcessingSettingsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::setX3fMode(int mode) {
    if (agent_ && agent_->takeoverLocked()) return;
    const uint32_t clamped = static_cast<uint32_t>(std::clamp(mode, 0, 1));
    if (clamped == state_.params.x3fMode) return;
    recordHistoryBefore(QStringLiteral("X3F 模式"), {}, false);
    state_.params.x3fMode = clamped;
    if (clamped == static_cast<uint32_t>(SONY2FUJI_X3F_NORMAL)) state_.params.aiDenoiseEnabled = false;
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (loupe_) loupe_->onProcessingSettingsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::resetAdjustments() {
    if (agent_ && agent_->takeoverLocked()) return;
    ai_->resetPhotoTask();
    SdrDevelopParams reset{};
    reset.processingVersion = state_.params.processingVersion;
    reset.x3fMode = state_.params.x3fMode;
    reset.exposureMode = state_.params.exposureMode;
    reset.rasterInput = isRasterPhoto_;
    reset.x3fInput = isX3fPhoto_;
    if (!isRasterPhoto_ && !isX3fPhoto_ && rawlab::supportsRawFrontEndV4(reset.processingVersion)) {
        reset.captureSharpening = openBaselineCaptureSharpening_;
        reset.rawDetail = openBaselineCaptureSharpening_.enabled;
    }
    reset.waveletDenoise = WaveletDenoiseState::baseline(reset.processingVersion, isRasterPhoto_, isX3fPhoto_, false);
    const bool alreadyReset = (reset == state_.params) &&
                              state_.lookKind == QStringLiteral("neutral") &&
                              state_.lookId.isEmpty() &&
                              state_.opticalDiffusion.isDefault() &&
                              state_.filmEmulsion.isDefault();
    if (alreadyReset) {
        return;
    }
    recordHistoryBefore(QStringLiteral("重置全部调整"), {}, false);
    clearMaskPreviews(false);
    cropAspectPreset_ = 0;
    cropAspectLockedRatio_.reset();
    cropAspectSwapped_ = false;
    emit geometryUiChanged();
    state_.params = reset;
    if (!isRasterPhoto_ && hasAsShotWb_) {
        state_.params.wbTempKelvin = asShotTempKelvin_;
        state_.params.wbTint = asShotTint_;
    }
    state_.lookKind = QStringLiteral("neutral");
    state_.lookId.clear();
    state_.opticalDiffusion = AnalogDiffusionState{};
    state_.filmEmulsion = AnalogFilmState{};
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (localTools_) localTools_->onExternalStateReplaced();
    if (loupe_) loupe_->onGeometryOrLensChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        dirtySave_ = true;
        ++editGeneration_;
        (void)flushPendingSave();
    }
}

}  // namespace rawlab
