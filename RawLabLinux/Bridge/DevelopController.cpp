#include "DevelopController.h"
#include "Generated/AdjustmentFieldSpec.g.h"
#include "Generated/Strings.g.h"
#include "Generated/Version.g.h"

#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QMetaObject>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

namespace rawlab {

DevelopController::DevelopController(QObject* parent) : QObject(parent) {
    settleTimer_.setSingleShot(true);
    settleTimer_.setInterval(120);
    connect(&settleTimer_, &QTimer::timeout, this, [this] {
        if (hasPhoto_) {
            scheduleRender(false);
        }
    });

    worker_ = std::make_unique<DevelopWorker>(
        [this](std::shared_ptr<const RenderedFrame> frame) {
            QMetaObject::invokeMethod(
                this,
                [this, frame = std::move(frame)] { handleWorkerFrame(frame); },
                Qt::QueuedConnection
            );
        },
        [this](uint64_t photoEpoch, uint64_t paramEpoch, const QString& message) {
            QMetaObject::invokeMethod(
                this,
                [this, photoEpoch, paramEpoch, message] {
                    handleWorkerError(photoEpoch, paramEpoch, message);
                },
                Qt::QueuedConnection
            );
        }
    );
}

DevelopController::~DevelopController() {
    settleTimer_.stop();
    // Join worker thread before destroying controller members referenced by callbacks.
    worker_.reset();
}

QString DevelopController::backendToString(int backend) {
    switch (static_cast<sony2fuji_render_backend>(backend)) {
        case SONY2FUJI_BACKEND_GLES:
            return QStringLiteral("GLES");
        case SONY2FUJI_BACKEND_METAL:
            return QStringLiteral("Metal");
        case SONY2FUJI_BACKEND_D3D11:
            return QStringLiteral("D3D11");
        case SONY2FUJI_BACKEND_CPU:
        default:
            return QStringLiteral("CPU");
    }
}

void DevelopController::openFile(const QString& path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }

    const bool hadPhoto = hasPhoto_;
    settleTimer_.stop();
    ++photoEpoch_;
    latestEditedFrame_.reset();
    neutralFrame_.reset();
    neutralRequestEpoch_ = 0u;

    if (hadPhoto && !params_.hasNeutralAdjustments()) {
        params_ = SdrDevelopParams{};
        emit adjustmentsChanged();
    }

    if (comparingBefore_) {
        comparingBefore_ = false;
        emit comparingBeforeChanged();
    }
    if (viewport_) {
        viewport_->clearFrame(photoEpoch_);
    }

    const QFileInfo openInfo(trimmed);
    const QString normalizedPath = openInfo.exists()
        ? QDir::cleanPath(openInfo.absoluteFilePath())
        : trimmed;

    hasPhoto_ = true;
    currentPath_ = normalizedPath;
    fileName_ = openInfo.fileName();
    imageWidth_ = 0;
    imageHeight_ = 0;
    frameEpoch_ = 0u;
    settledEpoch_ = 0u;
    setErrorMessage({});

    fitMode_ = true;
    zoomScale_ = 1.0;
    panX_ = 0.0;
    panY_ = 0.0;
    syncViewportTransform();

    emit photoStateChanged();
    emit frameInfoChanged();
    emit viewChanged();

    syncParentFolderForFile(trimmed);
    scheduleRender(false);
}

void DevelopController::openUrl(const QUrl& url) {
    QString target;
    if (url.isLocalFile()) {
        target = url.toLocalFile();
    } else if (url.isValid()) {
        target = url.toString();
    }
    if (target.isEmpty()) {
        return;
    }
    if (QFileInfo(target).isDir()) {
        openDirectory(target);
    } else {
        openFile(target);
    }
}

void DevelopController::openDirectory(const QString& dirPath) {
    const QString trimmed = dirPath.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    const QFileInfo info(trimmed);
    if (!info.exists() || !info.isDir()) {
        return;
    }
    scanDirectoryEntries(info.absoluteFilePath());
    if (!folderPhotoPaths_.isEmpty()) {
        openFolderPhoto(0);
    } else {
        clearPhoto();
        currentFolderIndex_ = -1;
        emit folderChanged();
    }
}

