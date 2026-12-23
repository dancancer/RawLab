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

    const LensCorrectionState lc = state.params.lensCorrection.normalized(isRaster);
    if (!lc.isDefault()) {
        settings.insert(QStringLiteral("lensCorrection"), lc.toStoreJson(isRaster));
    } else {
        settings.remove(QStringLiteral("lensCorrection"));
    }
    settings.remove(QStringLiteral("lens_correction"));
}

}  // namespace rawlab::geometry_optics_store
