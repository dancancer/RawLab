#pragma once

#include "AgentProtocolTypes.h"
#include "Bridge/CatalogModels.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <optional>
#include <utility>

namespace rawlab {

struct AgentApplyResult {
    QStringList appliedFields;
    QStringList clampedFields;
    double exposureDeltaEv = 0.0;
    double shadowsDeltaUi = 0.0;
    std::optional<QJsonObject> maskEditReply;
    bool maskRefused = false;
    QString maskRefusalReason;
    QString maskRefusalDetail;
    QString maskRefusalUi;
};

class AgentParameterMapper {
public:
    static constexpr double kMaxLargeJumpExposureEv = 2.0;
    static constexpr double kMaxLargeJumpShadowsUi = 55.0;

    static QJsonObject buildCapabilitiesPayload(const QString& windowId);

    static QJsonObject snapshotStatePayload(
        const DarkroomState& state,
        const QString& activePhotoPath,
        const QString& windowId,
        bool isRaw,
        bool takeoverLocked,
        const QString& activeSessionId
    );

    static AgentApplyResult applyChanges(
        const QJsonObject& rawChanges,
        DarkroomState& inOutState,
        const CatalogRepository& catalog,
        const QString& mode,
        const QString& units,
        bool confirmLargeJump,
        bool isRaster,
        std::optional<std::pair<double, double>> asShotWb,
        const QString& windowId
    );

    // mask_stack 参数顶替 changes 里的 local.masks；涉及图像蒙版时两份都留下，由 applyChanges 一起拒绝。
    static void addMaskStack(QJsonObject& changes, const QJsonValue& list, const LocalMaskStackState& storedMasks);

    static QString normalizeFieldAlias(const QString& rawKey);
};

}  // namespace rawlab
