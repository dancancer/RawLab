#include "DevelopController.h"
#include "Generated/AdjustmentFieldSpec.g.h"
#include "Generated/Version.g.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>

#include <algorithm>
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

    saveTimer_.setSingleShot(true);
    saveTimer_.setInterval(250);
    connect(&saveTimer_, &QTimer::timeout, this, [this] {
        (void)flushPendingSave();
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
        },
        DevelopWorker::ClearCallback{},
        [this](uint64_t exportId, bool success, const QString& outputPath, const QString& message, quint64 bytesWritten) {
            QMetaObject::invokeMethod(
                this,
                [this, exportId, success, outputPath, message, bytesWritten] {
                    handleExportFinished(exportId, success, outputPath, message, bytesWritten);
                },
                Qt::QueuedConnection
            );
        }
    );
}

DevelopController::~DevelopController() {
    settleTimer_.stop();
    saveTimer_.stop();
    worker_.reset();
    (void)flushPendingSaveInternal(false);
}

QString DevelopController::backendToString(int backend) {
    switch (static_cast<sony2fuji_render_backend>(backend)) {
        case SONY2FUJI_BACKEND_GLES: return QStringLiteral("GLES");
        case SONY2FUJI_BACKEND_METAL: return QStringLiteral("Metal");
        case SONY2FUJI_BACKEND_D3D11: return QStringLiteral("D3D11");
        case SONY2FUJI_BACKEND_CPU:
        default: return QStringLiteral("CPU");
    }
}

void DevelopController::openFile(const QString& path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }

    (void)flushPendingSave();
    const bool hadPhoto = hasPhoto_;
    settleTimer_.stop();
    saveTimer_.stop();
    dirtySave_ = false;
    ++photoEpoch_;
    latestEditedFrame_.reset();
    neutralFrame_.reset();
    neutralRequestEpoch_ = 0u;
    hasAsShotWb_ = false;
    asShotTempKelvin_ = 6500.0f;
    asShotTint_ = 0.0f;
    shadowClipped_ = false;
    highlightClipped_ = false;

    const QFileInfo openInfo(trimmed);
    const QString normalizedPath = openInfo.exists()
        ? QDir::cleanPath(openInfo.absoluteFilePath())
        : trimmed;

    isRasterPhoto_ = false;
    isX3fPhoto_ = false;
    if (openInfo.exists() && openInfo.isFile()) {
        sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
        sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
        const QByteArray pathUtf8 = normalizedPath.toUtf8();
        if (sony2fuji_detect_file_kind(pathUtf8.constData(), nullptr, nullptr, &kind, &container) == SONY2FUJI_STATUS_OK) {
            isRasterPhoto_ = (kind == SONY2FUJI_FILE_KIND_RASTER);
            isX3fPhoto_ = (container == SONY2FUJI_FILE_CONTAINER_X3F) ||
                          normalizedPath.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);
        }
    }

    DarkroomState loadedState{};
    const bool loadedFromDisk = openInfo.exists() && openInfo.isFile() &&
                                editStore_.loadPhotoEdit(normalizedPath, catalog_, loadedState);
    if (loadedFromDisk) {
        state_ = std::move(loadedState);
        emit adjustmentsChanged();
    } else if (hadPhoto) {
        state_ = DarkroomState{};
        emit adjustmentsChanged();
    }

    if (comparingBefore_) {
        comparingBefore_ = false;
        emit comparingBeforeChanged();
    }
    if (viewport_) {
        viewport_->clearFrame(photoEpoch_);
    }
    if (histogram_) {
        histogram_->clearBins();
    }

    hasPhoto_ = true;
    currentPath_ = normalizedPath;
    fileName_ = openInfo.fileName();
    imageWidth_ = 0;
    imageHeight_ = 0;
    nativeWidth_ = 0u;
    nativeHeight_ = 0u;
    frameEpoch_ = 0u;
    settledEpoch_ = 0u;
    saveStatusText_.clear();
    if (!exporting_ && !exportStatusMessage_.isEmpty()) {
        exportStatusMessage_.clear();
        emit exportStateChanged();
    }
    setErrorMessage({});

    fitMode_ = true;
    zoomScale_ = 1.0;
    panX_ = 0.0;
    panY_ = 0.0;
    syncViewportTransform();

    emit photoStateChanged();
    emit persistenceChanged();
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
    (void)flushPendingSave();
    settleTimer_.stop();
    saveTimer_.stop();
    dirtySave_ = false;
    ++photoEpoch_;
    latestEditedFrame_.reset();
    neutralFrame_.reset();
    neutralRequestEpoch_ = 0u;
    hasAsShotWb_ = false;
    shadowClipped_ = false;
    highlightClipped_ = false;

    if (comparingBefore_) {
        comparingBefore_ = false;
        emit comparingBeforeChanged();
    }
    if (!state_.isNeutral() || !state_.preservedSettings.isEmpty() || !state_.preservedWrapper.isEmpty()) {
        state_ = DarkroomState{};
        emit adjustmentsChanged();
    }
    if (viewport_) {
        viewport_->clearFrame(photoEpoch_);
    }
    if (histogram_) {
        histogram_->clearBins();
    }

    hasPhoto_ = false;
    isRasterPhoto_ = false;
    isX3fPhoto_ = false;
    currentPath_.clear();
    fileName_.clear();
    imageWidth_ = 0;
    imageHeight_ = 0;
    nativeWidth_ = 0u;
    nativeHeight_ = 0u;
    frameEpoch_ = 0u;
    settledEpoch_ = 0u;
    saveStatusText_.clear();
    if (!exporting_ && !exportStatusMessage_.isEmpty()) {
        exportStatusMessage_.clear();
        emit exportStateChanged();
    }
    setBusy(false);
    setErrorMessage({});

    if (worker_) {
        worker_->enqueueClear(photoEpoch_);
    }

    emit photoStateChanged();
    emit persistenceChanged();
    emit frameInfoChanged();
}