void DevelopController::openDirectoryUrl(const QUrl& dirUrl) {
    if (dirUrl.isLocalFile()) {
        openDirectory(dirUrl.toLocalFile());
    } else if (dirUrl.isValid()) {
        openDirectory(dirUrl.toString());
    }
}

void DevelopController::openFolderPhoto(int index) {
    if (index < 0 || index >= folderPhotoPaths_.size()) {
        return;
    }
    currentFolderIndex_ = index;
    emit folderChanged();
    openFile(folderPhotoPaths_.at(index));
}

void DevelopController::setGpuMode(int mode) {
    const int clamped = std::clamp(
        mode,
        static_cast<int>(SONY2FUJI_GPU_OFF),
        static_cast<int>(SONY2FUJI_GPU_FORCE)
    );
    if (clamped == gpuMode_) {
        return;
    }
    gpuMode_ = clamped;
    emit gpuModeChanged();
    if (hasPhoto_) {
        scheduleRender(false);
    }
}

void DevelopController::clearPhoto() {
    settleTimer_.stop();
    ++photoEpoch_;
    latestEditedFrame_.reset();
    neutralFrame_.reset();
    neutralRequestEpoch_ = 0u;

    if (comparingBefore_) {
        comparingBefore_ = false;
        emit comparingBeforeChanged();
    }
    if (!params_.hasNeutralAdjustments()) {
        params_ = SdrDevelopParams{};
        emit adjustmentsChanged();
    }
    if (viewport_) {
        viewport_->clearFrame(photoEpoch_);
    }

    hasPhoto_ = false;
    currentPath_.clear();
    fileName_.clear();
    imageWidth_ = 0;
    imageHeight_ = 0;
    frameEpoch_ = 0u;
    settledEpoch_ = 0u;
    setBusy(false);
    setErrorMessage({});

    if (worker_) {
        worker_->enqueueClear(photoEpoch_);
    }

    emit photoStateChanged();
    emit frameInfoChanged();
}

double DevelopController::exposureMinEv() const noexcept {
    constexpr auto* field = rawlab::generated::findField("light.exposure");
    static_assert(field != nullptr && field->model.min.has_value());
    return *field->model.min;
}

double DevelopController::exposureMaxEv() const noexcept {
    constexpr auto* field = rawlab::generated::findField("light.exposure");
    static_assert(field != nullptr && field->model.max.has_value());
    return *field->model.max;
}

QString DevelopController::appVersion() const {
    return QString::fromUtf8(
        rawlab::generated::kInformationalVersion.data(),
        static_cast<qsizetype>(rawlab::generated::kInformationalVersion.size())
    );
}

bool DevelopController::lightGroupModified() const noexcept {
    return std::abs(params_.exposureEv) > 1e-4f ||
           std::abs(params_.contrast) > 1e-4f ||
           std::abs(params_.highlights) > 1e-4f ||
           std::abs(params_.shadows) > 1e-4f;
}

bool DevelopController::colorGroupModified() const noexcept {
    return std::abs(params_.saturation) > 1e-4f ||
           params_.wbMode != 0 ||
           std::abs(params_.wbTempKelvin - 6500.0f) > 1e-2f ||
           std::abs(params_.wbTint) > 1e-3f;
}

QString DevelopController::trKey(const QString& key) const {
    const std::string utf8Key = key.toUtf8().toStdString();
    const std::string localeCode = QLocale::system().name().toStdString();
    const auto locale = rawlab::generated::localeFromCode(localeCode);
    const std::string_view translated = rawlab::generated::translate(utf8Key, locale);
    if (locale != rawlab::generated::Locale::ZhHans && translated == utf8Key) {
        struct ChromeEntry {
            std::string_view zh;
            std::array<std::string_view, 6> text;
        };
        static constexpr std::array<ChromeEntry, 6> kDesktopChromeFallback = {{
            {"文件", {"文件", "File", "Datei", "Fichier", "ファイル", "Archivo"}},
            {"查看", {"查看", "View", "Ansicht", "Affichage", "表示", "Ver"}},
            {"工具", {"工具", "Tools", "Werkzeuge", "Outils", "ツール", "Herramientas"}},
            {"帮助", {"帮助", "Help", "Hilfe", "Aide", "ヘルプ", "Ayuda"}},
            {"退出", {"退出", "Quit", "Beenden", "Quitter", "終了", "Salir"}},
            {"就绪", {"就绪", "Ready", "Bereit", "Prêt", "準備完了", "Listo"}},
        }};
        const size_t idx = static_cast<size_t>(locale);
        for (const auto& entry : kDesktopChromeFallback) {
            if (entry.zh == utf8Key && idx < entry.text.size()) {
                const std::string_view loc = entry.text[idx];
                return QString::fromUtf8(loc.data(), static_cast<qsizetype>(loc.size()));
            }
        }
    }
    return QString::fromUtf8(translated.data(), static_cast<qsizetype>(translated.size()));
}

