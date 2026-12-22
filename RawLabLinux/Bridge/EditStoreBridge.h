#pragma once

#include "CatalogModels.h"

#include <QByteArray>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace rawlab {

class EditStoreBridge {
public:
    using SaveCompleteCallback = std::function<void(uint64_t epoch, const QString& photoPath, bool ok, const QString& error)>;

    EditStoreBridge();
    ~EditStoreBridge();

    EditStoreBridge(const EditStoreBridge&) = delete;
    EditStoreBridge& operator=(const EditStoreBridge&) = delete;

    QString dataDir() const { return dataDir_; }
    void setDataDir(const QString& dirPath);

    bool loadPhotoEdit(
        const QString& photoPath,
        const CatalogRepository& catalog,
        DarkroomState& outState,
        QString* errorOut = nullptr,
        bool preferNativeDb = false
    );

    bool savePhotoEdit(
        const QString& photoPath,
        const DarkroomState& state,
        bool isRaster,
        QString* errorOut = nullptr
    );

    uint64_t bumpSaveEpoch() noexcept { return latestSaveEpoch_.fetch_add(1u, std::memory_order_acq_rel) + 1u; }
    uint64_t currentSaveEpoch() const noexcept { return latestSaveEpoch_.load(std::memory_order_acquire); }
    uint64_t enqueueSaveAsync(
        const QString& photoPath,
        const DarkroomState& state,
        bool isRaster,
        SaveCompleteCallback onDone = {}
    );
    size_t inFlightSaveCount() const noexcept;
    bool drainPendingSaves(int timeoutMs = 5000);

    static QString defaultXdgDataDir();

private:
    struct AsyncSaveTask {
        uint64_t epoch = 0u;
        QString photoPath;
        DarkroomState state;
        bool isRaster = false;
        SaveCompleteCallback onDone;
    };

    void ensureSaveThreadLocked();
    void saveWorkerLoop();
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

    mutable std::mutex ioMutex_;
    QString dataDir_;
    bool migratedOnce_ = false;
    QByteArray lastWrittenJsonSha256_;

    mutable std::mutex saveQueueMutex_;
    std::condition_variable saveQueueCv_;
    std::condition_variable saveIdleCv_;
    std::deque<AsyncSaveTask> saveQueue_;
    std::thread saveThread_;
    bool saveThreadShuttingDown_ = false;
    size_t activeSaves_ = 0u;
    std::atomic<uint64_t> latestSaveEpoch_{0u};
};

}  // namespace rawlab
