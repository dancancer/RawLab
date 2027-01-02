#include "DevelopController.h"
#include "Ui/ParameterInputGuard.h"
#include "Generated/AdjustmentFieldSpec.g.h"
#include "Generated/Version.g.h"
#include "../Workspace/ThumbnailCache.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QQuickWindow>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace rawlab {
namespace {

// 按着鼠标时也能用键盘换照片。换之前让手里的手柄、笔触或滑块先在原来的照片上收尾，
// 否则后面的移动和松手会写进下一张。
void endPointerDrag(const RawViewportItem* viewport) {
    const QQuickWindow* window = viewport ? viewport->window() : nullptr;
    if (QQuickItem* held = window ? window->mouseGrabberItem() : nullptr) held->ungrabMouse();
}

bool resolveOpenedPhotoState(
    const QFileInfo& openInfo,
    const QString& normalizedPath,
    bool hadPhoto,
    bool isRasterPhoto,
    bool isX3fPhoto,
    const CatalogRepository& catalog,
    EditStoreBridge& editStore,
    const CaptureSharpeningDefaults& captureSharpeningDefaults,
    bool& editsRead,
    CaptureSharpeningSettings& openBaselineCaptureSharpening,
    DarkroomState& state,
    DarkroomState& lastCommittedState,
    bool& dirtySave,
    PhotoIdentityResolutionInfo& outResolution
) {
    DarkroomState loadedState{};
    outResolution = PhotoIdentityResolutionInfo{};
    editsRead = openInfo.exists() && openInfo.isFile();
    const bool loadedFromDisk = editsRead &&
        editStore.loadPhotoEdit(normalizedPath, catalog, loadedState, nullptr, false, true, &outResolution);
    const bool isV4RawForCs = !isRasterPhoto && !isX3fPhoto;
    if (loadedFromDisk) {
        loadedState.params.rasterInput = isRasterPhoto;
        loadedState.params.x3fInput = isX3fPhoto;
        loadedState.params.dropAiForNormalX3f();
        const bool keepCustomV4Cs = isV4RawForCs &&
            rawlab::supportsRawFrontEndV4(loadedState.params.processingVersion) &&
            !loadedState.params.captureSharpening.isLegacyV4Default() &&
            !loadedState.params.captureSharpening.isLegacyV4SimpleOff();
        openBaselineCaptureSharpening = keepCustomV4Cs
            ? captureSharpeningDefaults.toNewRawSettings()
            : CaptureSharpeningSettings::v4LegacyDefault();
        state = std::move(loadedState);
        lastCommittedState = state;
        return true;
    }
    // 没打开照片时的初始状态不带照片类型；先补上类型和对应的默认降噪，再判断打开前是否真的调过。
    state.params.rasterInput = isRasterPhoto;
    state.params.x3fInput = isX3fPhoto;
    if (state.params.waveletDenoise == WaveletDenoiseState{}) {
        state.params.waveletDenoise = WaveletDenoiseState::baseline(
            state.params.processingVersion, isRasterPhoto, isX3fPhoto, false);
    }
    if (hadPhoto || state.isNeutral() || outResolution.needsDecision()) {
        state = DarkroomState{};
        state.params.rasterInput = isRasterPhoto;
        state.params.x3fInput = isX3fPhoto;
        openBaselineCaptureSharpening = isV4RawForCs
            ? captureSharpeningDefaults.toNewRawSettings()
            : CaptureSharpeningSettings::v4LegacyDefault();
        state.params.captureSharpening = openBaselineCaptureSharpening;
        state.params.rawDetail = openBaselineCaptureSharpening.enabled;
        state.params.waveletDenoise = WaveletDenoiseState::baseline(
            state.params.processingVersion,
            isRasterPhoto,
            isX3fPhoto,
            false
        );
        lastCommittedState = state;
        return true;
    }
    openBaselineCaptureSharpening = CaptureSharpeningSettings::v4LegacyDefault();
    lastCommittedState = DarkroomState{};
    lastCommittedState.params.rasterInput = isRasterPhoto;
    lastCommittedState.params.x3fInput = isX3fPhoto;
    lastCommittedState.params.waveletDenoise = WaveletDenoiseState::baseline(
        lastCommittedState.params.processingVersion, isRasterPhoto, isX3fPhoto, false);
    if (!state.isNeutral(openBaselineCaptureSharpening)) {
        dirtySave = true;
    }
    return false;
}

}  // namespace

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
        enqueueAsyncSaveCurrent();
    });

    detailRoiTimer_.setSingleShot(true);
    detailRoiTimer_.setInterval(80);
    connect(&detailRoiTimer_, &QTimer::timeout, this, [this] {
        requestDetailRoiNow();
    });

    prefetchTimer_.setSingleShot(true);
    prefetchTimer_.setInterval(350);
    connect(&prefetchTimer_, &QTimer::timeout, this, [this] {
        triggerAdjacentPrefetchNow();
    });

    renderIndicatorTimer_.setSingleShot(true);
    renderIndicatorTimer_.setInterval(350);
    connect(&renderIndicatorTimer_, &QTimer::timeout, this, [this] { updateRenderIndicator(true); });

    initWorkspaceAndWatcher();
    reloadCaptureSharpeningDefaults();
    localTools_ = std::make_unique<LocalToolsController>(this);
    workflow_ = std::make_unique<WorkflowController>(this);
    workflow_->setDataDir(editStore_.dataDir());
    workflow_->onFolderChanged();
    loupe_ = std::make_unique<LoupeController>(this);
    loupe_->setDataDir(editStore_.dataDir());
    agent_ = std::make_unique<AgentController>(this);
    agent_->setDataDir(editStore_.dataDir());
    ai_ = std::make_unique<AiDenoiseController>(this);
    ai_->setDataDir(editStore_.dataDir());
    lookPreviews_ = std::make_unique<LookPreviewController>(this);
    lookPreviews_->setDataDir(editStore_.dataDir());
    lookBrowser_ = std::make_unique<LookBrowserController>(this);
    lookBrowser_->setDataDir(editStore_.dataDir());
    photoIdentity_ = std::make_unique<PhotoIdentityController>(this);
    autoAdjust_ = std::make_unique<AutoAdjustController>(this);
    curveUi_ = std::make_unique<ToneCurveController>(this);
    localTools_->connectOwnerSignals();
    // 推迟到事件循环第一轮再激活默认数据目录，避免测试在 setDataDir 之前提前建库或触碰真实用户目录。
    QTimer::singleShot(0, this, [this] {
        if (photoIdentity_ && !photoIdentity_->hasEverActivated()) {
            photoIdentity_->activateCurrentStore();
        }
    });
    connect(this, &DevelopController::catalogChanged, lookPreviews_.get(), &LookPreviewController::onCatalogChanged);
    connect(this, &DevelopController::catalogChanged, lookBrowser_.get(), &LookBrowserController::onCatalogChanged);
    connect(loupe_.get(), &LoupeController::colorProfileChanged, lookPreviews_.get(), &LookPreviewController::onDisplayColorChanged);
    connect(this, &DevelopController::geometryUiChanged, this, [this] {
        if (!lookPreviews_) return;
        if (cropToolActive_ || straightenInteracting_) lookPreviews_->onBusyWorkStarted();
        else lookPreviews_->onEditorIdle();
    });
    connect(workflow_.get(), &WorkflowController::batchExportChanged, this, [this] {
        if (lookPreviews_ && workflow_ && workflow_->batchExportRunning() && lookPreviews_->isRunning()) {
            lookPreviews_->onBusyWorkStarted();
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
        },
        [this](std::shared_ptr<const DetailRoiFrame> roi) {
            QMetaObject::invokeMethod(
                this,
                [this, roi = std::move(roi)] { handleWorkerDetailRoi(roi); },
                Qt::QueuedConnection
            );
        }
    );
    worker_->setAiFailureCallback([this](uint64_t photoEpoch, uint64_t paramEpoch, bool notReady, const QString& message) {
        QMetaObject::invokeMethod(
            this,
            [this, photoEpoch, paramEpoch, notReady, message] {
                handleWorkerAiFailure(photoEpoch, paramEpoch, notReady, message);
            },
            Qt::QueuedConnection
        );
    });
    worker_->setLocalMaskOverlayCallback([this](std::shared_ptr<const LocalMaskOverlayFrame> frame) {
        QMetaObject::invokeMethod(
            this,
            [this, frame = std::move(frame)] {
                if (localTools_) localTools_->handleLocalMaskOverlayFrame(frame);
            },
            Qt::QueuedConnection
        );
    });
    worker_->setRangeSampleCallback([this](const RangeSampleResult& sample) {
        QMetaObject::invokeMethod(
            this,
            [this, sample] {
                if (localTools_) localTools_->handleRangeSampleResult(sample);
            },
            Qt::QueuedConnection
        );
    });
    worker_->setClippingCallback([this](uint64_t photoEpoch, uint64_t paramEpoch, bool isCompare, uint64_t compareToken, bool isNeutral, QImage mask) {
        QMetaObject::invokeMethod(
            this,
            [this, photoEpoch, paramEpoch, isCompare, compareToken, isNeutral, mask = std::move(mask)] {
                if (loupe_) loupe_->onClippingMaskReady(photoEpoch, paramEpoch, isCompare, compareToken, isNeutral, mask);
            },
            Qt::QueuedConnection
        );
    });
    worker_->setLookPreviewCallback([this](LookPreviewResult result) {
        QMetaObject::invokeMethod(this, [this, result = std::move(result)] { if (lookPreviews_) lookPreviews_->handleWorkerResult(result); }, Qt::QueuedConnection);
    });
    worker_->setAutoAdjustCallback([this](AutoAdjustResult result) {
        QMetaObject::invokeMethod(this, [this, result = std::move(result)] { if (autoAdjust_) autoAdjust_->handleWorkerResult(result); }, Qt::QueuedConnection);
    });
}

