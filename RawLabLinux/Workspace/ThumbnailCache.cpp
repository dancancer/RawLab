#include "ThumbnailCache.h"

#include "Bridge/CatalogModels.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/Rfb1Encoder.h"
#include "WorkspaceFolderModel.h"
#include "sony2fuji_c.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QPainter>
#include <QPointer>

#include <algorithm>
#include <chrono>
#include <sys/stat.h>

namespace rawlab {
namespace {

constexpr size_t kThumbnailWorkerThreads = 2u;

int32_t cancelIfShuttingDown(void* userData) {
    const auto* flag = static_cast<const std::atomic<bool>*>(userData);
    return (flag != nullptr && flag->load(std::memory_order_acquire)) ? 1 : 0;
}

void readStatMeta(const QString& path, qint64& outMtimeNs, qint64& outSize) {
    outMtimeNs = 0;
    outSize = 0;
    struct stat st{};
    const QByteArray utf8 = path.toUtf8();
    if (::stat(utf8.constData(), &st) != 0) {
        return;
    }
    outSize = static_cast<qint64>(st.st_size);
#if defined(__APPLE__)
    outMtimeNs = static_cast<qint64>(st.st_mtimespec.tv_sec) * 1000000000LL +
                 static_cast<qint64>(st.st_mtimespec.tv_nsec);
#else
    outMtimeNs = static_cast<qint64>(st.st_mtim.tv_sec) * 1000000000LL +
                 static_cast<qint64>(st.st_mtim.tv_nsec);
#endif
}

QImage copyBufferToImage(const sony2fuji_buffer& buf) {
    if (buf.data == nullptr || buf.width == 0u || buf.height == 0u || buf.stride_bytes == 0u) {
        return {};
    }
    return QImage(
        static_cast<const uchar*>(buf.data),
        static_cast<int>(buf.width),
        static_cast<int>(buf.height),
        static_cast<qsizetype>(buf.stride_bytes),
        QImage::Format_RGBA8888
    ).copy();
}

bool hasVisualEdit(const DarkroomState& st, bool isRaster, bool isX3f) {
    DarkroomState normalized = st;
    normalized.params.rasterInput = isRaster;
    normalized.params.x3fInput = isX3f;
    if (!normalized.isNeutral()) {
        return true;
    }
    return st.params.processingVersion != static_cast<uint32_t>(SONY2FUJI_PROCESSING_FRONTEND_V4) ||
           (!isRaster && !st.params.rawDetail) ||
           (!isRaster && st.params.x3fMode != static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY)) ||
           (!isRaster && st.params.exposureMode != static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY));
}

bool loadSavedEditIfAny(
    const QString& canonicalPath,
    const QString& dataDir,
    CatalogRepository& catalog,
    DarkroomState& outState
) {
    if (dataDir.isEmpty()) {
        return false;
    }
    thread_local EditStoreBridge tlBridge;
    if (tlBridge.dataDir() != dataDir) {
        tlBridge.setDataDir(dataDir);
    }
    return tlBridge.loadPhotoEdit(canonicalPath, catalog, outState, nullptr, true);
}

