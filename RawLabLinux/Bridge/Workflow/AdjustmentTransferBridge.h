#pragma once

#include "../CatalogModels.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <optional>
#include <utility>

namespace rawlab {

struct TransferModuleScope {
    bool looks = true;
    bool light = true;
    bool curve = true;
    bool wb = true;
    bool color = true;
    bool detail = true;
    bool effects = true;
    bool geometry = false;
    bool optics = false;
    bool localMasks = false;
    bool spotHeal = false;

    static TransferModuleScope presetDefault() noexcept { return TransferModuleScope{}; }
    static TransferModuleScope copyDefault() noexcept { return TransferModuleScope{}; }
    static TransferModuleScope allSelected() noexcept {
        TransferModuleScope s{};
        s.geometry = true;
        s.optics = true;
        s.localMasks = true;
        s.spotHeal = true;
        return s;
    }

    bool anySelected() const noexcept {
        return looks || light || curve || wb || color || detail || effects ||
               geometry || optics || localMasks || spotHeal;
    }

    QStringList selectedTransferFields(bool includeRecipeRefinements = false, bool includeV6RecipeStyle = false) const;
    QVariantMap toVariantMap() const;
    static TransferModuleScope fromVariantMap(const QVariantMap& map);
};

class AdjustmentTransferBridge {
public:
    static bool buildFullTransferPayload(
        const DarkroomState& state,
        const CatalogRepository& catalog,
        bool isRaster,
        const QString& photoPath,
        QJsonObject& outPayload,
        QString* errorOut = nullptr
    );

    static bool captureTransferPayload(
        const DarkroomState& state,
        const CatalogRepository& catalog,
        bool isRaster,
        const QString& photoPath,
        const TransferModuleScope& scope,
        QJsonObject& outPayload,
        QString* errorOut = nullptr
    );

    static bool validateTransferPayload(
        const QJsonObject& payloadObj,
        QJsonObject* outNormalized = nullptr,
        QString* errorOut = nullptr
    );

    static bool prepareAndApplyTransfer(
        const QJsonObject& payloadObj,
        const DarkroomState& targetState,
        const CatalogRepository& catalog,
        bool targetIsRaster,
        bool targetIsX3f,
        const QString& targetPath,
        std::optional<std::pair<double, double>> asShotWb,
        DarkroomState& outNextState,
        bool& outChanged,
        QString* errorOut = nullptr
    );

    static QString summarizePayloadBrief(const QJsonObject& payloadObj);
    static QString exportSourceFileName(const QString& identifier);

    // Internal shared helpers used across AdjustmentTransferBridge translation units
    static QString consumeBlobString(sony2fuji_blob& blob);
    static QString extractTransferError(sony2fuji_blob& errBlob, sony2fuji_status st);
};

}  // namespace rawlab
