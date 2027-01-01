#include "DevelopController.h"

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

bool isFiniteClampedEqual(float cur, double nextVal, float lo, float hi, float& outClamped) noexcept {
    const double clean = std::isfinite(nextVal) ? nextVal : static_cast<double>(cur);
    outClamped = static_cast<float>(std::clamp(clean, static_cast<double>(lo), static_cast<double>(hi)));
    return std::abs(outClamped - cur) < 1e-5f;
}

}  // namespace

bool DevelopController::sharpeningModified() const noexcept {
    return state_.params.sharpening > 1e-4f || !state_.params.sharpenV2.isDefault();
}

bool DevelopController::denoiseModified() const noexcept {
    return state_.params.rawNoiseReduction != 0 ||
           state_.params.chromaDenoise != 0 ||
           state_.params.waveletDenoise != WaveletDenoiseState::baseline(state_.params.processingVersion, isRasterPhoto_, isX3fPhoto_, false) ||
           state_.params.aiDenoiseEnabled ||
           state_.params.aiDenoiseStrength != 100.0f ||
           state_.params.aiDenoiseQuality;
}

bool DevelopController::atmosphereModified() const noexcept {
    return !state_.params.effects.isAtmosphereDefault();
}

bool DevelopController::vignetteModified() const noexcept {
    return !state_.params.effects.isVignetteDefault();
}

bool DevelopController::grainModified() const noexcept {
    return !state_.params.effects.isGrainDefault();
}

bool DevelopController::halationModified() const noexcept {
    return !state_.params.effects.isHalationDefault();
}

bool DevelopController::bloomModified() const noexcept {
    return !state_.params.effects.isBloomDefault();
}

bool DevelopController::detailGroupModified() const noexcept {
    return captureSharpeningModified() || sharpeningModified() || denoiseModified();
}

bool DevelopController::effectsGroupModified() const noexcept {
    return !state_.params.effects.isDefault();
}

void DevelopController::applyDetailEffectsMutation(
    bool interactive,
    bool /*refreshCaptureMask*/,
    bool /*refreshSharpenMask*/
) {
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (!hasPhoto_) {
        return;
    }
    scheduleRender(interactive);
    scheduleSave(interactive);
}

void DevelopController::setSharpening(double amount, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("detail.sharpening");
    if (isFiniteClampedEqual(state_.params.sharpening, amount, 0.0f, 2.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("锐化"), gKey, interactive);
    const bool preserveLegacy = state_.params.sharpening > 0.0f &&
                                !state_.params.sharpenV2.luminanceV2 &&
                                state_.params.sharpenV2.isDefault();
    state_.params.sharpening = clamped;
    if (!preserveLegacy && clamped > 0.0f && !state_.params.sharpenV2.luminanceV2) {
        state_.params.sharpenV2.luminanceV2 = true;
    }
    applyDetailEffectsMutation(interactive, false, true);
}

void DevelopController::setSharpenV2Luminance(bool enabled) {
    if (state_.params.sharpenV2.luminanceV2 == enabled) return;
    recordHistoryBefore(QStringLiteral("锐化"), {}, false);
    state_.params.sharpenV2.luminanceV2 = enabled;
    applyDetailEffectsMutation(false, false, true);
}

void DevelopController::setSharpenV2Radius(double radius, bool interactive) {
    float clamped = 1.0f;
    const QString gKey = QStringLiteral("detail.sharpenRadius");
    if (isFiniteClampedEqual(state_.params.sharpenV2.radius, radius, 0.5f, 3.0f, clamped) &&
        state_.params.sharpenV2.luminanceV2) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("锐化"), gKey, interactive);
    state_.params.sharpenV2.radius = clamped;
    state_.params.sharpenV2.luminanceV2 = true;
    applyDetailEffectsMutation(interactive, false, true);
}

void DevelopController::setSharpenV2Detail(double detail, bool interactive) {
    float clamped = 25.0f;
    const QString gKey = QStringLiteral("detail.sharpenDetail");
    if (isFiniteClampedEqual(state_.params.sharpenV2.detail, detail, 0.0f, 100.0f, clamped) &&
        state_.params.sharpenV2.luminanceV2) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("锐化"), gKey, interactive);
    state_.params.sharpenV2.detail = clamped;
    state_.params.sharpenV2.luminanceV2 = true;
    applyDetailEffectsMutation(interactive, false, true);
}

void DevelopController::setSharpenV2Masking(double masking, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("detail.sharpenMasking");
    if (isFiniteClampedEqual(state_.params.sharpenV2.masking, masking, 0.0f, 100.0f, clamped) &&
        state_.params.sharpenV2.luminanceV2) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("锐化"), gKey, interactive);
    state_.params.sharpenV2.masking = clamped;
    state_.params.sharpenV2.luminanceV2 = true;
    applyDetailEffectsMutation(interactive, false, true);
}

