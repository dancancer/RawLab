#include "CatalogModels.h"
#include "CurveColorTypes.h"

#include <QJsonObject>

namespace rawlab::curve_color_store {

void parseCurveColorFromSettings(const QJsonObject& settings, SdrDevelopParams& outParams) {
    if (settings.value(QStringLiteral("toneCurveConfig")).isObject()) {
        outParams.toneCurve = ToneCurveState::fromStoreJson(
            settings.value(QStringLiteral("toneCurveConfig")).toObject()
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
    } else {
        outParams.colorGrading = ColorGradingState{};
    }

    if (settings.value(QStringLiteral("hsl")).isObject()) {
        outParams.hsl = HslState::fromStoreJson(
            settings.value(QStringLiteral("hsl")).toObject()
        );
    } else {
        outParams.hsl = HslState{};
    }
}

void writeCurveColorToSettings(const DarkroomState& state, QJsonObject& settings) {
    const ToneCurveState tc = state.params.toneCurve.normalized();
    const ColorGradingState cg = state.params.colorGrading.normalized();
    const HslState hsl = state.params.hsl.normalized();

    if (!tc.isDefault()) {
        settings.insert(QStringLiteral("toneCurveConfig"), tc.toStoreJson());
    } else {
        settings.remove(QStringLiteral("toneCurveConfig"));
    }
    if (tc.master.mode == ToneCurveMode::Custom) {
        settings.insert(QStringLiteral("toneCurve"), 0.0);
    }

    if (!cg.isDefault()) {
        settings.insert(QStringLiteral("colorGrading"), cg.toStoreJson());
    } else {
        settings.remove(QStringLiteral("colorGrading"));
    }

    if (!hsl.isDefault()) {
        settings.insert(QStringLiteral("hsl"), hsl.toStoreJson());
    } else {
        settings.remove(QStringLiteral("hsl"));
    }
}

}  // namespace rawlab::curve_color_store
