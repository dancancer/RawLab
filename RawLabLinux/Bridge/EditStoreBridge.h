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
#include <string>
#include <thread>
#include <unordered_map>

namespace rawlab {

struct EditWriteStamp {
    uint64_t editsNotifySeq = 0u;
    QByteArray editsJsonSha256;
    bool valid = false;
};

struct EditProvenanceRecord {
    QString sourceKind;
    QString sourceNote;
    qint64 sourceTimestampMs = 0;
};

struct EditSnapshotSummary {
    QString snapshotId;
    QString photoKey;
    QString rendition;
    QString name;
    qint64 createdAtMs = 0;
    QJsonObject payload;
};

class EditStoreBridge {
public:
    using SaveCompleteCallback = std::function<void(
        uint64_t epoch,
        const QString& photoPath,
        bool ok,
        bool skipped,
        const EditWriteStamp& stamp,
        const QString& error
    )>;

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
        QString* errorOut = nullptr,
        EditWriteStamp* outStamp = nullptr,
        const CaptureSharpeningSettings& baselineCs = CaptureSharpeningSettings::v4LegacyDefault(),
        const WaveletDenoiseState& baselineWavelet = WaveletDenoiseState::legacyDefault()
    );

    bool savePhotoEditWithProvenance(
        const QString& photoPath,
        const DarkroomState& state,
        bool isRaster,
        const EditProvenanceRecord& provenance,
        QString* errorOut = nullptr,
        EditWriteStamp* outStamp = nullptr,
        const CaptureSharpeningSettings& baselineCs = CaptureSharpeningSettings::v4LegacyDefault(),
        const WaveletDenoiseState& baselineWavelet = WaveletDenoiseState::legacyDefault()
    );

    bool ensurePreAgentBaselineSnapshot(
        const QString& photoPath,
        const DarkroomState& preEditState,
        bool isRaster,
        const QString& baseName,
        EditSnapshotSummary& outSnapshot,
        QString* errorOut = nullptr
    );

    bool loadSnapshotState(
        const QString& photoPath,
        const QString& snapshotId,
        const CatalogRepository& catalog,
        DarkroomState& outState,
        QString* errorOut = nullptr
    );

    bool readPhotoProvenance(
        const QString& photoPath,
        EditProvenanceRecord& outProvenance,
        QString* errorOut = nullptr
    );

    uint64_t bumpSaveEpoch() noexcept { return latestSaveEpoch_.fetch_add(1u, std::memory_order_acq_rel) + 1u; }
    uint64_t bumpPhotoSaveEpoch(const QString& photoPath);
    uint64_t currentSaveEpoch() const noexcept { return latestSaveEpoch_.load(std::memory_order_acquire); }
    uint64_t enqueueSaveAsync(
        const QString& photoPath,
        const DarkroomState& state,
        bool isRaster,
        SaveCompleteCallback onDone = {},
        const CaptureSharpeningSettings& baselineCs = CaptureSharpeningSettings::v4LegacyDefault(),
        const WaveletDenoiseState& baselineWavelet = WaveletDenoiseState::legacyDefault()
    );
    bool drainPendingSaves(int timeoutMs = 5000);

    static QString defaultXdgDataDir();
    static uint64_t readNotifyFileSequence(const QString& notifyPath);

private:
    struct AsyncSaveTask {
        uint64_t epoch = 0u;
        std::string canonicalKey;
        QString photoPath;
        DarkroomState state;
        bool isRaster = false;
        CaptureSharpeningSettings baselineCs = CaptureSharpeningSettings::v4LegacyDefault();
        WaveletDenoiseState baselineWavelet = WaveletDenoiseState::legacyDefault();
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
    static bool buildMergedRecordJson(
        const QString& photoPath,
        const DarkroomState& state,
        bool isRaster,
        QString& outCanonicalPath,
        QJsonObject& outRecord
    );
    static void parseRecordJsonIntoState(
        const QJsonObject& record,
        const CatalogRepository& catalog,
        DarkroomState& outState
    );

    mutable std::mutex ioMutex_;
    QString dataDir_;
    bool migratedOnce_ = false;
    QByteArray lastWrittenJsonSha256_;

    mutable std::mutex saveQueueMutex_;
    std::condition_variable saveQueueCv_;
    std::condition_variable saveIdleCv_;
    std::deque<AsyncSaveTask> saveQueue_;
    std::unordered_map<std::string, uint64_t> latestEpochByPhoto_;
    std::thread saveThread_;
    bool saveThreadShuttingDown_ = false;
    size_t activeSaves_ = 0u;
    std::atomic<uint64_t> latestSaveEpoch_{0u};
};

}  // namespace rawlab
