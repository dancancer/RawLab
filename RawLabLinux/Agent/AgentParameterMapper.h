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

    // knownMasks 是 Agent 最后看到的蒙版，nullptr 表示没读过。
    static AgentApplyResult applyChanges(
        const QJsonObject& rawChanges,
        DarkroomState& inOutState,
        const CatalogRepository& catalog,
        const QString& mode,
        const QString& units,
        bool confirmLargeJump,
        bool isRaster,
        std::optional<std::pair<double, double>> asShotWb,
        const QString& windowId,
        const LocalMaskStackState* knownMasks,
        std::optional<bool> waveletAvailable = std::nullopt,
        bool aiDenoisePreparing = false
    );

    // 不写进照片的推演（零写入预览）：直接在 inOutState 现有的蒙版上合并，不管 Agent 看过没有。
    static AgentApplyResult applyChanges(
        const QJsonObject& rawChanges,
        DarkroomState& inOutState,
        const CatalogRepository& catalog,
        const QString& mode,
        const QString& units,
        bool confirmLargeJump,
        bool isRaster,
        std::optional<std::pair<double, double>> asShotWb,
        const QString& windowId,
        std::optional<bool> waveletAvailable = std::nullopt,
        bool aiDenoisePreparing = false
    ) {
        return applyChanges(rawChanges, inOutState, catalog, mode, units, confirmLargeJump, isRaster, asShotWb, windowId,
                            &inOutState.params.localMasks, waveletAvailable, aiDenoisePreparing);
    }

    // mask_stack 参数并入 changes；changes 里已有一份非空蒙版列表时两份都留下，由 applyChanges 一起拒绝。
    static void addMaskStack(QJsonObject& changes, const QJsonValue& list, const LocalMaskStackState& storedMasks);

    static QString normalizeFieldAlias(const QString& rawKey);
};

}  // namespace rawlab