QImage renderThumbnailWithSession(
    sony2fuji_session* session,
    const QString& canonicalPath,
    sony2fuji_file_kind kind,
    const sony2fuji_buffer* rasterPreview,
    const DarkroomState* savedEdit,
    const CatalogRepository& catalog
) {
    if (session == nullptr) {
        return {};
    }
    const bool isRaster = (kind == SONY2FUJI_FILE_KIND_RASTER);
    const bool isX3f = !isRaster && canonicalPath.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);
    sony2fuji_status commitSt = SONY2FUJI_STATUS_OK;
    if (savedEdit != nullptr && hasVisualEdit(*savedEdit, isRaster, isX3f)) {
        const std::string json = buildCanonicalEditStateJson(*savedEdit, catalog, isRaster, canonicalPath, nullptr);
        commitSt = sony2fuji_apply_params_json(session, json.c_str());
    } else {
        SdrDevelopParams neutral{};
        neutral.rasterInput = isRaster;
        neutral.x3fInput = isX3f;
        neutral.waveletDenoise = WaveletDenoiseState::baseline(neutral.processingVersion, isRaster, isX3f, false);
        if (!isRaster) {
            sony2fuji_x3f_mode x3fMode = SONY2FUJI_X3F_LEGACY;
            if (sony2fuji_x3f_default_mode(canonicalPath.toUtf8().constData(), &x3fMode) == SONY2FUJI_STATUS_OK) {
                neutral.x3fMode = static_cast<uint32_t>(x3fMode);
            }
        }
        const std::vector<uint8_t> frame = encodeFullSnapshot(neutral);
        commitSt = sony2fuji_apply_params_binary(session, frame.data(), frame.size());
    }
    if (commitSt != SONY2FUJI_STATUS_OK) {
        return {};
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
    opts.long_edge = ThumbnailCache::kThumbnailLongEdge;
    opts.preview_long_edge = ThumbnailCache::kThumbnailLongEdge;
    opts.interactive_preview = 1;
    opts.viewport_preview = 1;

    const QByteArray pathUtf8 = canonicalPath.toUtf8();
    if (isRaster && rasterPreview != nullptr && rasterPreview->data != nullptr) {
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_pixel_format = rasterPreview->pixel_format;
        opts.input_pixels = rasterPreview->data;
        opts.input_width = rasterPreview->width;
        opts.input_height = rasterPreview->height;
        opts.input_is_linear = 0;
    } else {
        opts.input_type = SONY2FUJI_INPUT_RAW;
        opts.input_path = pathUtf8.constData();
    }

    sony2fuji_buffer outBuf{};
    const sony2fuji_status st = sony2fuji_session_render_committed(session, &opts, &outBuf, nullptr);
    QImage img = (st == SONY2FUJI_STATUS_OK) ? copyBufferToImage(outBuf) : QImage();
    sony2fuji_release_buffer(&outBuf);
    return img;
}

}  // namespace

ThumbnailCache& ThumbnailCache::shared() {
    static ThumbnailCache instance;
    return instance;
}

ThumbnailCache::ThumbnailCache() = default;

ThumbnailCache::~ThumbnailCache() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shuttingDown_ = true;
        shuttingDownAtomic_.store(true, std::memory_order_release);
        ++generation_;
        queue_.clear();
        inFlightCallbacks_.clear();
    }
    queueCv_.notify_all();
    for (auto& t : workers_) {
        if (t.joinable()) {
            t.join();
        }
    }
    workers_.clear();
}

ThumbnailKey ThumbnailCache::makeKey(const QString& photoPath, int editRevision, const QString& dataDir) {
    ThumbnailKey key{};
    key.canonicalPath = WorkspaceFolderModel::canonicalizePath(photoPath);
    const QString trimmedDir = dataDir.trimmed();
    key.dataDir = trimmedDir.isEmpty() ? QString() : QDir(trimmedDir).absolutePath();
    if (!key.canonicalPath.isEmpty()) {
        readStatMeta(key.canonicalPath, key.mtimeNs, key.fileSize);
    }
    key.editRevision = editRevision;
    return key;
}

std::string ThumbnailCache::cacheKeyString(const ThumbnailKey& key) {
    return QStringLiteral("%1|%2|%3|%4|%5")
        .arg(key.canonicalPath, key.dataDir)
        .arg(key.mtimeNs)
        .arg(key.fileSize)
        .arg(key.editRevision)
        .toStdString();
}

std::string ThumbnailCache::inflightKeyString(const std::string& cacheKey, uint64_t gen, uint64_t photoEpoch) {
    return cacheKey + "#" + std::to_string(gen) + "#" + std::to_string(photoEpoch);
}

bool ThumbnailCache::lookup(
    const QString& photoPath,
    int editRevision,
    const QString& dataDir,
    QImage& outImage,
    ThumbnailKey* outKey
) {
    const ThumbnailKey key = makeKey(photoPath, editRevision, dataDir);
    if (outKey != nullptr) {
        *outKey = key;
    }
    if (key.canonicalPath.isEmpty()) {
        return false;
    }
    const std::string ks = cacheKeyString(key);
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = cacheMap_.find(ks);
    if (it == cacheMap_.end()) {
        return false;
    }
    lru_.splice(lru_.begin(), lru_, it->second);
    outImage = it->second->image;
    return true;
}

