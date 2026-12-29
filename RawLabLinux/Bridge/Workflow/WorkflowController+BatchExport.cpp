#include "WorkflowController.h"
#include "../DevelopController.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>

#include <algorithm>

namespace rawlab {
namespace {

void detectBatchPhotoKind(const QString& path, bool& outIsRaster, bool& outIsX3f) {
    outIsRaster = false;
    outIsX3f = path.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);
    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    const QByteArray utf8 = path.toUtf8();
    if (sony2fuji_detect_file_kind(utf8.constData(), nullptr, nullptr, &kind, &container) == SONY2FUJI_STATUS_OK) {
        outIsRaster = (kind == SONY2FUJI_FILE_KIND_RASTER);
        if (container == SONY2FUJI_FILE_CONTAINER_X3F) {
            outIsX3f = true;
        }
    }
}

QString sanitizePrefix(const QString& prefix) {
    QString clean;
    clean.reserve(prefix.size());
    for (const QChar ch : prefix.trimmed()) {
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7F || ch == QLatin1Char('/') || ch == QLatin1Char('\\')) {
            continue;
        }
        clean.append(ch);
    }
    while (clean.contains(QStringLiteral(".."))) {
        clean.remove(QStringLiteral(".."));
    }
    clean = clean.trimmed();
    while (clean.startsWith(QLatin1Char('.'))) {
        clean.remove(0, 1);
        clean = clean.trimmed();
    }
    return clean;
}

QStringList resolveBatchOutputPaths(
    const QStringList& targets,
    const QString& cleanDir,
    const QString& prefix,
    const QString& ext
) {
    QHash<QString, int> stemCounts;
    for (const QString& path : targets) {
        const QFileInfo fi(path);
        const QString baseStem = prefix.isEmpty()
            ? fi.completeBaseName()
            : QStringLiteral("%1_%2").arg(prefix, fi.completeBaseName());
        stemCounts[baseStem.toLower()] += 1;
    }

    QStringList outPaths;
    outPaths.reserve(targets.size());
    QSet<QString> claimed;
    for (const QString& path : targets) {
        const QFileInfo fi(path);
        const QString baseStem = prefix.isEmpty()
            ? fi.completeBaseName()
            : QStringLiteral("%1_%2").arg(prefix, fi.completeBaseName());
        QString candStem = baseStem;
        if (stemCounts.value(baseStem.toLower(), 0) > 1 && !fi.suffix().isEmpty()) {
            candStem = QStringLiteral("%1_%2").arg(baseStem, fi.suffix().toUpper());
        }
        QString outPath = QDir(cleanDir).filePath(QStringLiteral("%1.%2").arg(candStem, ext));
        for (int n = 2; claimed.contains(QDir::cleanPath(outPath).toLower()) && n < 10000; ++n) {
            outPath = QDir(cleanDir).filePath(QStringLiteral("%1_%2.%3").arg(candStem).arg(n).arg(ext));
        }
        claimed.insert(QDir::cleanPath(outPath).toLower());
        outPaths.push_back(outPath);
    }
    return outPaths;
}

}  // namespace

QString WorkflowController::defaultBatchOutputDir() const {
    if (!owner_->currentFolderPath_.isEmpty()) {
        return QDir(owner_->currentFolderPath_).filePath(QStringLiteral("Exports"));
    }
    if (!owner_->currentPath_.isEmpty()) {
        return QDir(QFileInfo(owner_->currentPath_).absolutePath()).filePath(QStringLiteral("Exports"));
    }
    return QDir::home().filePath(QStringLiteral("Pictures/RawLabExports"));
}

int WorkflowController::batchTargetCount() const {
    return batchTargetPaths().size();
}

QStringList WorkflowController::batchTargetPaths() const {
    if (!selectedCanonPaths_.isEmpty()) {
        return selectedPhotoPaths();
    }
    const QStringList visible = owner_->workspaceModel_.filteredPhotoPaths();
    if (!visible.isEmpty()) {
        return visible;
    }
    if (owner_->workspaceModel_.totalPhotoCount() == 0 && owner_->hasPhoto() && !owner_->currentPath_.isEmpty()) {
        return {owner_->currentPath_};
    }
    return {};
}

