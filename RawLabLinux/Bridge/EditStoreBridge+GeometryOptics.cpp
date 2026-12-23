#include "CatalogModels.h"
#include "GeometryOpticsTypes.h"

#include <QJsonObject>

namespace rawlab::geometry_optics_store {

void parseGeometryOpticsFromSettings(const QJsonObject& settings, SdrDevelopParams& outParams) {
    if (settings.value(QStringLiteral("geometry")).isObject()) {
        outParams.geometry = GeometryState::fromStoreJson(settings.value(QStringLiteral("geometry")).toObject());
    } else {
        outParams.geometry = GeometryState{};
    }

    if (settings.value(QStringLiteral("lensCorrection")).isObject()) {
        outParams.lensCorrection = LensCorrectionState::fromStoreJson(
            settings.value(QStringLiteral("lensCorrection")).toObject()
        );
    } else if (settings.value(QStringLiteral("lens_correction")).isObject()) {
        outParams.lensCorrection = LensCorrectionState::fromStoreJson(
            settings.value(QStringLiteral("lens_correction")).toObject()
        );
    } else {
        outParams.lensCorrection = LensCorrectionState{};
    }
}

void writeGeometryOpticsToSettings(const DarkroomState& state, bool isRaster, QJsonObject& settings) {
    const GeometryState g = state.params.geometry.normalized();
    if (!g.isDefault()) {
        settings.insert(QStringLiteral("geometry"), g.toStoreJson());
    } else {
        settings.remove(QStringLiteral("geometry"));
    }

    const QJsonObject origLens = state.preservedSettings.value(QStringLiteral("lensCorrection")).isObject()
        ? state.preservedSettings.value(QStringLiteral("lensCorrection")).toObject()
        : state.preservedSettings.value(QStringLiteral("lens_correction")).toObject();

    const LensCorrectionState lc = state.params.lensCorrection.normalized(isRaster);
    if (isRaster) {
        QJsonObject merged = origLens;
        const auto updateDefringeKey = [&](const QString& key, float val, float defVal) {
            if (std::abs(val - defVal) > 1e-5f) merged.insert(key, static_cast<double>(val));
            else merged.remove(key);
        };
        updateDefringeKey(QStringLiteral("defringePurpleAmount"), lc.defringePurpleAmount, LensCorrectionState::kDefaultDefringeAmount);
        updateDefringeKey(QStringLiteral("defringePurpleHue"), lc.defringePurpleHue, LensCorrectionState::kDefaultDefringeHue);
        updateDefringeKey(QStringLiteral("defringeGreenAmount"), lc.defringeGreenAmount, LensCorrectionState::kDefaultDefringeAmount);
        updateDefringeKey(QStringLiteral("defringeGreenHue"), lc.defringeGreenHue, LensCorrectionState::kDefaultDefringeHue);
        merged.remove(QStringLiteral("defringe_purple_amount"));
        merged.remove(QStringLiteral("defringe_purple_hue"));
        merged.remove(QStringLiteral("defringe_green_amount"));
        merged.remove(QStringLiteral("defringe_green_hue"));
        if (!merged.isEmpty()) {
            if (!merged.contains(QStringLiteral("distortion"))) {
                const QJsonObject full = lc.toStoreJson(true);
                for (auto it = full.constBegin(); it != full.constEnd(); ++it) {
                    if (!merged.contains(it.key())) merged.insert(it.key(), it.value());
                }
            }
            settings.insert(QStringLiteral("lensCorrection"), merged);
        } else {
            settings.remove(QStringLiteral("lensCorrection"));
        }
    } else if (!lc.isDefault()) {
        QJsonObject out = lc.toStoreJson(false);
        for (const QString& extraKey : {QStringLiteral("focalLength"), QStringLiteral("cropFactor")}) {
            if (origLens.contains(extraKey) && !out.contains(extraKey)) {
                out.insert(extraKey, origLens.value(extraKey));
            }
        }
        settings.insert(QStringLiteral("lensCorrection"), out);
    } else {
        settings.remove(QStringLiteral("lensCorrection"));
    }
    settings.remove(QStringLiteral("lens_correction"));
}

}  // namespace rawlab::geometry_optics_store