void ThumbnailCache::requestThumbnail(
    const QString& photoPath,
    int editRevision,
    const QString& dataDir,
    uint64_t /*requestToken*/,
    ReadyCallback onReady
) {
    const ThumbnailKey key = makeKey(photoPath, editRevision, dataDir);
    if (key.canonicalPath.isEmpty() || !QFileInfo::exists(key.canonicalPath)) {
        if (onReady) onReady(key, QImage());
        return;
    }

    const std::string ks = cacheKeyString(key);
    const std::string canonUtf8 = key.canonicalPath.toStdString();
    QImage hitImage;
    bool cacheHit = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_) {
            return;
        }
        auto cachedIt = cacheMap_.find(ks);
        if (cachedIt != cacheMap_.end()) {
            lru_.splice(lru_.begin(), lru_, cachedIt->second);
            hitImage = cachedIt->second->image;
            cacheHit = true;
        } else {
            ensureWorkersStartedLocked();
            const uint64_t gen = generation_;
            const uint64_t pEpoch = photoEpochs_[canonUtf8];
            const std::string ifKey = inflightKeyString(ks, gen, pEpoch);

            auto inflightIt = inFlightCallbacks_.find(ifKey);
            if (inflightIt != inFlightCallbacks_.end()) {
                if (onReady) {
                    inflightIt->second.push_back(std::move(onReady));
                }
                return;
            }
            std::vector<ReadyCallback> cbs;
            if (onReady) {
                cbs.push_back(std::move(onReady));
            }
            inFlightCallbacks_.emplace(ifKey, std::move(cbs));

            // LIFO visible-first priority with bounded queue cap to prevent scroll thrashing.
            while (queue_.size() >= kMaxQueuedJobs) {
                inFlightCallbacks_.erase(queue_.back().inflightKey);
                queue_.pop_back();
            }
            Job job{};
            job.key = key;
            job.canonicalUtf8 = canonUtf8;
            job.cacheKey = ks;
            job.inflightKey = ifKey;
            job.generation = gen;
            job.photoEpoch = pEpoch;
            queue_.push_front(std::move(job));
        }
    }
    if (cacheHit) {
        if (onReady) onReady(key, hitImage);
        return;
    }
    queueCv_.notify_one();
}

void ThumbnailCache::invalidatePhoto(const QString& photoPath) {
    const QString canon = WorkspaceFolderModel::canonicalizePath(photoPath);
    if (canon.isEmpty()) {
        return;
    }
    const std::string canonUtf8 = canon.toStdString();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++photoEpochs_[canonUtf8];
        for (auto it = queue_.begin(); it != queue_.end(); ) {
            if (it->canonicalUtf8 == canonUtf8) {
                inFlightCallbacks_.erase(it->inflightKey);
                it = queue_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = lru_.begin(); it != lru_.end(); ) {
            if (it->key.canonicalPath == canon) {
                cacheMap_.erase(cacheKeyString(it->key));
                it = lru_.erase(it);
            } else {
                ++it;
            }
        }
    }
    idleCv_.notify_all();
}

void ThumbnailCache::clearAll() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
        queue_.clear();
        inFlightCallbacks_.clear();
        cacheMap_.clear();
        lru_.clear();
    }
    idleCv_.notify_all();
}

bool ThumbnailCache::waitForIdle(int timeoutMs) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idleCv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] {
        return queue_.empty() && activeWorkers_ == 0u;
    });
}

size_t ThumbnailCache::cachedCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cacheMap_.size();
}

size_t ThumbnailCache::pendingCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.size() + activeWorkers_;
}

void ThumbnailCache::ensureWorkersStartedLocked() {
    if (!workers_.empty() || shuttingDown_) {
        return;
    }
    workers_.reserve(kThumbnailWorkerThreads);
    for (size_t i = 0; i < kThumbnailWorkerThreads; ++i) {
        workers_.emplace_back([this] { workerLoop(); });
    }
}