bool WorkflowController::startBatchExport(
    const QString& outputDir,
    const QString& filenamePrefix,
    int conflictPolicy,
    int format,
    int colorSpace,
    int jpegQuality,
    int tiffCompression,
    int longEdge,
    int outputSharpening,
    bool includeLocation,
    bool includeSerials
) {
    if (batchExportRunning_ || batchRunner_.isRunning() ||
        (owner_->agent() && owner_->agent()->takeoverLocked())) {
        return false;
    }
    const QString cleanDir = outputDir.trimmed();
    if (cleanDir.isEmpty()) {
        batchExportStatusMessage_ = owner_->trKey(QStringLiteral("请选择输出目录"));
        emit batchExportChanged();
        return false;
    }
    const QStringList targets = batchTargetPaths();
    if (targets.isEmpty()) {
        batchExportStatusMessage_ = owner_->trKey(QStringLiteral("没有可导出的照片"));
        emit batchExportChanged();
        return false;
    }

    owner_->exitCropToolInternal(true);
    (void)owner_->flushPendingSave();
    QDir().mkpath(cleanDir);

    const QString prefix = sanitizePrefix(filenamePrefix);
    const auto policy = static_cast<BatchExportConflictPolicy>(std::clamp(conflictPolicy, 0, 2));
    const ExportOptions::Format fmt = (format == static_cast<int>(ExportOptions::Format::Tiff16))
        ? ExportOptions::Format::Tiff16 : ExportOptions::Format::Jpeg;
    const QString ext = (fmt == ExportOptions::Format::Tiff16) ? QStringLiteral("tif") : QStringLiteral("jpg");
    const QString activeCanon = owner_->hasPhoto() ? WorkspaceFolderModel::canonicalizePath(owner_->currentPath_) : QString();

    std::vector<BatchExportItemSpec> specs;
    specs.reserve(static_cast<size_t>(targets.size()));
    batchExportItems_.clear();
    batchExportItems_.reserve(targets.size());
    const QStringList resolvedOutputs = resolveBatchOutputPaths(targets, cleanDir, prefix, ext);

    for (int i = 0; i < targets.size(); ++i) {
        const QString& path = targets.at(i);
        const QFileInfo fi(path);
        const QString& outPath = resolvedOutputs.at(i);

        bool isRaster = false;
        bool isX3f = false;
        DarkroomState st{};
        if (!activeCanon.isEmpty() && WorkspaceFolderModel::canonicalizePath(path) == activeCanon) {
            isRaster = owner_->isRasterPhoto_;
            isX3f = owner_->isX3fPhoto_;
            st = owner_->state_;
            // 第一次处理还没完成时，照片里还没写入 AI 开关，但用户已经要求使用它。
            st.params.aiDenoiseEnabled = st.params.aiDenoiseEnabled || owner_->ai_->requested();
        } else {
            detectBatchPhotoKind(path, isRaster, isX3f);
            const bool loaded = owner_->editStore_.loadPhotoEdit(path, owner_->catalog_, st, nullptr, true);
            if (!loaded) {
                st.params.rasterInput = isRaster;
                st.params.x3fInput = isX3f;
                if (!isRaster && !isX3f) {
                    st.params.captureSharpening = owner_->captureSharpeningDefaults_.toNewRawSettings();
                    st.params.rawDetail = st.params.captureSharpening.enabled; st.params.waveletDenoise = WaveletDenoiseState::baseline(st.params.processingVersion, false, false, false);
                }
            } else {
                st.params.x3fInput = isX3f;
                st.params.dropAiForNormalX3f();
            }
        }

        ExportOptions opts{};
        opts.format = fmt;
        opts.colorSpace = static_cast<uint32_t>(std::clamp(colorSpace, 0, 3));
        opts.jpegQuality = static_cast<uint32_t>(std::clamp(jpegQuality, 1, 100));
        opts.tiffCompression = (tiffCompression == static_cast<int>(SONY2FUJI_TIFF_COMPRESSION_LZW))
            ? static_cast<uint32_t>(SONY2FUJI_TIFF_COMPRESSION_LZW)
            : static_cast<uint32_t>(SONY2FUJI_TIFF_COMPRESSION_DEFLATE);
        opts.longEdge = static_cast<uint32_t>(std::clamp(longEdge, 0, 65500));
        opts.outputSharpening = static_cast<uint32_t>(std::clamp(outputSharpening, 0, 3));
        opts.metadataPrivacyFlags = SONY2FUJI_METADATA_PRIVACY_NONE;
        if (includeLocation) opts.metadataPrivacyFlags |= SONY2FUJI_METADATA_PRIVACY_INCLUDE_LOCATION;
        if (includeSerials) opts.metadataPrivacyFlags |= SONY2FUJI_METADATA_PRIVACY_INCLUDE_SERIAL_NUMBERS;
        opts.outputPath = outPath;

        BatchExportItemSpec spec{};
        spec.photoPath = path;
        spec.fileName = fi.fileName();
        spec.outputPath = outPath;
        spec.editStateJson = buildSessionEditStateJson(st, owner_->catalog_, isRaster, path, &opts);
        spec.isRaster = isRaster;
        spec.usesAi = st.params.aiDenoiseEnabled && !isRaster;
        spec.outputFormat = (fmt == ExportOptions::Format::Tiff16) ? SONY2FUJI_OUTPUT_TIFF : SONY2FUJI_OUTPUT_JPEG;
        spec.jpegQuality = opts.jpegQuality;
        spec.longEdge = opts.longEdge;
        spec.metadataPrivacyFlags = opts.metadataPrivacyFlags;
        spec.gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
        spec.conflictPolicy = policy;
        specs.push_back(std::move(spec));

        batchExportItems_.push_back(QVariantMap{
            {QStringLiteral("photoPath"), path},
            {QStringLiteral("fileName"), fi.fileName()},
            {QStringLiteral("outputPath"), outPath},
            {QStringLiteral("status"), QStringLiteral("pending")},
            {QStringLiteral("message"), QString()},
            {QStringLiteral("bytesWritten"), static_cast<qulonglong>(0)}
        });
    }

    batchExportRunning_ = true;
    batchExportTotal_ = static_cast<int>(specs.size());
    batchExportCompleted_ = 0;
    batchExportSucceeded_ = 0;
    batchExportFailed_ = 0;
    batchExportSkipped_ = 0;
    batchExportStatusMessage_ = QStringLiteral("%1 0 / %2")
        .arg(owner_->trKey(QStringLiteral("正在批量导出")))
        .arg(batchExportTotal_);
    emit batchExportChanged();

    QPointer<WorkflowController> self(this);
    const bool started = batchRunner_.start(
        std::move(specs),
        [self](const BatchExportItemUpdate& upd) {
            if (!self) return;
            QMetaObject::invokeMethod(self, [self, upd] {
                if (self) self->handleBatchItemUpdate(upd);
            }, Qt::QueuedConnection);
        },
        [self](bool cancelled, int succeeded, int failed, int skipped) {
            if (!self) return;
            QMetaObject::invokeMethod(self, [self, cancelled, succeeded, failed, skipped] {
                if (self) self->handleBatchFinished(cancelled, succeeded, failed, skipped);
            }, Qt::QueuedConnection);
        },
        owner_->ai_->makeExportPreparer()
    );
    if (!started) {
        batchExportRunning_ = false;
        emit batchExportChanged();
    }
    return started;
}

