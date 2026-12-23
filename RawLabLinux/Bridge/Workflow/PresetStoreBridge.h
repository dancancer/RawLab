#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

#include <cstdint>
#include <mutex>

namespace rawlab {

struct UserPresetEntry {
    QString id;
    QString name;
    qint64 createdAt = 0;
    qint64 updatedAt = 0;
    QJsonObject payload;
    bool isCorrupt = false;
    QString rawUnusableJson;
};

struct PresetWriteStamp {
    uint64_t presetsNotifySeq = 0u;
    QByteArray presetsJsonSha256;
    bool valid = false;
};

class PresetStoreBridge {
public:
    PresetStoreBridge();

    QString dataDir() const;
    void setDataDir(const QString& dirPath);

    static QString normalizePresetName(const QString& raw);

    bool listPresets(QVector<UserPresetEntry>& outEntries, QString* errorOut = nullptr);

    bool savePreset(
        const QString& rawName,
        const QJsonObject& payload,
        bool overwrite,
        UserPresetEntry* outSaved = nullptr,
        PresetWriteStamp* outStamp = nullptr,
        QString* errorOut = nullptr
    );

    bool renamePreset(
        const QString& id,
        const QString& rawNewName,
        UserPresetEntry* outRenamed = nullptr,
        PresetWriteStamp* outStamp = nullptr,
        QString* errorOut = nullptr
    );

    bool deletePreset(
        const QString& id,
        bool retireId,
        PresetWriteStamp* outStamp = nullptr,
        QString* errorOut = nullptr
    );

private:
    QString presetsDirPath() const;
    QString presetsJsonPath() const;
    QString presetsNotifyPath() const;
    bool openAndMigrateStore(void** outStorePtr, QString* errorOut);
    bool mirrorJsonFromStore(void* storePtr, QByteArray& outSha256, QString* errorOut);
    bool readNativeSnapshot(
        void* storePtr,
        QVector<UserPresetEntry>& outEntries,
        QStringList& outRetiredIds,
        QString* errorOut
    );

    mutable std::mutex ioMutex_;
    QString dataDir_;
    bool migratedOnce_ = false;
    QByteArray lastWrittenJsonSha256_;
};

}  // namespace rawlab