QImage ThumbnailCache::decodeThumbnail(const ThumbnailKey& key, void* rawSession) {
    auto* session = static_cast<sony2fuji_session*>(rawSession);
    const QByteArray pathUtf8 = key.canonicalPath.toUtf8();
    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    if (sony2fuji_detect_file_kind(pathUtf8.constData(), nullptr, nullptr, &kind, nullptr) != SONY2FUJI_STATUS_OK ||
        kind == SONY2FUJI_FILE_KIND_UNKNOWN) {
        return {};
    }

    thread_local CatalogRepository tlCatalog;
    DarkroomState savedEdit{};
    const bool isRaster = (kind == SONY2FUJI_FILE_KIND_RASTER);
    const bool isX3f = !isRaster && key.canonicalPath.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);
    const bool hasSavedEdit =
        loadSavedEditIfAny(key.canonicalPath, key.dataDir, tlCatalog, savedEdit) &&
        hasVisualEdit(savedEdit, isRaster, isX3f);

    if (isRaster) {
        sony2fuji_buffer previewBuf{};
        const sony2fuji_status st = sony2fuji_load_display_sdr_base(
            pathUtf8.constData(),
            kThumbnailLongEdge,
            &previewBuf,
            nullptr,
            nullptr,
            nullptr
        );
        if (st != SONY2FUJI_STATUS_OK || previewBuf.data == nullptr) {
            sony2fuji_release_buffer(&previewBuf);
            return {};
        }
        QImage result;
        if (hasSavedEdit) {
            result = renderThumbnailWithSession(session, key.canonicalPath, kind, &previewBuf, &savedEdit, tlCatalog);
        }
        if (result.isNull()) {
            result = copyBufferToImage(previewBuf);
        }
        sony2fuji_release_buffer(&previewBuf);
        return result;
    }

    return renderThumbnailWithSession(
        session,
        key.canonicalPath,
        kind,
        nullptr,
        hasSavedEdit ? &savedEdit : nullptr,
        tlCatalog
    );
}

void ThumbnailCache::workerLoop() {
    sony2fuji_session* session = nullptr;
    if (sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK && session != nullptr) {
        sony2fuji_gpu_config gpu{};
        gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
        gpu.struct_size = sizeof(gpu);
        gpu.mode = SONY2FUJI_GPU_OFF;
        (void)sony2fuji_session_set_gpu_config(session, &gpu);
        (void)sony2fuji_session_set_cancellation_callback(session, &cancelIfShuttingDown, &shuttingDownAtomic_);
    }

    while (true) {
        Job job{};
        bool staleBeforeDecode = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            queueCv_.wait(lock, [this] { return shuttingDown_ || !queue_.empty(); });
            if (shuttingDown_) {
                break;
            }
            job = std::move(queue_.front());
            queue_.pop_front();
            const uint64_t curPhotoEpoch = photoEpochs_[job.canonicalUtf8];
            staleBeforeDecode = (job.generation != generation_ || job.photoEpoch != curPhotoEpoch);
            ++activeWorkers_;
        }

        QImage decoded;
        if (!staleBeforeDecode) {
            decoded = decodeThumbnail(job.key, session);
        }

        std::vector<ReadyCallback> callbacks;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const uint64_t curPhotoEpoch = photoEpochs_[job.canonicalUtf8];
            const bool stillCurrent = !shuttingDown_ && job.generation == generation_ && job.photoEpoch == curPhotoEpoch;
            if (stillCurrent) {
                if (!decoded.isNull()) {
                    auto existing = cacheMap_.find(job.cacheKey);
                    if (existing != cacheMap_.end()) {
                        existing->second->image = decoded;
                        lru_.splice(lru_.begin(), lru_, existing->second);
                    } else {
                        lru_.push_front(LruEntry{job.key, decoded});
                        cacheMap_.emplace(job.cacheKey, lru_.begin());
                        while (lru_.size() > kMaxCachedEntries) {
                            cacheMap_.erase(cacheKeyString(lru_.back().key));
                            lru_.pop_back();
                        }
                    }
                }
                auto cbIt = inFlightCallbacks_.find(job.inflightKey);
                if (cbIt != inFlightCallbacks_.end()) {
                    callbacks = std::move(cbIt->second);
                    inFlightCallbacks_.erase(cbIt);
                }
            } else {
                inFlightCallbacks_.erase(job.inflightKey);
            }
        }

        // Run callbacks BEFORE clearing activeWorkers_ so waitForIdle() guarantees delivery completion.
        for (const auto& cb : callbacks) {
            if (cb) {
                cb(job.key, decoded);
            }
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (activeWorkers_ > 0u) {
                --activeWorkers_;
            }
        }
        idleCv_.notify_all();
    }

    if (session != nullptr) {
        (void)sony2fuji_session_destroy(session);
    }
}

