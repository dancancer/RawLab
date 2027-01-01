#pragma once

#include "CatalogModels.h"
#include "Store/SharedEditStore.h"

#include <QString>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>

namespace rawlab {

struct EditWriteStamp {
    uint64_t editsNotifySeq = 0u;
    bool valid = false;
};

enum class PhotoIdentityResolutionKind {
    None,
    Exact,
    Relinked,
    Copied,
    NeedsDecision
};

struct PhotoIdentityResolutionInfo {
    PhotoIdentityResolutionKind resolution = PhotoIdentityResolutionKind::None;
    bool found = false;
    QString matchedFromKey;
    int copiedSnapshotCount = 0;
    QString currentFingerprint;
    bool marksCopied = false;

    bool needsDecision() const noexcept { return resolution == PhotoIdentityResolutionKind::NeedsDecision; }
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

    QString dataDir() const;
    void setDataDir(const QString& dirPath);
    std::shared_ptr<SharedEditStore> sharedStore(QString* errorOut = nullptr);
    void releaseSharedStore();

    std::optional<bool> sessionContentChangedDecision() const;
    void setSessionContentChangedDecision(std::optional<bool> adoptPrevious);

    static void parseRecordJsonIntoState(
        const QJsonObject& record,
        const CatalogRepository& catalog,
        DarkroomState& outState
    );

    bool loadPhotoEdit(
        const QString& photoPath,
        const CatalogRepository& catalog,
        DarkroomState& outState,
        QString* errorOut = nullptr,
        bool preferNativeDb = false,
        bool allowCloudDownload = false,
        PhotoIdentityResolutionInfo* outResolution = nullptr
    );

    bool resolvePhotoIdentityOnly(
        const QString& photoPath,
        bool allowCloudDownload,
        PhotoIdentityResolutionInfo& outResolution,
        QString* errorOut = nullptr
    );

    bool applyContentChangedDecision(
        const QString& photoPath,
        const QString& currentFingerprint,
        bool adoptPrevious,
        const CatalogRepository& catalog,
        DarkroomState* outState = nullptr,
        PhotoIdentityResolutionInfo* outResolution = nullptr,
        QString* errorOut = nullptr
    );

    bool savePhotoEdit(
        const QString& photoPath,
        const DarkroomState& state,
        bool isRaster,
        QString* errorOut = nullptr,
        EditWriteStamp* outStamp = nullptr,
        const CaptureSharpeningSettings& baselineCs = CaptureSharpeningSettings::v4LegacyDefault()
    );

    bool savePhotoEditWithProvenance(
        const QString& photoPath,
        const DarkroomState& state,
        bool isRaster,
        const EditProvenanceRecord& provenance,
        QString* errorOut = nullptr,
        EditWriteStamp* outStamp = nullptr,
        const CaptureSharpeningSettings& baselineCs = CaptureSharpeningSettings::v4LegacyDefault()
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
        const CaptureSharpeningSettings& baselineCs = CaptureSharpeningSettings::v4LegacyDefault()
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
        SaveCompleteCallback onDone;
    };

    void ensureSaveThreadLocked();
    void saveWorkerLoop();
    static QString editsJsonPathFor(const QString& dataDir);
    static bool readRecordFromDiskJson(
        const QString& dataDir,
        const QString& canonicalPath,
        QJsonObject& outRecord,
        bool& outFound,
        QString* errorOut
    );
    static bool buildMergedRecordJson(
        const QString& photoPath,
        const DarkroomState& state,
        bool isRaster,
        QString& outCanonicalPath,
        QJsonObject& outRecord
    );

    // 仅保护 dataDir_ 与 sharedStore_ 成员本身；绝不包住 resolve / backfill / backup 等慢盘调用。
    mutable std::mutex ioMutex_;
    QString dataDir_;
    std::shared_ptr<SharedEditStore> sharedStore_;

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
