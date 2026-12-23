#include "../CatalogModels.h"
#include "LocalMaskTypes.h"
#include "SpotHealTypes.h"

#include <QJsonObject>

namespace rawlab::local_tools_store {

void parseLocalToolsFromSettings(const QJsonObject& settings, SdrDevelopParams& outParams) {
    if (settings.value(QStringLiteral("localMasks")).isObject()) {
        outParams.localMasks = LocalMaskStackState::fromJson(settings.value(QStringLiteral("localMasks")).toObject());
    } else if (settings.value(QStringLiteral("local_masks")).isObject()) {
        outParams.localMasks = LocalMaskStackState::fromJson(settings.value(QStringLiteral("local_masks")).toObject());
    } else {
        outParams.localMasks = LocalMaskStackState{};
    }

    if (settings.value(QStringLiteral("spotHeal")).isObject()) {
        outParams.spotHeal = SpotHealStackState::fromJson(settings.value(QStringLiteral("spotHeal")).toObject());
    } else if (settings.value(QStringLiteral("spot_heal")).isObject()) {
        outParams.spotHeal = SpotHealStackState::fromJson(settings.value(QStringLiteral("spot_heal")).toObject());
    } else {
        outParams.spotHeal = SpotHealStackState{};
    }
}

void writeLocalToolsToSettings(const DarkroomState& state, QJsonObject& settings) {
    const LocalMaskStackState masks = state.params.localMasks.normalized();
    if (!masks.isDefault()) {
        settings.insert(QStringLiteral("localMasks"), masks.toJson());
    } else {
        settings.remove(QStringLiteral("localMasks"));
    }
    settings.remove(QStringLiteral("local_masks"));

    const SpotHealStackState heal = state.params.spotHeal.normalized();
    if (!heal.isDefault()) {
        settings.insert(QStringLiteral("spotHeal"), heal.toJson());
    } else {
        settings.remove(QStringLiteral("spotHeal"));
    }
    settings.remove(QStringLiteral("spot_heal"));

    if (!masks.isDefault() || !heal.isDefault()) {
        if (!settings.contains(QStringLiteral("schemaVersion")) ||
            settings.value(QStringLiteral("schemaVersion")).toInt(0) < 22) {
            settings.insert(QStringLiteral("schemaVersion"), 22);
        }
    } else if (settings.value(QStringLiteral("schemaVersion")).toInt(0) == 22) {
        settings.remove(QStringLiteral("schemaVersion"));
    }
}

}  // namespace rawlab::local_tools_store