void DevelopController::resetSharpening() {
    if (state_.params.sharpening == 0.0f && state_.params.sharpenV2.isDefault()) return;
    recordHistoryBefore(QStringLiteral("重置锐化"), {}, false);
    state_.params.sharpening = 0.0f;
    state_.params.sharpenV2 = SharpenV2State{};
    if (sharpenMaskPreviewActive_) clearMaskPreviews(true);
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::setRawNoiseReduction(int level) {
    const int clamped = isRasterPhoto_ ? 0 : std::clamp(level, 0, 2);
    if (clamped == state_.params.rawNoiseReduction) return;
    recordHistoryBefore(QStringLiteral("降噪"), {}, false);
    state_.params.rawNoiseReduction = clamped;
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::setChromaDenoise(int mode) {
    const int clamped = std::clamp(mode, 0, 2);
    if (clamped == state_.params.chromaDenoise) return;
    recordHistoryBefore(QStringLiteral("降噪"), {}, false);
    state_.params.chromaDenoise = clamped;
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::setWaveletEnabled(bool enabled) {
    if (state_.params.waveletDenoise.enabled == enabled) return;
    recordHistoryBefore(QStringLiteral("降噪"), {}, false);
    state_.params.waveletDenoise.enabled = enabled;
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::applyWaveletPreset(const QString& preset) {
    WaveletDenoiseState next = state_.params.waveletDenoise;
    next.applyPreset(preset);
    if (next == state_.params.waveletDenoise) return;
    recordHistoryBefore(QStringLiteral("降噪"), {}, false);
    state_.params.waveletDenoise = next;
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::setWaveletLuma(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("detail.waveletLuma");
    if (isFiniteClampedEqual(state_.params.waveletDenoise.luma, value, 0.0f, 100.0f, clamped) &&
        state_.params.waveletDenoise.enabled) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("降噪"), gKey, interactive);
    state_.params.waveletDenoise.enabled = true;
    state_.params.waveletDenoise.luma = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setWaveletChroma(double value, bool interactive) {
    float clamped = 46.0f;
    const QString gKey = QStringLiteral("detail.waveletChroma");
    if (isFiniteClampedEqual(state_.params.waveletDenoise.chroma, value, 0.0f, 100.0f, clamped) &&
        state_.params.waveletDenoise.enabled) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("降噪"), gKey, interactive);
    state_.params.waveletDenoise.enabled = true;
    state_.params.waveletDenoise.chroma = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setWaveletCoarse(double value, bool interactive) {
    float clamped = 50.0f;
    const QString gKey = QStringLiteral("detail.waveletCoarse");
    if (isFiniteClampedEqual(state_.params.waveletDenoise.coarse, value, 0.0f, 100.0f, clamped) &&
        state_.params.waveletDenoise.enabled) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("降噪"), gKey, interactive);
    state_.params.waveletDenoise.enabled = true;
    state_.params.waveletDenoise.coarse = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::resetDenoise() {
    // 首次处理还没完成时也要停下，否则重置之后 AI 又会自己打开。
    ai_->resetPhotoTask();
    if (!denoiseModified()) {
        return;
    }
    recordHistoryBefore(QStringLiteral("降噪"), {}, false);
    state_.params.rawNoiseReduction = 0;
    state_.params.chromaDenoise = 0;
    state_.params.waveletDenoise = WaveletDenoiseState::baseline(state_.params.processingVersion, isRasterPhoto_, isX3fPhoto_, false);
    state_.params.aiDenoiseEnabled = false;
    state_.params.aiDenoiseStrength = 100.0f;
    state_.params.aiDenoiseQuality = false;
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::setClarity(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("effects.clarity");
    if (isFiniteClampedEqual(state_.params.effects.clarity, value, -100.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("清晰度"), gKey, interactive);
    state_.params.effects.clarity = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setDehaze(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("effects.dehaze");
    if (isFiniteClampedEqual(state_.params.effects.dehaze, value, -100.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("去朦胧"), gKey, interactive);
    state_.params.effects.dehaze = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setTexture(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("effects.texture");
    if (isFiniteClampedEqual(state_.params.effects.texture, value, -100.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("纹理"), gKey, interactive);
    state_.params.effects.texture = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::resetAtmosphere() {
    if (state_.params.effects.isAtmosphereDefault()) return;
    recordHistoryBefore(QStringLiteral("重置氛围"), {}, false);
    state_.params.effects.resetAtmosphere();
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::setVignetteAmount(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("effects.vignetteAmount");
    if (isFiniteClampedEqual(state_.params.effects.vignetteAmount, value, -100.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("暗角"), gKey, interactive);
    state_.params.effects.vignetteAmount = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setVignetteMidpoint(double value, bool interactive) {
    float clamped = 50.0f;
    const QString gKey = QStringLiteral("effects.vignetteMidpoint");
    if (isFiniteClampedEqual(state_.params.effects.vignetteMidpoint, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("暗角"), gKey, interactive);
    state_.params.effects.vignetteMidpoint = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setVignetteRoundness(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("effects.vignetteRoundness");
    if (isFiniteClampedEqual(state_.params.effects.vignetteRoundness, value, -100.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("暗角"), gKey, interactive);
    state_.params.effects.vignetteRoundness = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setVignetteFeather(double value, bool interactive) {
    float clamped = 50.0f;
    const QString gKey = QStringLiteral("effects.vignetteFeather");
    if (isFiniteClampedEqual(state_.params.effects.vignetteFeather, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("暗角"), gKey, interactive);
    state_.params.effects.vignetteFeather = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setVignetteHighlights(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("effects.vignetteHighlights");
    if (isFiniteClampedEqual(state_.params.effects.vignetteHighlights, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("暗角"), gKey, interactive);
    state_.params.effects.vignetteHighlights = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::resetVignette() {
    if (state_.params.effects.isVignetteDefault()) return;
    recordHistoryBefore(QStringLiteral("重置暗角"), {}, false);
    state_.params.effects.resetVignette();
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::setGrainAmount(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("effects.grainAmount");
    if (isFiniteClampedEqual(state_.params.effects.grainAmount, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("胶片颗粒"), gKey, interactive);
    state_.params.effects.grainAmount = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setGrainSize(double value, bool interactive) {
    float clamped = 25.0f;
    const QString gKey = QStringLiteral("effects.grainSize");
    if (isFiniteClampedEqual(state_.params.effects.grainSize, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("胶片颗粒"), gKey, interactive);
    state_.params.effects.grainSize = clamped;
    state_.params.effects.syncGrainFormatPresetAfterManualEdit();
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setGrainRoughness(double value, bool interactive) {
    float clamped = 50.0f;
    const QString gKey = QStringLiteral("effects.grainRoughness");
    if (isFiniteClampedEqual(state_.params.effects.grainRoughness, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("胶片颗粒"), gKey, interactive);
    state_.params.effects.grainRoughness = clamped;
    state_.params.effects.syncGrainFormatPresetAfterManualEdit();
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setGrainToneCurve(int curve) {
    const uint32_t next = (curve == 1) ? 1u : 0u;
    if (state_.params.effects.grainToneCurve == next) return;
    recordHistoryBefore(QStringLiteral("胶片颗粒"), {}, false);
    state_.params.effects.grainToneCurve = next;
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::setGrainFormatPreset(int preset) {
    const uint32_t next = static_cast<uint32_t>(std::clamp(preset, 0, 2));
    EffectsState updated = state_.params.effects;
    updated.applyGrainFormatPreset(next);
    if (updated == state_.params.effects) return;
    recordHistoryBefore(QStringLiteral("胶片颗粒"), {}, false);
    state_.params.effects = updated;
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::resetGrain() {
    if (state_.params.effects.isGrainDefault()) return;
    recordHistoryBefore(QStringLiteral("重置颗粒"), {}, false);
    state_.params.effects.resetGrain();
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::setHalationAmount(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("effects.halationAmount");
    if (isFiniteClampedEqual(state_.params.effects.halationAmount, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("光晕"), gKey, interactive);
    state_.params.effects.halationAmount = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setHalationThreshold(double value, bool interactive) {
    float clamped = 75.0f;
    const QString gKey = QStringLiteral("effects.halationThreshold");
    if (isFiniteClampedEqual(state_.params.effects.halationThreshold, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("光晕"), gKey, interactive);
    state_.params.effects.halationThreshold = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setHalationRadius(double value, bool interactive) {
    float clamped = 35.0f;
    const QString gKey = QStringLiteral("effects.halationRadius");
    if (isFiniteClampedEqual(state_.params.effects.halationRadius, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("光晕"), gKey, interactive);
    state_.params.effects.halationRadius = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setHalationHue(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("effects.halationHue");
    if (isFiniteClampedEqual(state_.params.effects.halationHue, value, -100.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("光晕"), gKey, interactive);
    state_.params.effects.halationHue = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::resetHalation() {
    if (state_.params.effects.isHalationDefault()) return;
    recordHistoryBefore(QStringLiteral("重置光晕"), {}, false);
    state_.params.effects.resetHalation();
    applyDetailEffectsMutation(false, false, false);
}

void DevelopController::setBloomAmount(double value, bool interactive) {
    float clamped = 0.0f;
    const QString gKey = QStringLiteral("effects.bloomAmount");
    if (isFiniteClampedEqual(state_.params.effects.bloomAmount, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("辉光"), gKey, interactive);
    state_.params.effects.bloomAmount = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setBloomThreshold(double value, bool interactive) {
    float clamped = 70.0f;
    const QString gKey = QStringLiteral("effects.bloomThreshold");
    if (isFiniteClampedEqual(state_.params.effects.bloomThreshold, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("辉光"), gKey, interactive);
    state_.params.effects.bloomThreshold = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::setBloomRadius(double value, bool interactive) {
    float clamped = 40.0f;
    const QString gKey = QStringLiteral("effects.bloomRadius");
    if (isFiniteClampedEqual(state_.params.effects.bloomRadius, value, 0.0f, 100.0f, clamped)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("辉光"), gKey, interactive);
    state_.params.effects.bloomRadius = clamped;
    applyDetailEffectsMutation(interactive, false, false);
}

void DevelopController::resetBloom() {
    if (state_.params.effects.isBloomDefault()) return;
    recordHistoryBefore(QStringLiteral("重置辉光"), {}, false);
    state_.params.effects.resetBloom();
    applyDetailEffectsMutation(false, false, false);
}

}  // namespace rawlab
