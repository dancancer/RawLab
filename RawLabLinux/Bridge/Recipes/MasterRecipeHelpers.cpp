#include "MasterRecipeHelpers.h"

#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

void clearRecipeStyleFields(DarkroomState& state) {
    state.params.contrast = 0.0f;
    state.params.saturation = 0.0f;
    state.params.sCurve = 0.0f;
    state.params.toneCurve = ToneCurveState{};
    state.params.blackPoint = 0.0f;
    state.params.whitePoint = 0.0f;
    state.params.vibrance = 0.0f;
    state.params.colorGrading = ColorGradingState{};
    state.params.hsl = HslState{};
    state.params.effects.resetAtmosphere();
    state.params.effects.resetGrain();
    state.params.effects.resetHalation();
    state.params.effects.resetBloom();
    state.opticalDiffusion = AnalogDiffusionState{};
    state.filmEmulsion = AnalogFilmState{};
}

}  // namespace

void resetBaseAdjustmentsToOriginal(
    DarkroomState& state,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb
) {
    state.params.exposureEv = 0.0f;
    state.params.highlights = 0.0f;
    state.params.shadows = 0.0f;
    state.params.wbMode = 0u;
    if (!isRaster && asShotWb.has_value()) {
        state.params.wbTempKelvin = static_cast<float>(std::clamp(asShotWb->first, 2000.0, 50000.0));
        state.params.wbTint = static_cast<float>(std::clamp(asShotWb->second, -150.0, 150.0));
    } else {
        state.params.wbTempKelvin = 6500.0f;
        state.params.wbTint = 0.0f;
    }
}

bool hasNonOriginalBaseAdjustments(const DarkroomState& state, bool isRaster) noexcept {
    if (std::abs(state.params.exposureEv) > 1e-4f ||
        std::abs(state.params.highlights) > 1e-4f ||
        std::abs(state.params.shadows) > 1e-4f) {
        return true;
    }
    if (isRaster) {
        return std::abs(state.params.wbTempKelvin - 6500.0f) > 1e-2f ||
               std::abs(state.params.wbTint) > 1e-3f;
    }
    return state.params.wbMode == static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
}