void DevelopController::setExposureEv(double value, bool interactive) {
    const double clean = std::isfinite(value) ? value : 0.0;
    const float clamped = static_cast<float>(std::clamp(clean, exposureMinEv(), exposureMaxEv()));
    if (std::abs(clamped - params_.exposureEv) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) {
            scheduleRender(false);
        }
        return;
    }
    params_.exposureEv = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
    }
}

void DevelopController::setContrast(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - params_.contrast) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) {
            scheduleRender(false);
        }
        return;
    }
    params_.contrast = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
    }
}

void DevelopController::setHighlights(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - params_.highlights) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) {
            scheduleRender(false);
        }
        return;
    }
    params_.highlights = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
    }
}

void DevelopController::setShadows(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - params_.shadows) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) {
            scheduleRender(false);
        }
        return;
    }
    params_.shadows = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
    }
}

void DevelopController::setSaturation(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - params_.saturation) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) {
            scheduleRender(false);
        }
        return;
    }
    params_.saturation = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
    }
}

void DevelopController::resetAdjustments() {
    SdrDevelopParams reset{};
    if (reset == params_) {
        return;
    }
    params_ = reset;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
    }
}

void DevelopController::toggleFitActual() {
    fitMode_ = !fitMode_;
    zoomScale_ = 1.0;
    panX_ = 0.0;
    panY_ = 0.0;
    syncViewportTransform();
    emit viewChanged();
}

void DevelopController::setActualSize() {
    fitMode_ = false;
    zoomScale_ = 1.0;
    panX_ = 0.0;
    panY_ = 0.0;
    syncViewportTransform();
    emit viewChanged();
}

void DevelopController::setZoomScale(double scale) {
    const double clamped = std::clamp(std::isfinite(scale) ? scale : 1.0, 0.1, 16.0);
    fitMode_ = false;
    zoomScale_ = clamped;
    syncViewportTransform();
    emit viewChanged();
}

void DevelopController::zoomAt(
    double scale,
    double anchorX,
    double anchorY,
    double viewportWidth,
    double viewportHeight
) {
    const double newScale = std::clamp(std::isfinite(scale) ? scale : 1.0, 0.1, 16.0);
    const double fitScale = (viewport_ && viewport_->effectiveFitScale() > 0.0)
        ? viewport_->effectiveFitScale()
        : 1.0;
    const double oldScale = fitMode_ ? fitScale : zoomScale_;
    const double oldPanX = fitMode_ ? 0.0 : panX_;
    const double oldPanY = fitMode_ ? 0.0 : panY_;
    if (oldScale > 1e-6 && viewportWidth > 0.0 && viewportHeight > 0.0 &&
        std::isfinite(anchorX) && std::isfinite(anchorY)) {
        const double ratio = newScale / oldScale;
        const double relX = anchorX - viewportWidth * 0.5;
        const double relY = anchorY - viewportHeight * 0.5;
        panX_ = relX - (relX - oldPanX) * ratio;
        panY_ = relY - (relY - oldPanY) * ratio;
    }
    fitMode_ = false;
    zoomScale_ = newScale;
    syncViewportTransform();
    emit viewChanged();
}

void DevelopController::panBy(double dx, double dy) {
    if (fitMode_) {
        return;
    }
    panX_ += std::isfinite(dx) ? dx : 0.0;
    panY_ += std::isfinite(dy) ? dy : 0.0;
    syncViewportTransform();
    emit viewChanged();
}