DevelopController::~DevelopController() {
    settleTimer_.stop(); saveTimer_.stop(); detailRoiTimer_.stop(); prefetchTimer_.stop();
    if (storeWatcher_) storeWatcher_->setEnabled(false);
    if (agent_) agent_.reset();
    if (autoAdjust_) autoAdjust_->cancel();
    if (lookPreviews_) lookPreviews_->onPhotoClearedOrSwitched();
    if (workflow_) workflow_->shutdown();
    worker_.reset();
    autoAdjust_.reset(); lookPreviews_.reset();
    (void)flushPendingSaveInternal(false);
    if (photoIdentity_) { photoIdentity_->shutdown(); photoIdentity_.reset(); }
    workspaceModel_.releaseSharedStore(); editStore_.releaseSharedStore();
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
    if (agent_ && agent_->takeoverLocked()) return;
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) return;

    // 换照片前先收尾当前数字框：有效输入提交到原照片再存盘，非法草稿恢复原值，绝不写进下一张。
    ParameterInputGuard::commitPendingInputs();
    // 等待用户决断期间换照片：先关闭弹窗并当没选，旧记录不动。
    if (photoIdentity_) photoIdentity_->cancelOpenDecisionIfActive();
    endPointerDrag(viewport_);
    (void)flushPendingSave();
    const bool hadPhoto = hasPhoto_;
    settleTimer_.stop();
    saveTimer_.stop();
    detailRoiTimer_.stop();
    prefetchTimer_.stop();
    if (worker_) worker_->cancelPrefetch();
    if (autoAdjust_) autoAdjust_->cancel();
    if (lookPreviews_) lookPreviews_->onPhotoClearedOrSwitched();
    clearMaskPreviews(false);
    clearDetailRoiOverlay();
    exitCropToolInternal(false);
    framingBaseUncropped_ = false;
    viewportNeedsCroppedRender_ = false;
    cropAspectPreset_ = 0;
    cropAspectLockedRatio_.reset();
    cropAspectSwapped_ = false;
    lensReport_ = {};
    orientedSourceWidth_ = 0u;
    orientedSourceHeight_ = 0u;
    dirtySave_ = false;
    ++editGeneration_;
    lastCommittedGeneration_ = editGeneration_;
    ++photoEpoch_;
    latestEditedFrame_.reset();
    neutralFrame_.reset();
    ++neutralCompareToken_;
    neutralComparePending_ = false;
    geometryDirtyDuringDrag_ = false;
    hasAsShotWb_ = false;
    asShotTempKelvin_ = 6500.0f;
    asShotTint_ = 0.0f;
    shadowClipped_ = false;
    highlightClipped_ = false;
    rawCapabilities_ = 0u;
    hasRawCapabilities_ = false;
    captureSharpeningReport_ = {};
    clearHistory();

    const QFileInfo openInfo(trimmed);
    const QString normalizedPath = openInfo.exists()
        ? QDir::cleanPath(openInfo.absoluteFilePath())
        : trimmed;

    isRasterPhoto_ = false;
    isX3fPhoto_ = false;
    isHdrPhoto_ = false;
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

    PhotoIdentityResolutionInfo openResolution{};
    if (resolveOpenedPhotoState(
            openInfo,
            normalizedPath,
            hadPhoto,
            isRasterPhoto_,
            isX3fPhoto_,
            catalog_,
            editStore_,
            captureSharpeningDefaults_,
            editsRead_,
            openBaselineCaptureSharpening_,
            state_,
            lastCommittedState_,
            dirtySave_,
            openResolution)) {
        emit adjustmentsChanged();
    }
    hasPendingExternalState_ = false;
    if (externalReloadBannerVisible_) {
        externalReloadBannerVisible_ = false;
        externalReloadMessage_.clear();
        emit externalReloadChanged();
    }

    if (comparingBefore_) {
        comparingBefore_ = false;
        emit comparingBeforeChanged();
    }
    if (viewport_) viewport_->clearFrame(photoEpoch_);
    if (histogram_) histogram_->clearBins();

    hasPhoto_ = true;
    currentPath_ = normalizedPath;
    fileName_ = openInfo.fileName();
    imageWidth_ = 0;
    imageHeight_ = 0;
    nativeWidth_ = 0u;
    nativeHeight_ = 0u;
    frameEpoch_ = 0u;
    settledEpoch_ = 0u;
    saveStatusText_.clear(); saveError_ = false;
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

    if (localTools_) localTools_->onPhotoReset();
    if (workflow_) workflow_->onPhotoChanged();
    if (loupe_) loupe_->onPhotoOpened(normalizedPath, isRasterPhoto_);
    if (ai_) ai_->resetPhotoTask();
    if (agent_) agent_->onActivePhotoChanged(normalizedPath);
    emit photoStateChanged();
    emit geometryUiChanged();
    emit persistenceChanged();
    emit frameInfoChanged();
    emit viewChanged();

    syncParentFolderForFile(trimmed);
    if (openResolution.found || openResolution.marksCopied || !openResolution.matchedFromKey.isEmpty() ||
        openResolution.resolution == PhotoIdentityResolutionKind::Relinked) {
        if (workspaceModel_.applyResolvedPhotoState(normalizedPath, openResolution.found, true)) {
            syncFolderViewFieldsFromWorkspace();
            if (workflow_) workflow_->onFolderChanged();
            emit folderChanged();
        }
        if (workflow_) workflow_->onPhotoChanged();
    }
    if (openResolution.needsDecision() && photoIdentity_) {
        photoIdentity_->beginOpenDecision(normalizedPath, photoEpoch_, openResolution.currentFingerprint);
    }
    scheduleRender(false, !isRasterPhoto_ && !isX3fPhoto_);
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
    if (agent_ && agent_->takeoverLocked()) return;
    ParameterInputGuard::commitPendingInputs();
    if (photoIdentity_) photoIdentity_->cancelOpenDecisionIfActive();
    endPointerDrag(viewport_);
    (void)flushPendingSave();
    settleTimer_.stop();
    saveTimer_.stop();
    detailRoiTimer_.stop();
    prefetchTimer_.stop();
    if (autoAdjust_) autoAdjust_->cancel();
    if (lookPreviews_) lookPreviews_->onPhotoClearedOrSwitched();
    clearMaskPreviews(false);
    clearDetailRoiOverlay();
    exitCropToolInternal(false);
    framingBaseUncropped_ = false;
    viewportNeedsCroppedRender_ = false;
    cropAspectPreset_ = 0;
    cropAspectLockedRatio_.reset();
    cropAspectSwapped_ = false;
    lensReport_ = {};
    orientedSourceWidth_ = 0u;
    orientedSourceHeight_ = 0u;
    dirtySave_ = false;
    ++editGeneration_;
    lastCommittedGeneration_ = editGeneration_;
    ++photoEpoch_;
    latestEditedFrame_.reset();
    neutralFrame_.reset();
    ++neutralCompareToken_;
    neutralComparePending_ = false;
    geometryDirtyDuringDrag_ = false;
    hasAsShotWb_ = false;
    shadowClipped_ = false;
    highlightClipped_ = false;
    rawCapabilities_ = 0u;
    hasRawCapabilities_ = false;
    captureSharpeningReport_ = {};
    openBaselineCaptureSharpening_ = CaptureSharpeningSettings::v4LegacyDefault();
    clearHistory();

    if (comparingBefore_) {
        comparingBefore_ = false;
        emit comparingBeforeChanged();
    }
    if (!state_.isNeutral() || !state_.preservedSettings.isEmpty() || !state_.preservedWrapper.isEmpty()) {
        state_ = DarkroomState{};
        emit adjustmentsChanged();
    }
    lastCommittedState_ = DarkroomState{};
    hasPendingExternalState_ = false;
    editsRead_ = true;
    if (externalReloadBannerVisible_) {
        externalReloadBannerVisible_ = false;
        externalReloadMessage_.clear();
        emit externalReloadChanged();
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
    isHdrPhoto_ = false;
    currentPath_.clear();
    fileName_.clear();
    imageWidth_ = 0;
    imageHeight_ = 0;
    nativeWidth_ = 0u;
    nativeHeight_ = 0u;
    frameEpoch_ = 0u;
    settledEpoch_ = 0u;
    saveStatusText_.clear(); saveError_ = false;
    if (!exporting_ && !exportStatusMessage_.isEmpty()) {
        exportStatusMessage_.clear();
        emit exportStateChanged();
    }
    setBusy(false);
    setErrorMessage({});

    if (worker_) {
        worker_->enqueueClear(photoEpoch_);
    }

    if (localTools_) localTools_->onPhotoReset();
    if (workflow_) workflow_->onPhotoChanged();
    if (agent_) agent_->onActivePhotoChanged({});
    if (loupe_) loupe_->onPhotoCleared();
    if (ai_) ai_->resetPhotoTask();
    emit photoStateChanged();
    emit geometryUiChanged();
    emit persistenceChanged();
    emit frameInfoChanged();
}