double DevelopController::exposureMinEv() const noexcept {
    constexpr auto* field = rawlab::generated::findField("light.exposure");
    static_assert(field->model.min.has_value());
    return *field->model.min;
}

double DevelopController::exposureMaxEv() const noexcept {
    constexpr auto* field = rawlab::generated::findField("light.exposure");
    static_assert(field->model.max.has_value());
    return *field->model.max;
}

QString DevelopController::appVersion() const {
    return QString::fromUtf8(
        rawlab::generated::kInformationalVersion.data(),
        static_cast<qsizetype>(rawlab::generated::kInformationalVersion.size())
    );
}

QString DevelopController::activeLookTitle() const {
    if (state_.lookKind == QStringLiteral("recipe")) {
        if (const MasterRecipeInfo* r = catalog_.findMasterRecipe(state_.lookId)) {
            return r->name;
        }
        return state_.lookId;
    }
    if (state_.lookKind == QStringLiteral("builtin")) {
        if (const BundledLookInfo* l = catalog_.findBundledLook(state_.lookId)) {
            return l->name;
        }
        return state_.lookId;
    }
    return trKey(QStringLiteral("中性"));
}

QString DevelopController::processingSummaryText() const {
    return QStringLiteral("RawLab v%1").arg(state_.params.processingVersion);
}

bool DevelopController::looksGroupModified() const noexcept {
    return state_.hasLookOrAnalog();
}

bool DevelopController::lightGroupModified() const noexcept {
    return std::abs(state_.params.exposureEv) > 1e-4f ||
           std::abs(state_.params.contrast) > 1e-4f ||
           std::abs(state_.params.highlights) > 1e-4f ||
           std::abs(state_.params.shadows) > 1e-4f ||
           std::abs(state_.params.sCurve) > 1e-4f ||
           std::abs(state_.params.whitePoint) > 1e-4f ||
           std::abs(state_.params.blackPoint) > 1e-4f;
}

