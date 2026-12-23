#pragma once

#include "AgentProtocolTypes.h"
#include "sony2fuji_c.h"

#include <QImage>
#include <QJsonObject>
#include <QString>

#include <array>
#include <cstdint>
#include <vector>

namespace rawlab {

struct AgentScopeAnchorRequest {
    QString id;
    double x = 0.5;
    double y = 0.5;
    QString kind = QStringLiteral("sample");  // "skin" | "sample"
};

class AgentScopesHelper {
public:
    static std::vector<AgentScopeAnchorRequest> parseAnchorRequests(const QJsonObject& params);

    static QJsonObject serializeDerivedScopes(
        const sony2fuji_agent_scopes& scopes,
        bool includeHistogram = true,
        bool includeSkinAnchor = true,
        const QJsonArray* sampledAnchorsJson = nullptr
    );

    static QJsonObject analyzeImageScopes(
        const QImage& sourceImage,
        const std::array<uint32_t, 768>* cachedRgbBins,
        const QJsonObject& params,
        const QString& windowId
    );
};

}  // namespace rawlab