bool DevelopController::editingBlockedByIdentityDecision() const noexcept {
    return photoIdentity_ && photoIdentity_->decisionBlocksCurrentPhoto();
}

void DevelopController::applyAdoptedIdentityState(const DarkroomState& adoptedState) {
    if (!hasPhoto_ || currentPath_.isEmpty()) return;
    DarkroomState next = adoptedState;
    next.params.rasterInput = isRasterPhoto_;
    next.params.x3fInput = isX3fPhoto_;
    next.params.dropAiForNormalX3f();
    const bool isV4RawForCs = !isRasterPhoto_ && !isX3fPhoto_;
    const bool keepCustomV4Cs = isV4RawForCs &&
        rawlab::supportsRawFrontEndV4(next.params.processingVersion) &&
        !next.params.captureSharpening.isLegacyV4Default() &&
        !next.params.captureSharpening.isLegacyV4SimpleOff();
    openBaselineCaptureSharpening_ = keepCustomV4Cs
        ? captureSharpeningDefaults_.toNewRawSettings()
        : CaptureSharpeningSettings::v4LegacyDefault();
    if (!isRasterPhoto_ && hasAsShotWb_ && next.params.wbMode == 0u &&
        !(next.lookKind == QStringLiteral("recipe") && !next.hasActiveRecipeOverlay())) {
        next.params.wbTempKelvin = asShotTempKelvin_;
        next.params.wbTint = asShotTint_;
    }

    // 选“沿用”只把旧调整载入，不算一次修改：清历史且不标脏、不触发自动保存。
    if (autoAdjust_) autoAdjust_->cancel();
    saveTimer_.stop();
    clearDetailRoiOverlay();
    clearMaskPreviews(false);
    exitCropToolInternal(false);
    clearHistory();
    state_ = std::move(next);
    lastCommittedState_ = state_;
    dirtySave_ = false;
    ++editGeneration_;
    lastCommittedGeneration_ = editGeneration_;

    ThumbnailCache::shared().invalidatePhoto(currentPath_);
    if (workspaceModel_.applyResolvedPhotoState(currentPath_, true, true)) {
        syncFolderViewFieldsFromWorkspace();
        if (workflow_) workflow_->onFolderChanged();
        emit folderChanged();
    }
    emit adjustmentsChanged();
    if (localTools_) localTools_->onExternalStateReplaced();
    if (loupe_) loupe_->onGeometryOrLensChanged();
    scheduleRender(false);
}