void WorkflowController::cancelBatchExport() {
    if (!batchExportRunning_) return;
    batchRunner_.cancel();
    batchExportStatusMessage_ = owner_->trKey(QStringLiteral("正在取消批量导出…"));
    emit batchExportChanged();
}

bool WorkflowController::waitForBatchExportFinished(int timeoutMs) {
    return batchRunner_.waitForFinished(timeoutMs);
}

void WorkflowController::handleBatchItemUpdate(const BatchExportItemUpdate& upd) {
    if (upd.index < 0 || upd.index >= batchExportItems_.size()) return;
    QVariantMap row = batchExportItems_.at(upd.index).toMap();
    const QString prevStatus = row.value(QStringLiteral("status")).toString();
    row.insert(QStringLiteral("status"), upd.status);
    row.insert(QStringLiteral("outputPath"), upd.outputPath);
    row.insert(QStringLiteral("message"), upd.ai ? owner_->ai_->exportItemText(*upd.ai) : upd.message);
    row.insert(QStringLiteral("aiFailed"), upd.ai && upd.status == QStringLiteral("failed"));
    row.insert(QStringLiteral("bytesWritten"), static_cast<qulonglong>(upd.bytesWritten));
    batchExportItems_[upd.index] = row;

    const bool nowTerminal = (upd.status == QStringLiteral("succeeded") ||
                              upd.status == QStringLiteral("failed") ||
                              upd.status == QStringLiteral("skipped") ||
                              upd.status == QStringLiteral("cancelled"));
    const bool wasTerminal = (prevStatus == QStringLiteral("succeeded") ||
                              prevStatus == QStringLiteral("failed") ||
                              prevStatus == QStringLiteral("skipped") ||
                              prevStatus == QStringLiteral("cancelled"));
    if (nowTerminal && !wasTerminal) {
        ++batchExportCompleted_;
        if (upd.status == QStringLiteral("succeeded")) ++batchExportSucceeded_;
        else if (upd.status == QStringLiteral("failed")) ++batchExportFailed_;
        else if (upd.status == QStringLiteral("skipped")) ++batchExportSkipped_;
    }
    if (batchExportRunning_) {
        batchExportStatusMessage_ = QStringLiteral("%1 %2 / %3")
            .arg(owner_->trKey(QStringLiteral("正在批量导出")))
            .arg(batchExportCompleted_)
            .arg(batchExportTotal_);
    }
    emit batchExportChanged();
}

void WorkflowController::handleBatchFinished(bool cancelled, int succeeded, int failed, int skipped) {
    batchExportRunning_ = false;
    batchExportSucceeded_ = succeeded;
    batchExportFailed_ = failed;
    batchExportSkipped_ = skipped;
    if (cancelled) {
        batchExportStatusMessage_ = QStringLiteral("%1 · %2 %3")
            .arg(owner_->trKey(QStringLiteral("批量导出已取消")),
                 owner_->trKey(QStringLiteral("成功")), QString::number(succeeded));
    } else if (failed > 0) {
        batchExportStatusMessage_ = QStringLiteral("%1 · %2 %3 / %4 %5")
            .arg(owner_->trKey(QStringLiteral("批量导出完成")),
                 owner_->trKey(QStringLiteral("成功")), QString::number(succeeded),
                 owner_->trKey(QStringLiteral("失败")), QString::number(failed));
    } else {
        batchExportStatusMessage_ = QStringLiteral("%1 · %2 %3")
            .arg(owner_->trKey(QStringLiteral("批量导出完成")),
                 owner_->trKey(QStringLiteral("成功")), QString::number(succeeded));
    }
    emit batchExportChanged();
    emit batchExportFinished(cancelled, succeeded, failed, skipped);
}

}  // namespace rawlab
