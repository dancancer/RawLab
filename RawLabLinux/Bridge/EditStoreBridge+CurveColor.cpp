#include "CatalogModels.h"
#include "CurveColorTypes.h"

#include <QJsonObject>

namespace rawlab::curve_color_store {

void parseCurveColorFromSettings(
    const QJsonObject& settings,
    const MasterRecipeInfo* recipe,
    int effectiveRecipeVer,
    SdrDevelopParams& outParams
) {
    if (settings.value(QStringLiteral("toneCurveConfig")).isObject()) {
        outParams.toneCurve = ToneCurveState::fromStoreJson(
            settings.value(QStringLiteral("toneCurveConfig")).toObject()
        );
    } else if (recipe != nullptr && effectiveRecipeVer >= 4 &&
               recipe->rawRecipe.value(QStringLiteral("curve")).isObject()) {
        outParams.toneCurve = ToneCurveState::fromStoreJson(
            recipe->rawRecipe.value(QStringLiteral("curve")).toObject()
        );
    } else {
        outParams.toneCurve = ToneCurveState{};
    }
    if (outParams.toneCurve.master.mode == ToneCurveMode::Custom) {
        outParams.sCurve = 0.0f;
    }

    if (settings.value(QStringLiteral("colorGrading")).isObject()) {
        outParams.colorGrading = ColorGradingState::fromStoreJson(
            settings.value(QStringLiteral("colorGrading")).toObject()
        );
    } else if (recipe != nullptr && effectiveRecipeVer >= 4 &&
               recipe->rawRecipe.value(QStringLiteral("grading")).isObject()) {
        outParams.colorGrading = ColorGradingState::fromStoreJson(
            recipe->rawRecipe.value(QStringLiteral("grading")).toObject()
        );
    } else {
        outParams.colorGrading = ColorGradingState{};
    }

    if (settings.value(QStringLiteral("hsl")).isObject()) {
        outParams.hsl = HslState::fromStoreJson(
            settings.value(QStringLiteral("hsl")).toObject()
        );
    } else if (recipe != nullptr && effectiveRecipeVer >= 3 &&
               recipe->rawRecipe.value(QStringLiteral("hsl")).isObject()) {
        outParams.hsl = HslState::fromStoreJson(
            recipe->rawRecipe.value(QStringLiteral("hsl")).toObject()
        );
    } else {
        outParams.hsl = HslState{};
    }
}

void writeCurveColorToSettings(const DarkroomState& state, QJsonObject& settings) {
    const bool isRecipe = (state.lookKind == QStringLiteral("recipe")) && !state.lookId.isEmpty();
    const ToneCurveState tc = state.params.toneCurve.normalized();
    const ColorGradingState cg = state.params.colorGrading.normalized();
    const HslState hsl = state.params.hsl.normalized();

    if (!tc.isDefault() || isRecipe) {
        settings.insert(QStringLiteral("toneCurveConfig"), tc.toStoreJson());
    } else {
        settings.remove(QStringLiteral("toneCurveConfig"));
    }
    if (tc.master.mode == ToneCurveMode::Custom) {
        settings.insert(QStringLiteral("toneCurve"), 0.0);
    }

    if (!cg.isDefault() || isRecipe) {
        settings.insert(QStringLiteral("colorGrading"), cg.toStoreJson());
    } else {
        settings.remove(QStringLiteral("colorGrading"));
    }

    if (!hsl.isDefault() || isRecipe) {
        settings.insert(QStringLiteral("hsl"), hsl.toStoreJson());
    } else {
        settings.remove(QStringLiteral("hsl"));
    }
}

}  // namespace rawlab::curve_color_store