bool DevelopController::refuseUnreadEditsSave(bool emitSignals) {
    if (editsRead_) return false;
    saveStatusText_ = trKey(QStringLiteral("无法读取已保存的调整，原有记录未被覆盖。"));
    saveError_ = true;
    if (emitSignals) {
        if (agent_) agent_->clearStatusNotice();
        if (!exporting_ && !exportStatusMessage_.isEmpty()) {
            exportStatusMessage_.clear();
            emit exportStateChanged();
        }
        emit persistenceChanged();
    }
    return true;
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
            return trKey(r->name);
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
           std::abs(state_.params.blackPoint) > 1e-4f ||
           !state_.params.toneCurve.isDefault();
}

bool DevelopController::colorGroupModified() const noexcept {
    const bool wbModified = isRasterPhoto_
        ? (std::abs(state_.params.wbTempKelvin - 6500.0f) > 1e-2f || std::abs(state_.params.wbTint) > 1e-3f)
        : (state_.params.wbMode != 0u);
    return std::abs(state_.params.saturation) > 1e-4f ||
           std::abs(state_.params.vibrance) > 1e-4f ||
           wbModified ||
           !state_.params.hsl.isDefault() ||
           !state_.params.colorGrading.isDefault();
}

void DevelopController::refreshAnalogAvailability() {
    catalog_.refreshAnalog();
    emit catalogChanged();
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