void DevelopController::setComparingBefore(bool comparing) {
    if (!hasPhoto_) {
        comparing = false;
    }
    if (comparing == comparingBefore_) {
        return;
    }
    comparingBefore_ = comparing;
    emit comparingBeforeChanged();

    if (!viewport_) {
        return;
    }
    if (comparingBefore_) {
        if (neutralFrame_ && neutralFrame_->photoEpoch == photoEpoch_) {
            viewport_->submitFrame(neutralFrame_, true);
        } else {
            scheduleNeutralCompareRender();
        }
    } else if (latestEditedFrame_ && latestEditedFrame_->photoEpoch == photoEpoch_) {
        viewport_->submitFrame(latestEditedFrame_, true);
    }
}

void DevelopController::setCanvasMargin(double margin) {
    const double clamped = std::clamp(std::isfinite(margin) ? margin : 0.0, 0.0, 128.0);
    if (std::abs(clamped - canvasMargin_) < 1e-6) {
        return;
    }
    canvasMargin_ = clamped;
    syncViewportTransform();
    emit viewChanged();
}

void DevelopController::setPreviewLongEdge(int edge) {
    const int clamped = std::max(0, edge);
    if (clamped == previewLongEdge_) {
        return;
    }
    previewLongEdge_ = clamped;
    emit previewLongEdgeChanged();
    if (hasPhoto_) {
        scheduleRender(false);
    }
}

void DevelopController::attachViewport(RawViewportItem* viewport) {
    viewport_ = viewport;
    syncViewportTransform();
    if (viewport_ && hasPhoto_) {
        const auto& active = (comparingBefore_ && neutralFrame_) ? neutralFrame_ : latestEditedFrame_;
        if (active && active->photoEpoch == photoEpoch_) {
            viewport_->submitFrame(active, true);
        }
    }
}

void DevelopController::scheduleRender(bool interactive) {
    if (!hasPhoto_ || !worker_) {
        return;
    }
    ++paramEpoch_;
    setBusy(true);
    setErrorMessage({});

    const bool effectiveInteractive = interactive && (previewLongEdge_ > 0);
    DevelopJob job{};
    job.type = DevelopJob::Type::Render;
    job.photoEpoch = photoEpoch_;
    job.paramEpoch = paramEpoch_;
    job.photoPath = currentPath_.toStdString();
    job.params = params_;
    job.previewLongEdge = static_cast<uint32_t>(previewLongEdge_);
    job.interactive = effectiveInteractive;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    worker_->enqueueRender(std::move(job));

    if (effectiveInteractive) {
        settleTimer_.start();
    } else {
        settleTimer_.stop();
    }
}

void DevelopController::scheduleNeutralCompareRender() {
    if (!hasPhoto_ || !worker_) {
        return;
    }
    settleTimer_.stop();
    ++paramEpoch_;
    neutralRequestEpoch_ = paramEpoch_;
    setBusy(true);

    DevelopJob job{};
    job.type = DevelopJob::Type::Render;
    job.photoEpoch = photoEpoch_;
    job.paramEpoch = paramEpoch_;
    job.photoPath = currentPath_.toStdString();
    job.params = SdrDevelopParams{};
    job.previewLongEdge = static_cast<uint32_t>(previewLongEdge_);
    job.interactive = false;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    worker_->enqueueRender(std::move(job));
}

void DevelopController::handleWorkerFrame(const std::shared_ptr<const RenderedFrame>& frame) {
    if (!frame || frame->photoEpoch != photoEpoch_) {
        return;
    }
    if (frame->paramEpoch < frameEpoch_) {
        return;
    }

    const bool isNeutralFetch = (neutralRequestEpoch_ != 0u && frame->paramEpoch == neutralRequestEpoch_);
    if (isNeutralFetch) {
        neutralFrame_ = frame;
        neutralRequestEpoch_ = 0u;
    } else {
        latestEditedFrame_ = frame;
        if (!frame->interactive && params_.hasNeutralAdjustments() && frame->paramEpoch == paramEpoch_) {
            neutralFrame_ = frame;
        }
    }

    imageWidth_ = frame->image.width();
    imageHeight_ = frame->image.height();
    backendName_ = backendToString(frame->backend);
    frameEpoch_ = frame->paramEpoch;
    setErrorMessage({});
    if (!frame->interactive && frame->paramEpoch == paramEpoch_) {
        settledEpoch_ = frame->paramEpoch;
        setBusy(false);
    }

    if (viewport_) {
        if (comparingBefore_) {
            if (neutralFrame_ && neutralFrame_->photoEpoch == photoEpoch_) {
                viewport_->submitFrame(neutralFrame_, true);
            }
        } else if (!isNeutralFetch) {
            viewport_->submitFrame(frame, false);
        }
    }

    emit frameInfoChanged();
    emit frameReady(frame->photoEpoch, frame->paramEpoch, frame->interactive);
}