void applyMasterRecipeToState(
    DarkroomState& state,
    const MasterRecipeInfo& recipe,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb
) {
    const bool wasLegacyRecipe =
        (state.lookKind == QStringLiteral("recipe")) &&
        !state.lookId.isEmpty() &&
        !state.hasActiveRecipeOverlay();
    if (wasLegacyRecipe) {
        state.params.exposureEv = 0.0f;
        state.params.highlights = 0.0f;
        state.params.shadows = 0.0f;
        if (!isRaster && state.params.wbMode == static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE)) {
            state.params.wbTint = 0.0f;
        } else {
            state.params.wbMode = 0u;
            if (!isRaster && asShotWb.has_value()) {
                state.params.wbTempKelvin = static_cast<float>(std::clamp(asShotWb->first, 2000.0, 50000.0));
                state.params.wbTint = static_cast<float>(std::clamp(asShotWb->second, -150.0, 150.0));
            } else {
                state.params.wbTempKelvin = 6500.0f;
                state.params.wbTint = 0.0f;
            }
        }
    }

    state.lookKind = QStringLiteral("recipe");
    state.lookId = recipe.id;
    state.masterRecipeSettingsVersion = recipe.settingsVersion;
    state.recipeOverlay = RecipeOverlayState::fromMasterRecipe(recipe);
    state.params.lookPath.clear();
    state.params.lookStrength = 1.0f;

    state.params.contrast = static_cast<float>(recipe.contrastDelta / 100.0);
    state.params.saturation = static_cast<float>(recipe.saturationDelta / 100.0);
    state.params.sCurve = 0.0f;

    const QJsonObject tone = recipe.rawRecipe.value(QStringLiteral("tone")).toObject();
    state.params.blackPoint = static_cast<float>(tone.value(QStringLiteral("blackPoint")).toDouble(0.0) / 100.0);
    state.params.whitePoint = static_cast<float>(tone.value(QStringLiteral("whitePoint")).toDouble(0.0) / 100.0);
    state.params.vibrance = static_cast<float>(tone.value(QStringLiteral("vibrance")).toDouble(0.0) / 100.0);

    if (recipe.settingsVersion >= 3 && recipe.rawRecipe.value(QStringLiteral("hsl")).isObject()) {
        state.params.hsl = HslState::fromStoreJson(recipe.rawRecipe.value(QStringLiteral("hsl")).toObject());
    } else {
        state.params.hsl = HslState{};
    }
    if (recipe.settingsVersion >= 4 && recipe.rawRecipe.value(QStringLiteral("grading")).isObject()) {
        state.params.colorGrading = ColorGradingState::fromStoreJson(recipe.rawRecipe.value(QStringLiteral("grading")).toObject());
    } else {
        state.params.colorGrading = ColorGradingState{};
    }
    if (recipe.settingsVersion >= 4 && recipe.rawRecipe.value(QStringLiteral("curve")).isObject()) {
        state.params.toneCurve = ToneCurveState::fromStoreJson(recipe.rawRecipe.value(QStringLiteral("curve")).toObject());
    } else {
        state.params.toneCurve = ToneCurveState{};
    }

    const QJsonObject atm = recipe.rawRecipe.value(QStringLiteral("atmosphere")).toObject();
    state.params.effects.clarity = static_cast<float>(atm.value(QStringLiteral("clarity")).toDouble(0.0));
    state.params.effects.dehaze = static_cast<float>(atm.value(QStringLiteral("dehaze")).toDouble(0.0));
    state.params.effects.texture = static_cast<float>(atm.value(QStringLiteral("texture")).toDouble(0.0));

    const QJsonObject gr = recipe.rawRecipe.value(QStringLiteral("grain")).toObject();
    state.params.effects.grainAmount = static_cast<float>(gr.value(QStringLiteral("amount")).toDouble(0.0));
    state.params.effects.grainSize = static_cast<float>(gr.value(QStringLiteral("size")).toDouble(25.0));
    state.params.effects.grainRoughness = static_cast<float>(gr.value(QStringLiteral("roughness")).toDouble(50.0));
    state.params.effects.grainToneCurve = EffectsState::parseGrainToneCurve(gr.value(QStringLiteral("toneCurve")).toString());
    state.params.effects.grainFormatPreset = EffectsState::parseGrainFormatPreset(gr.value(QStringLiteral("formatPreset")).toString());

    const QJsonObject fo = recipe.rawRecipe.value(QStringLiteral("filmOptics")).toObject();
    state.params.effects.halationAmount = static_cast<float>(fo.value(QStringLiteral("halationAmount")).toDouble(0.0));
    state.params.effects.halationThreshold = static_cast<float>(fo.value(QStringLiteral("halationThreshold")).toDouble(75.0));
    state.params.effects.halationRadius = static_cast<float>(fo.value(QStringLiteral("halationRadius")).toDouble(35.0));
    state.params.effects.halationHue = static_cast<float>(fo.value(QStringLiteral("halationHue")).toDouble(0.0));
    state.params.effects.bloomAmount = static_cast<float>(fo.value(QStringLiteral("bloomAmount")).toDouble(0.0));
    state.params.effects.bloomThreshold = static_cast<float>(fo.value(QStringLiteral("bloomThreshold")).toDouble(70.0));
    state.params.effects.bloomRadius = static_cast<float>(fo.value(QStringLiteral("bloomRadius")).toDouble(40.0));

    if (recipe.rawRecipe.value(QStringLiteral("opticalDiffusion")).isObject()) {
        state.opticalDiffusion = AnalogDiffusionState::fromJson(
            recipe.rawRecipe.value(QStringLiteral("opticalDiffusion")).toObject()
        );
    } else {
        state.opticalDiffusion = AnalogDiffusionState{};
    }
    if (recipe.rawRecipe.value(QStringLiteral("filmEmulsion")).isObject()) {
        state.filmEmulsion = AnalogFilmState::fromJson(
            recipe.rawRecipe.value(QStringLiteral("filmEmulsion")).toObject()
        );
    } else {
        state.filmEmulsion = AnalogFilmState{};
    }
}

void clearMasterRecipeFromState(
    DarkroomState& state,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb
) {
    if (state.lookKind != QStringLiteral("recipe")) {
        state.recipeOverlay.reset();
        return;
    }
    const bool hadOverlay = state.hasActiveRecipeOverlay();
    state.recipeOverlay.reset();
    clearRecipeStyleFields(state);
    if (!hadOverlay) {
        state.params.exposureEv = 0.0f;
        state.params.highlights = 0.0f;
        state.params.shadows = 0.0f;
        if (state.params.wbMode == 0u) {
            state.params.wbTempKelvin = (!isRaster && asShotWb.has_value())
                ? static_cast<float>(std::clamp(asShotWb->first, 2000.0, 50000.0))
                : 6500.0f;
            state.params.wbTint = (!isRaster && asShotWb.has_value())
                ? static_cast<float>(std::clamp(asShotWb->second, -150.0, 150.0))
                : 0.0f;
        }
    }
}

AnalogDiffusionState scaleAnalogDiffusionForRecipe(const AnalogDiffusionState& src, double strength) {
    AnalogDiffusionState out = src;
    if (!out.enabled) return out;
    const double s = std::isfinite(strength) ? std::clamp(strength, 0.0, 2.0) : 1.0;
    if (s <= 0.0) {
        out.enabled = false;
        out.intensity = 0.0;
    } else {
        out.intensity = std::clamp(out.intensity * s, 0.0, 3.0);
    }
    return out;
}

AnalogFilmState scaleAnalogFilmForRecipe(const AnalogFilmState& src, double strength) {
    AnalogFilmState out = src;
    if (!out.enabled) return out;
    const double s = std::isfinite(strength) ? std::clamp(strength, 0.0, 2.0) : 1.0;
    if (s <= 0.0) {
        out.enabled = false;
        out.strength = 0.0;
    } else {
        out.strength = std::clamp(out.strength * s, 0.0, 1.0);
    }
    return out;
}

}  // namespace rawlab
