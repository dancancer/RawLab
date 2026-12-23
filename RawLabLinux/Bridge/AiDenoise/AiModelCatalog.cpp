#include "AiModelCatalog.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace rawlab {

std::optional<AiModelDescriptor> resolveAiModelDescriptor(
    const QByteArray& catalogJson,
    bool allowLoopbackHttp,
    QString* errorOut
) {
    CoreBlob normalized;
    CoreBlob error;
    const sony2fuji_status status = sony2fuji_ai_model_validate_catalog_json(
        catalogJson.constData(), kLinuxAiModelPlatform, allowLoopbackHttp ? 1 : 0, normalized.out(), error.out()
    );
    if (status != SONY2FUJI_STATUS_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(error.bytes());
        return std::nullopt;
    }

    AiModelDescriptor out;
    out.json = normalized.bytes();
    const QJsonObject root = QJsonDocument::fromJson(out.json).object();
    out.url = QUrl(root.value(QStringLiteral("url")).toString(), QUrl::StrictMode);
    out.archiveName = root.value(QStringLiteral("archiveName")).toString();
    out.manifestSha256 = root.value(QStringLiteral("manifestSha256")).toString();
    out.archiveBytes = static_cast<uint64_t>(root.value(QStringLiteral("archiveBytes")).toInteger());
    out.unpackedBytes = static_cast<uint64_t>(root.value(QStringLiteral("unpackedBytes")).toInteger());
    for (const QJsonValue& value : root.value(QStringLiteral("entries")).toArray()) {
        const QJsonObject entry = value.toObject();
        out.entries.push_back({
            entry.value(QStringLiteral("path")).toString().toStdString(),
            entry.value(QStringLiteral("kind")).toString() == QStringLiteral("directory"),
            static_cast<uint64_t>(entry.value(QStringLiteral("bytes")).toInteger())
        });
    }
    if (!out.url.isValid() || out.manifestSha256.size() != 64 || out.archiveBytes == 0u || out.entries.empty()) {
        if (errorOut) *errorOut = QStringLiteral("Unexpected normalized model descriptor");
        return std::nullopt;
    }
    return out;
}

std::optional<AiModelDescriptor> bundledAiModelDescriptor(QString* errorOut) {
    QFile file(QStringLiteral(":/rawlab/ai-models/catalog.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("AI model catalog is missing from this build");
        return std::nullopt;
    }
    return resolveAiModelDescriptor(file.readAll(), false, errorOut);
}

}  // namespace rawlab
