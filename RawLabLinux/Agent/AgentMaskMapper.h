#pragma once

#include "AgentProtocolTypes.h"
#include "Bridge/LocalTools/LocalMaskTypes.h"

#include <QJsonArray>
#include <QJsonValue>

namespace rawlab {

QJsonArray layersWithoutRasterData(const LocalMaskStackState& masks);
bool mentionsRaster(const QJsonValue& value);
LocalMaskStackState masksFromAgent(const QJsonValue& value, const LocalMaskStackState& storedMasks);

}  // namespace rawlab