bool DevelopController::colorGroupModified() const noexcept {
    const bool wbModified = isRasterPhoto_
        ? (std::abs(state_.params.wbTempKelvin - 6500.0f) > 1e-2f || std::abs(state_.params.wbTint) > 1e-3f)
        : (state_.params.wbMode != 0u);
    return std::abs(state_.params.saturation) > 1e-4f ||
           std::abs(state_.params.vibrance) > 1e-4f ||
           wbModified;
}

void DevelopController::setExposureEv(double value, bool interactive) {
    const double clean = std::isfinite(value) ? value : 0.0;
    const float clamped = static_cast<float>(std::clamp(clean, exposureMinEv(), exposureMaxEv()));
    if (std::abs(clamped - state_.params.exposureEv) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    state_.params.exposureEv = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setContrast(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - state_.params.contrast) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    state_.params.contrast = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setHighlights(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - state_.params.highlights) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    state_.params.highlights = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setShadows(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - state_.params.shadows) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    state_.params.shadows = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setSCurve(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - state_.params.sCurve) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    state_.params.sCurve = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setWhitePoint(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - state_.params.whitePoint) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    state_.params.whitePoint = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setBlackPoint(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - state_.params.blackPoint) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    state_.params.blackPoint = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setVibrance(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - state_.params.vibrance) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    state_.params.vibrance = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setSaturation(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0));
    if (std::abs(clamped - state_.params.saturation) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    state_.params.saturation = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setWbMode(int mode) {
    const uint32_t nextMode = (mode == static_cast<int>(SONY2FUJI_WB_TEMPERATURE))
        ? static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE)
        : 0u;
    if (nextMode == state_.params.wbMode) {
        return;
    }
    state_.params.wbMode = nextMode;
    const bool isRecipe = (state_.lookKind == QStringLiteral("recipe"));
    if (nextMode == 0u) {
        state_.params.wbTempKelvin = (!isRasterPhoto_ && hasAsShotWb_) ? asShotTempKelvin_ : 6500.0f;
        if (isRecipe) {
            const MasterRecipeInfo* recipe = catalog_.findMasterRecipe(state_.lookId);
            state_.params.wbTint = (!isRasterPhoto_ && recipe != nullptr)
                ? static_cast<float>(recipe->tintDelta)
                : 0.0f;
        } else {
            state_.params.wbTint = (!isRasterPhoto_ && hasAsShotWb_) ? asShotTint_ : 0.0f;
        }
    } else if (!isRasterPhoto_ && hasAsShotWb_ &&
               std::abs(state_.params.wbTempKelvin - 6500.0f) < 1e-2f &&
               std::abs(state_.params.wbTint) < 1e-3f) {
        state_.params.wbTempKelvin = asShotTempKelvin_;
        if (!isRecipe) {
            state_.params.wbTint = asShotTint_;
        }
    }
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::setWbTempKelvin(double kelvin, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(kelvin) ? kelvin : 6500.0, 2000.0, 50000.0));
    const bool switchingToCustom = (!isRasterPhoto_ && state_.params.wbMode == 0u);
    if (!switchingToCustom && std::abs(clamped - state_.params.wbTempKelvin) < 1e-3f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    if (switchingToCustom) {
        state_.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
        if (hasAsShotWb_ && state_.lookKind != QStringLiteral("recipe")) {
            state_.params.wbTint = asShotTint_;
        }
    }
    state_.params.wbTempKelvin = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::setWbTint(double tint, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(tint) ? tint : 0.0, -150.0, 150.0));
    const bool switchingToCustom = (!isRasterPhoto_ && state_.params.wbMode == 0u);
    if (!switchingToCustom && std::abs(clamped - state_.params.wbTint) < 1e-4f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    if (switchingToCustom) {
        state_.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
        if (hasAsShotWb_) {
            state_.params.wbTempKelvin = asShotTempKelvin_;
        }
    }
    state_.params.wbTint = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::clearRecipeAdjustmentsIfNeeded() {
    if (state_.lookKind != QStringLiteral("recipe")) {
        return;
    }
    state_.params.exposureEv = 0.0f;
    state_.params.contrast = 0.0f;
    state_.params.highlights = 0.0f;
    state_.params.shadows = 0.0f;
    state_.params.sCurve = 0.0f;
    state_.params.blackPoint = 0.0f;
    state_.params.whitePoint = 0.0f;
    state_.params.vibrance = 0.0f;
    state_.params.saturation = 0.0f;
    if (state_.params.wbMode == 0u) {
        state_.params.wbTempKelvin = (!isRasterPhoto_ && hasAsShotWb_) ? asShotTempKelvin_ : 6500.0f;
        state_.params.wbTint = (!isRasterPhoto_ && hasAsShotWb_) ? asShotTint_ : 0.0f;
    }
}

void DevelopController::setNeutralLook() {
    if (state_.lookKind == QStringLiteral("neutral") && state_.lookId.isEmpty() && state_.params.lookPath.empty()) {
        return;
    }
    clearRecipeAdjustmentsIfNeeded();
    state_.lookKind = QStringLiteral("neutral");
    state_.lookId.clear();
    state_.params.lookPath.clear();
    state_.params.lookStrength = 1.0f;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::applyBundledLook(const QString& lookId) {
    const BundledLookInfo* look = catalog_.findBundledLook(lookId);
    if (look == nullptr || !look->available || look->lutPath.isEmpty()) {
        setErrorMessage(trKey(QStringLiteral("外观不可用")));
        return;
    }
    clearRecipeAdjustmentsIfNeeded();
    state_.lookKind = QStringLiteral("builtin");
    state_.lookId = look->id;
    state_.params.lookPath = look->lutPath.toStdString();
    state_.params.lookStrength = 1.0f;
    setErrorMessage({});
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::applyMasterRecipe(const QString& recipeId) {
    const MasterRecipeInfo* recipe = catalog_.findMasterRecipe(recipeId);
    if (recipe == nullptr || recipe->rawRecipe.isEmpty()) {
        setErrorMessage(trKey(QStringLiteral("外观不可用")));
        return;
    }
    state_.lookKind = QStringLiteral("recipe");
    state_.lookId = recipe->id;
    state_.masterRecipeSettingsVersion = recipe->settingsVersion;
    state_.params.lookPath.clear();
    state_.params.lookStrength = 1.0f;
    state_.params.exposureEv = static_cast<float>(recipe->exposureDelta);
    state_.params.shadows = static_cast<float>(recipe->shadowsDelta / 100.0);
    state_.params.highlights = static_cast<float>(recipe->highlightsDelta / 100.0);
    state_.params.contrast = static_cast<float>(recipe->contrastDelta / 100.0);
    state_.params.saturation = static_cast<float>(recipe->saturationDelta / 100.0);
    state_.params.sCurve = 0.0f;
    state_.params.wbMode = 0u;
    state_.params.wbTempKelvin = (!isRasterPhoto_ && hasAsShotWb_) ? asShotTempKelvin_ : 6500.0f;
    state_.params.wbTint = isRasterPhoto_ ? 0.0f : static_cast<float>(recipe->tintDelta);
    const QJsonObject tone = recipe->rawRecipe.value(QStringLiteral("tone")).toObject();
    state_.params.blackPoint = static_cast<float>(tone.value(QStringLiteral("blackPoint")).toDouble(0.0) / 100.0);
    state_.params.whitePoint = static_cast<float>(tone.value(QStringLiteral("whitePoint")).toDouble(0.0) / 100.0);
    state_.params.vibrance = static_cast<float>(tone.value(QStringLiteral("vibrance")).toDouble(0.0) / 100.0);

    setErrorMessage({});
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::setLookStrength(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 1.0, 0.0, 2.0));
    if (std::abs(clamped - state_.params.lookStrength) < 1e-6f) {
        if (!interactive && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        return;
    }
    state_.params.lookStrength = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::updateAnalogOpticalDiffusion(const QVariantMap& patch, bool interactive) {
    state_.opticalDiffusion = AnalogDiffusionState::fromVariantMap(patch, state_.opticalDiffusion);
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::updateAnalogFilmEmulsion(const QVariantMap& patch, bool interactive) {
    state_.filmEmulsion = AnalogFilmState::fromVariantMap(patch, state_.filmEmulsion);
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

void DevelopController::refreshAnalogAvailability() {
    catalog_.refreshAnalog();
    emit catalogChanged();
}

void DevelopController::setProcessingVersion(int version) {
    const uint32_t clamped = static_cast<uint32_t>(std::clamp(version, 1, 4));
    if (clamped == state_.params.processingVersion) {
        return;
    }
    state_.params.processingVersion = clamped;
    if (clamped != 4u) {
        state_.params.rawDetail = true;
    }
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::setRawDetail(bool enabled) {
    if (enabled == state_.params.rawDetail) {
        return;
    }
    state_.params.rawDetail = enabled;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::setExposureMode(int mode) {
    const uint32_t clamped = static_cast<uint32_t>(std::clamp(mode, 0, 2));
    if (clamped == state_.params.exposureMode) {
        return;
    }
    state_.params.exposureMode = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::setX3fMode(int mode) {
    const uint32_t clamped = static_cast<uint32_t>(std::clamp(mode, 0, 1));
    if (clamped == state_.params.x3fMode) {
        return;
    }
    state_.params.x3fMode = clamped;
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        scheduleSave(false);
    }
}

void DevelopController::resetAdjustments() {
    SdrDevelopParams reset{};
    reset.processingVersion = state_.params.processingVersion;
    reset.x3fMode = state_.params.x3fMode;
    reset.exposureMode = state_.params.exposureMode;
    reset.rawDetail = state_.params.rawDetail;
    const bool alreadyReset = (reset == state_.params) &&
                              state_.lookKind == QStringLiteral("neutral") &&
                              state_.lookId.isEmpty() &&
                              state_.opticalDiffusion.isDefault() &&
                              state_.filmEmulsion.isDefault();
    if (alreadyReset) {
        return;
    }
    state_.params = reset;
    if (!isRasterPhoto_ && hasAsShotWb_) {
        state_.params.wbTempKelvin = asShotTempKelvin_;
        state_.params.wbTint = asShotTint_;
    }
    state_.lookKind = QStringLiteral("neutral");
    state_.lookId.clear();
    state_.opticalDiffusion = AnalogDiffusionState{};
    state_.filmEmulsion = AnalogFilmState{};
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(false);
        dirtySave_ = true;
        (void)flushPendingSave();
    }
}

void DevelopController::setHistogramCollapsed(bool collapsed) {
    if (collapsed == histogramCollapsed_) {
        return;
    }
    histogramCollapsed_ = collapsed;
    emit histogramUiChanged();
}

void DevelopController::attachHistogram(HistogramItem* histogram) {
    histogram_ = histogram;
    const auto& active = (comparingBefore_ && neutralFrame_) ? neutralFrame_ : latestEditedFrame_;
    syncHistogramFromFrame(active);
}

void DevelopController::syncHistogramFromFrame(const std::shared_ptr<const RenderedFrame>& frame) {
    if (!frame || frame->photoEpoch != photoEpoch_ || !frame->hasHistogram) {
        shadowClipped_ = false;
        highlightClipped_ = false;
        if (histogram_) histogram_->clearBins();
        return;
    }
    shadowClipped_ = frame->shadowClipPixels > 0u;
    highlightClipped_ = frame->highlightClipPixels > 0u;
    if (histogram_) {
        histogram_->setBins(frame->rgbBins, frame->shadowClipPixels, frame->highlightClipPixels, frame->totalPixels);
    }
}

}  // namespace rawlab