void DevelopController::handleWorkerError(uint64_t photoEpoch, uint64_t paramEpoch, const QString& message) {
    if (photoEpoch != photoEpoch_ || paramEpoch < paramEpoch_) {
        return;
    }
    setBusy(false);
    setErrorMessage(message);
    emit loadFailed(message);
}

void DevelopController::setBusy(bool value) {
    if (value == busy_) {
        return;
    }
    busy_ = value;
    emit busyChanged();
}

void DevelopController::setErrorMessage(const QString& message) {
    if (message == errorMessage_) {
        return;
    }
    errorMessage_ = message;
    emit errorMessageChanged();
}

void DevelopController::syncViewportTransform() {
    if (!viewport_) {
        return;
    }
    viewport_->setFitMode(fitMode_);
    viewport_->setZoomScale(zoomScale_);
    viewport_->setPanX(panX_);
    viewport_->setPanY(panY_);
    viewport_->setCanvasMargin(canvasMargin_);
}

void DevelopController::scanDirectoryEntries(const QString& dirPath) {
    static const QStringList kFilters = {
        QStringLiteral("*.arw"), QStringLiteral("*.dng"), QStringLiteral("*.cr3"),
        QStringLiteral("*.cr2"), QStringLiteral("*.nef"), QStringLiteral("*.raf"),
        QStringLiteral("*.orf"), QStringLiteral("*.rw2"), QStringLiteral("*.pef"),
        QStringLiteral("*.srw"), QStringLiteral("*.3fr"), QStringLiteral("*.iiq"),
        QStringLiteral("*.fff"), QStringLiteral("*.x3f"), QStringLiteral("*.jpg"),
        QStringLiteral("*.jpeg"), QStringLiteral("*.png"), QStringLiteral("*.tif"),
        QStringLiteral("*.tiff"), QStringLiteral("*.heic"), QStringLiteral("*.heif"),
        QStringLiteral("*.avif"), QStringLiteral("*.webp"),
    };
    QDir dir(QDir::cleanPath(dirPath));
    const QString absDir = QDir::cleanPath(dir.absolutePath());
    const QFileInfoList entries = dir.entryInfoList(
        kFilters,
        QDir::Files | QDir::Readable,
        QDir::Name | QDir::IgnoreCase
    );
    folderPhotoPaths_.clear();
    folderPhotoNames_.clear();
    folderPhotoPaths_.reserve(entries.size());
    folderPhotoNames_.reserve(entries.size());
    for (const QFileInfo& entry : entries) {
        folderPhotoPaths_.push_back(QDir::cleanPath(entry.absoluteFilePath()));
        folderPhotoNames_.push_back(entry.fileName());
    }
    currentFolderPath_ = absDir;
    currentFolderName_ = dir.dirName().isEmpty() ? absDir : dir.dirName();
    currentFolderIndex_ = folderPhotoPaths_.isEmpty() ? -1 : 0;
    emit folderChanged();
}

void DevelopController::syncParentFolderForFile(const QString& filePath) {
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile()) {
        if (currentFolderIndex_ != -1) {
            currentFolderIndex_ = -1;
            emit folderChanged();
        }
        return;
    }
    const QString absFile = QDir::cleanPath(info.absoluteFilePath());
    const QString parentDir = QDir::cleanPath(info.absolutePath());
    if (parentDir.isEmpty()) {
        return;
    }
    if (currentFolderPath_ != parentDir || folderPhotoPaths_.isEmpty()) {
        scanDirectoryEntries(parentDir);
    }
    int idx = folderPhotoPaths_.indexOf(absFile);
    if (idx < 0) {
        scanDirectoryEntries(parentDir);
        idx = folderPhotoPaths_.indexOf(absFile);
    }
    if (idx != currentFolderIndex_) {
        currentFolderIndex_ = idx;
        emit folderChanged();
    }
}

}  // namespace rawlab
