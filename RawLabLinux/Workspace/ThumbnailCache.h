#pragma once

#include <QImage>
#include <QObject>
#include <QQuickPaintedItem>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace rawlab {

struct ThumbnailKey {
    QString canonicalPath;
    QString dataDir;
    qint64 mtimeNs = 0;
    qint64 fileSize = 0;
    int editRevision = 0;

    bool operator==(const ThumbnailKey& other) const noexcept {
        return editRevision == other.editRevision &&
               fileSize == other.fileSize &&
               mtimeNs == other.mtimeNs &&
               dataDir == other.dataDir &&
               canonicalPath == other.canonicalPath;
    }
};

class ThumbnailCache {
public:
    using ReadyCallback = std::function<void(const ThumbnailKey& key, const QImage& image)>;

    static constexpr uint32_t kThumbnailLongEdge = 192u;
    static constexpr size_t kMaxCachedEntries = 256u;
    static constexpr size_t kMaxQueuedJobs = 128u;

    static ThumbnailCache& shared();

    ThumbnailCache();
    ~ThumbnailCache();

    ThumbnailCache(const ThumbnailCache&) = delete;
    ThumbnailCache& operator=(const ThumbnailCache&) = delete;

    bool lookup(
        const QString& photoPath,
        int editRevision,
        const QString& dataDir,
        QImage& outImage,
        ThumbnailKey* outKey = nullptr
    );
    void requestThumbnail(
        const QString& photoPath,
        int editRevision,
        const QString& dataDir,
        uint64_t requestToken,
        ReadyCallback onReady
    );
    void invalidatePhoto(const QString& photoPath);
    void clearAll();
    bool waitForIdle(int timeoutMs = 15000);

    size_t cachedCount() const;
    size_t pendingCount() const;

    static ThumbnailKey makeKey(const QString& photoPath, int editRevision, const QString& dataDir = {});

private:
    struct Job {
        ThumbnailKey key;
        std::string canonicalUtf8;
        std::string cacheKey;
        std::string inflightKey;
        uint64_t generation = 0u;
        uint64_t photoEpoch = 0u;
    };

    struct LruEntry {
        ThumbnailKey key;
        QImage image;
    };

    void ensureWorkersStartedLocked();
    void workerLoop();
    static std::string cacheKeyString(const ThumbnailKey& key);
    static std::string inflightKeyString(const std::string& cacheKey, uint64_t gen, uint64_t photoEpoch);
    QImage decodeThumbnail(const ThumbnailKey& key, void* rawSession);

    mutable std::mutex mutex_;
    std::condition_variable queueCv_;
    std::condition_variable idleCv_;
    std::vector<std::thread> workers_;
    std::deque<Job> queue_;
    std::list<LruEntry> lru_;
    std::unordered_map<std::string, std::list<LruEntry>::iterator> cacheMap_;
    std::unordered_map<std::string, std::vector<ReadyCallback>> inFlightCallbacks_;
    std::unordered_map<std::string, uint64_t> photoEpochs_;
    uint64_t generation_ = 1u;
    std::atomic<bool> shuttingDownAtomic_{false};
    bool shuttingDown_ = false;
    size_t activeWorkers_ = 0u;
};

class ThumbnailItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QString sourcePath READ sourcePath WRITE setSourcePath NOTIFY sourceChanged)
    Q_PROPERTY(int editRevision READ editRevision WRITE setEditRevision NOTIFY sourceChanged)
    Q_PROPERTY(QString dataDir READ dataDir WRITE setDataDir NOTIFY sourceChanged)
    Q_PROPERTY(bool hasThumbnail READ hasThumbnail NOTIFY thumbnailStateChanged)

public:
    explicit ThumbnailItem(QQuickItem* parent = nullptr);
    ~ThumbnailItem() override;

    QString sourcePath() const { return sourcePath_; }
    void setSourcePath(const QString& path);

    int editRevision() const noexcept { return editRevision_; }
    void setEditRevision(int rev);

    QString dataDir() const { return dataDir_; }
    void setDataDir(const QString& dir);

    bool hasThumbnail() const noexcept { return !image_.isNull(); }

    void componentComplete() override;
    void paint(QPainter* painter) override;

signals:
    void sourceChanged();
    void thumbnailStateChanged();

private:
    void scheduleLoad(bool clearOnMiss);
    void applyLoadedImage(uint64_t token, const QImage& img);

    QString sourcePath_;
    int editRevision_ = 0;
    QString dataDir_;
    QImage image_;
    uint64_t requestToken_ = 0u;
};

}  // namespace rawlab