ThumbnailItem::ThumbnailItem(QQuickItem* parent)
    : QQuickPaintedItem(parent) {
    setAntialiasing(true);
    setOpaquePainting(false);
}

ThumbnailItem::~ThumbnailItem() = default;

void ThumbnailItem::componentComplete() {
    QQuickPaintedItem::componentComplete();
    scheduleLoad(true);
}

void ThumbnailItem::setSourcePath(const QString& path) {
    if (path == sourcePath_) {
        return;
    }
    sourcePath_ = path;
    emit sourceChanged();
    scheduleLoad(true);
}

void ThumbnailItem::setEditRevision(int rev) {
    if (rev == editRevision_) {
        return;
    }
    editRevision_ = rev;
    emit sourceChanged();
    scheduleLoad(false);
}

void ThumbnailItem::setDataDir(const QString& dir) {
    if (dir == dataDir_) {
        return;
    }
    dataDir_ = dir;
    emit sourceChanged();
    scheduleLoad(false);
}

void ThumbnailItem::scheduleLoad(bool clearOnMiss) {
    if (!isComponentComplete()) {
        return;
    }
    const uint64_t token = ++requestToken_;
    if (sourcePath_.isEmpty()) {
        if (!image_.isNull()) {
            image_ = QImage();
            emit thumbnailStateChanged();
            update();
        }
        return;
    }

    QImage cached;
    if (ThumbnailCache::shared().lookup(sourcePath_, editRevision_, dataDir_, cached)) {
        applyLoadedImage(token, cached);
        return;
    }

    if (clearOnMiss && !image_.isNull()) {
        image_ = QImage();
        emit thumbnailStateChanged();
        update();
    }

    QPointer<ThumbnailItem> self(this);
    ThumbnailCache::shared().requestThumbnail(
        sourcePath_,
        editRevision_,
        dataDir_,
        token,
        [self, token](const ThumbnailKey&, const QImage& img) {
            if (auto* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [self, token, img] {
                        if (self) {
                            self->applyLoadedImage(token, img);
                        }
                    },
                    Qt::QueuedConnection
                );
            }
        }
    );
}

void ThumbnailItem::applyLoadedImage(uint64_t token, const QImage& img) {
    if (token != requestToken_) {
        return;
    }
    const bool hadBefore = !image_.isNull();
    image_ = img;
    if (hadBefore != !image_.isNull() || !image_.isNull()) {
        emit thumbnailStateChanged();
    }
    update();
}

void ThumbnailItem::paint(QPainter* painter) {
    if (painter == nullptr || image_.isNull()) {
        return;
    }
    const QRectF bounds = boundingRect();
    if (bounds.width() <= 1.0 || bounds.height() <= 1.0) {
        return;
    }
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
    const QSizeF imgSize(image_.size());
    if (imgSize.width() <= 0.0 || imgSize.height() <= 0.0) {
        return;
    }
    const qreal scale = std::min(bounds.width() / imgSize.width(), bounds.height() / imgSize.height());
    const qreal drawW = imgSize.width() * scale;
    const qreal drawH = imgSize.height() * scale;
    const QRectF target(
        bounds.x() + (bounds.width() - drawW) * 0.5,
        bounds.y() + (bounds.height() - drawH) * 0.5,
        drawW,
        drawH
    );
    painter->drawImage(target, image_);
}

}  // namespace rawlab
