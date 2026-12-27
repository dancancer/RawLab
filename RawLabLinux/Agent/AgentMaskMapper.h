#pragma once

#include "AgentProtocolTypes.h"
#include "Bridge/LocalTools/LocalMaskTypes.h"
#include "sony2fuji_agent_mask_edit.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

namespace rawlab {

struct AgentMaskEditResolution {
    bool hadMaskPart = false;
    sony2fuji_agent_mask_edit_reason reason = SONY2FUJI_AGENT_MASK_EDIT_OK;
    QString detail;
    int addedLayers = 0;
    int changedLayers = 0;
    int removedLayers = 0;
    LocalMaskStackState stack;

    bool isRefused() const { return hadMaskPart && reason != SONY2FUJI_AGENT_MASK_EDIT_OK; }
    bool hasChanges() const { return addedLayers > 0 || changedLayers > 0 || removedLayers > 0; }
    QString reasonWireString() const;
    QString uiRefusal() const;
    QJsonObject replyObject() const;
};

LocalMaskStackState withMaskIds(const LocalMaskStackState& masks);
QJsonArray layersWithoutRasterData(const LocalMaskStackState& masks);
// knownMasks 是 Agent 最后看到的蒙版，nullptr 表示没读过；传 &storedMasks 就不比较。
AgentMaskEditResolution resolveAgentMaskEdit(
    const QJsonObject& rawChanges, const LocalMaskStackState& storedMasks, const LocalMaskStackState* knownMasks);

}  // namespace rawlab
