#pragma once

#include "CatalogModels.h"

#include <QByteArray>
#include <QString>

namespace rawlab {

class EditStoreBridge {
public:
    EditStoreBridge();

    QString dataDir() const { return dataDir_; }
    void setDataDir(const QString& dirPath);

    bool loadPhotoEdit(
        const QString& photoPath,
        const CatalogRepository& catalog,
        DarkroomState& outState,
        QString* errorOut = nullptr
    );

    bool savePhotoEdit(
        const QString& photoPath,
        const DarkroomState& state,
        bool isRaster,
        QString* errorOut = nullptr
    );

    static QString defaultXdgDataDir();

private:
    QString editsJsonPath() const;
    QString clientJsonLockPath() const;
    bool ensureNativeMigrated(QString* errorOut);
    bool readRecordFromDiskJson(
        const QString& canonicalPath,
        QJsonObject& outRecord,
        bool& outFound,
        QString* errorOut
    );
    bool mergeRecordIntoDiskJson(
        const QString& canonicalPath,
        const QJsonObject* updatedRecordOrNull,
        QString* errorOut
    );

    QString dataDir_;
    bool migratedOnce_ = false;
    QByteArray lastWrittenJsonSha256_;
};

}  // namespace rawlab
