#include "BatchExportRunner.h"
#include "../DevelopWorker.h"
#include "../../Workspace/WorkspaceFolderModel.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <chrono>
#include <cstdlib>

namespace rawlab {
namespace {

bool isSameCanonicalPath(const QString& a, const QString& b) {
    const QString ca = WorkspaceFolderModel::canonicalizePath(a);
    const QString cb = WorkspaceFolderModel::canonicalizePath(b);
    if (!ca.isEmpty() && !cb.isEmpty() && ca == cb) return true;
    return QDir::cleanPath(QFileInfo(a).absoluteFilePath()) == QDir::cleanPath(QFileInfo(b).absoluteFilePath());
}

QString formatExportStatus(const char* prefix, sony2fuji_status st) {
    const char* msg = sony2fuji_status_message(st);
    return QStringLiteral("%1: %2")
        .arg(QString::fromUtf8(prefix), QString::fromUtf8(msg != nullptr ? msg : "unknown error"));
}

struct SingleExportResult {
    QString status;
    QString outputPath;
    QString message;
    quint64 bytesWritten = 0u;
    std::optional<AiDenoiseState> ai{};
};

SingleExportResult exportSingleBatchItem(
    sony2fuji_session* session,
    const BatchExportItemSpec& item,
    const std::atomic<bool>& cancelRequested,
    const BatchExportRunner::ItemCallback& onItemUpdate,
    int index,
    AiExportPreparer* aiPreparer,
    const std::string& lensDatabasePath
) {
    if (cancelRequested.load(std::memory_order_acquire)) {
        return {QStringLiteral("cancelled"), item.outputPath, QString(), 0u};
    }
    QString finalOutPath = item.outputPath;
    const bool sameAsSource = isSameCanonicalPath(finalOutPath, item.photoPath);
    if (sameAsSource) {
        if (item.conflictPolicy == BatchExportConflictPolicy::SkipExisting) {
            return {QStringLiteral("skipped"), finalOutPath, QString(), 0u};
        }
        if (item.conflictPolicy == BatchExportConflictPolicy::UniqueSuffix) {
            finalOutPath = BatchExportRunner::resolveUniqueOutputPath(finalOutPath);
        } else {
            return {QStringLiteral("failed"), finalOutPath, QStringLiteral("Refusing to overwrite source photo"), 0u};
        }
    } else if (QFileInfo::exists(finalOutPath) || QFileInfo(finalOutPath).isSymLink()) {
        if (item.conflictPolicy == BatchExportConflictPolicy::SkipExisting) {
            return {QStringLiteral("skipped"), finalOutPath, QString(), 0u};
        }
        if (item.conflictPolicy == BatchExportConflictPolicy::UniqueSuffix) {
            finalOutPath = BatchExportRunner::resolveUniqueOutputPath(finalOutPath);
        }
    }
    if (finalOutPath.isEmpty()) {
        return {QStringLiteral("failed"), item.outputPath, QStringLiteral("Unable to allocate unique output filename"), 0u};
    }
    if (isSameCanonicalPath(finalOutPath, item.photoPath)) {
        return {QStringLiteral("failed"), finalOutPath, QStringLiteral("Refusing to overwrite source photo"), 0u};
    }
    if (onItemUpdate) {
        onItemUpdate(BatchExportItemUpdate{index, QStringLiteral("running"), finalOutPath, QString(), 0u, {}});
    }
    if (QFileInfo(finalOutPath).isSymLink()) {
        return {QStringLiteral("failed"), finalOutPath, QStringLiteral("Refusing to write symlink destination"), 0u};
    }
    QDir().mkpath(QFileInfo(finalOutPath).absolutePath());

    sony2fuji_gpu_config gpu{};
    gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
    gpu.struct_size = sizeof(gpu);
    gpu.mode = item.gpuMode;
    (void)sony2fuji_session_set_gpu_config(session, &gpu);

    const std::string inPathUtf8 = item.photoPath.toStdString();
    const std::string outPathUtf8 = finalOutPath.toStdString();
    sony2fuji_buffer rasterBuf{};
    struct RasterGuard {
        sony2fuji_buffer* b;
        ~RasterGuard() { if (b && b->data) sony2fuji_release_buffer(b); }
    } rGuard{&rasterBuf};

    if (item.isRaster) {
        const sony2fuji_status loadSt =
            sony2fuji_load_display_sdr_base(inPathUtf8.c_str(), 0u, &rasterBuf, nullptr, nullptr, nullptr);
        if (loadSt != SONY2FUJI_STATUS_OK || rasterBuf.data == nullptr) {
            if (cancelRequested.load(std::memory_order_acquire) || loadSt == SONY2FUJI_STATUS_CANCELLED) {
                return {QStringLiteral("cancelled"), finalOutPath, QString(), 0u};
            }
            return {QStringLiteral("failed"), finalOutPath, formatExportStatus("Load failed", loadSt), 0u};
        }
    }

    // 先完成这张照片的 AI 处理；做不到就让它失败并说明原因，不去掉 AI 继续导出。
    AiSessionConfig ai;
    if (item.usesAi) {
        if (!aiPreparer) {
            return {QStringLiteral("failed"), finalOutPath, formatExportStatus("Export failed", SONY2FUJI_STATUS_AI_NOT_READY), 0u};
        }
        const AiDenoiseState outcome = aiPreparer->prepare(
            inPathUtf8, item.editStateJson, lensDatabasePath,
            [&](int phase, uint64_t completed, uint64_t total) {
                if (onItemUpdate) {
                    onItemUpdate(BatchExportItemUpdate{
                        index, QStringLiteral("running"), finalOutPath, QString(), 0u, AiPreparing{phase, completed, total}
                    });
                }
                return !cancelRequested.load(std::memory_order_acquire);
            },
            ai
        );
        if (cancelRequested.load(std::memory_order_acquire)) {
            return {QStringLiteral("cancelled"), finalOutPath, QString(), 0u};
        }
        if (!aiPhotoApplied(outcome)) return {QStringLiteral("failed"), finalOutPath, QString(), 0u, outcome};
    }
    if (const sony2fuji_status aiSt = configureAiSession(session, ai); aiSt != SONY2FUJI_STATUS_OK) {
        return {QStringLiteral("failed"), finalOutPath, QString(), 0u,
                AiFailed{AiFailed::Stage::Prepare, aiSessionError(session, aiSt), {}}};
    }
    const sony2fuji_status applySt = sony2fuji_apply_params_json(session, item.editStateJson.c_str());
    if (applySt != SONY2FUJI_STATUS_OK) {
        return {QStringLiteral("failed"), finalOutPath, formatExportStatus("Parameter commit failed", applySt), 0u};
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.intent = SONY2FUJI_INTENT_FINAL;
    opts.output_target = SONY2FUJI_TARGET_FILE;
    opts.output_format = item.outputFormat;
    opts.output_path = outPathUtf8.c_str();
    opts.jpeg_quality = std::clamp(item.jpegQuality, 1u, 100u);
    opts.metadata_privacy_flags = item.metadataPrivacyFlags;
    opts.size_mode = (item.longEdge > 0u) ? SONY2FUJI_SIZE_LIMIT_LONG_EDGE : SONY2FUJI_SIZE_NATIVE;
    opts.long_edge = item.longEdge;
    opts.input_path = inPathUtf8.c_str();
    if (item.isRaster) {
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_pixel_format = rasterBuf.pixel_format;
        opts.input_pixels = rasterBuf.data;
        opts.input_width = rasterBuf.width;
        opts.input_height = rasterBuf.height;
        opts.input_is_linear = 0;
    } else {
        opts.input_type = SONY2FUJI_INPUT_RAW;
    }

    const bool existedBefore = QFileInfo::exists(finalOutPath);
    const sony2fuji_status renderSt = sony2fuji_session_render_committed(session, &opts, nullptr, nullptr);
    if (renderSt == SONY2FUJI_STATUS_OK) {
        const QFileInfo outFi(finalOutPath);
        return {QStringLiteral("succeeded"), finalOutPath, QString(), outFi.exists() ? static_cast<quint64>(outFi.size()) : 0u};
    }
    if (cancelRequested.load(std::memory_order_acquire) || renderSt == SONY2FUJI_STATUS_CANCELLED) {
        if (!existedBefore && QFileInfo::exists(finalOutPath)) (void)QFile::remove(finalOutPath);
        return {QStringLiteral("cancelled"), finalOutPath, QString(), 0u};
    }
    if (!existedBefore && QFileInfo::exists(finalOutPath)) (void)QFile::remove(finalOutPath);
    if (renderSt == SONY2FUJI_STATUS_AI_NOT_READY) {
        return {QStringLiteral("failed"), finalOutPath, QString(), 0u,
                AiFailed{AiFailed::Stage::Prepare, aiSessionError(session, renderSt), {}}};
    }
    return {QStringLiteral("failed"), finalOutPath, formatExportStatus("Export failed", renderSt), 0u};
}

}  // namespace

BatchExportRunner::BatchExportRunner() = default;

BatchExportRunner::~BatchExportRunner() {
    cancel();
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
}

int BatchExportRunner::cancelCallback(void* userData) noexcept {
    auto* self = static_cast<BatchExportRunner*>(userData);
    return (self != nullptr && self->cancelRequested_.load(std::memory_order_acquire)) ? 1 : 0;
}

QString BatchExportRunner::resolveUniqueOutputPath(const QString& desiredPath) {
    const QFileInfo fi(desiredPath);
    if (!fi.exists() && !fi.isSymLink()) {
        return desiredPath;
    }
    const QDir dir = fi.absoluteDir();
    const QString base = fi.completeBaseName();
    const QString ext = fi.suffix();
    for (int i = 1; i < 10000; ++i) {
        const QString name = ext.isEmpty()
            ? QStringLiteral("%1_%2").arg(base).arg(i)
            : QStringLiteral("%1_%2.%3").arg(base).arg(i).arg(ext);
        const QString cand = dir.filePath(name);
        const QFileInfo cfi(cand);
        if (!cfi.exists() && !cfi.isSymLink()) {
            return cand;
        }
    }
    return {};
}

bool BatchExportRunner::start(
    std::vector<BatchExportItemSpec> items,
    ItemCallback onItemUpdate,
    FinishedCallback onFinished,
    std::shared_ptr<AiExportPreparer> aiPreparer
) {
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (running_.load(std::memory_order_acquire)) {
        return false;
    }
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
    cancelRequested_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    workerThread_ = std::thread(
        &BatchExportRunner::runLoop,
        this,
        std::move(items),
        std::move(onItemUpdate),
        std::move(onFinished),
        std::move(aiPreparer)
    );
    return true;
}

void BatchExportRunner::cancel() {
    cancelRequested_.store(true, std::memory_order_release);
}

bool BatchExportRunner::waitForFinished(int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeoutMs));
    while (running_.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
    return true;
}

void BatchExportRunner::runLoop(
    std::vector<BatchExportItemSpec> items,
    ItemCallback onItemUpdate,
    FinishedCallback onFinished,
    std::shared_ptr<AiExportPreparer> aiPreparer
) {
    int succeeded = 0;
    int failed = 0;
    int skipped = 0;
    const std::string lensDbPath = DevelopWorker::discoverLensDatabasePath();

    sony2fuji_session* session = nullptr;
    if (sony2fuji_session_create(&session) != SONY2FUJI_STATUS_OK || session == nullptr) {
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            ++failed;
            if (onItemUpdate) {
                onItemUpdate(BatchExportItemUpdate{
                    i, QStringLiteral("failed"), items[static_cast<size_t>(i)].outputPath,
                    QStringLiteral("Failed to create export session"), 0u, {}
                });
            }
        }
        running_.store(false, std::memory_order_release);
        if (onFinished) onFinished(false, succeeded, failed, skipped);
        return;
    }

    if (!lensDbPath.empty()) {
        (void)sony2fuji_session_set_lens_database(session, lensDbPath.c_str());
    }
    (void)sony2fuji_session_set_cancellation_callback(session, &BatchExportRunner::cancelCallback, this);

    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
        const SingleExportResult r = exportSingleBatchItem(
            session, items[static_cast<size_t>(i)], cancelRequested_, onItemUpdate, i, aiPreparer.get(), lensDbPath
        );
        if (r.status == QStringLiteral("succeeded")) ++succeeded;
        else if (r.status == QStringLiteral("skipped")) ++skipped;
        else if (r.status == QStringLiteral("failed")) ++failed;
        if (onItemUpdate) {
            onItemUpdate(BatchExportItemUpdate{i, r.status, r.outputPath, r.message, r.bytesWritten, r.ai});
        }
    }

    (void)sony2fuji_session_set_cancellation_callback(session, nullptr, nullptr);
    (void)sony2fuji_session_destroy(session);
    const bool wasCancelled = cancelRequested_.load(std::memory_order_acquire);
    running_.store(false, std::memory_order_release);
    if (onFinished) {
        onFinished(wasCancelled, succeeded, failed, skipped);
    }
}

}  // namespace rawlab
