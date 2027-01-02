#include "DevelopController.h"
#include "Ui/ParameterInputGuard.h"

#include "../Workspace/ThumbnailCache.h"

#include <QDir>
#include <QFileInfo>

#include <cmath>

namespace rawlab {
namespace {

// 这几组数值存盘时只留四位小数，编辑里的（例如色轮拖出来的）更细。两边都按存下来的样子比，
// 否则自己刚存的内容也会被当成别的程序改的。
SdrDevelopParams asStored(SdrDevelopParams p) {
    p.toneCurve = ToneCurveState::fromStoreJson(p.toneCurve.toStoreJson());
    p.colorGrading = ColorGradingState::fromStoreJson(p.colorGrading.toStoreJson());
    p.hsl = HslState::fromStoreJson(p.hsl.toStoreJson());
    for (double* v : {&p.captureSharpening.radius, &p.captureSharpening.threshold, &p.captureSharpening.cornerBoost}) {
        *v = std::round(*v * 10000.0) / 10000.0;
    }
    return p;
}

bool statesEffectivelyEqual(const DarkroomState& a, const DarkroomState& b, bool isRaster, bool isX3f) {
    SdrDevelopParams pa = asStored(a.params);
    SdrDevelopParams pb = asStored(b.params);
    pa.rasterInput = isRaster;
    pb.rasterInput = isRaster;
    pa.x3fInput = isX3f;
    pb.x3fInput = isX3f;
    const bool strengthEq = (a.lookKind != QStringLiteral("recipe") ||
                             std::abs(a.params.lookStrength - b.params.lookStrength) < 1e-6f);
    return pa == pb &&
           strengthEq &&
           a.lookKind == b.lookKind &&
           a.lookId == b.lookId &&
           a.masterRecipeSettingsVersion == b.masterRecipeSettingsVersion &&
           a.recipeOverlay == b.recipeOverlay &&
           a.opticalDiffusion.toJson(false) == b.opticalDiffusion.toJson(false) &&
           a.filmEmulsion.toJson(false) == b.filmEmulsion.toJson(false);
}

}  // namespace

// 同步 Linux 不直接编辑、只原样带走的字段（HDR、wrapper/state/unknown_slices 及胶片/柔焦未知项），
// 避免下次保存把外部程序刚更新的透传字段写回旧值。
void adoptCarriedFields(DarkroomState& dst, const DarkroomState& src) {
    dst.preservedWrapper = src.preservedWrapper;
    dst.preservedState = src.preservedState;
    dst.preservedSettings = src.preservedSettings;
    dst.preservedUnknownSlices = src.preservedUnknownSlices;
    dst.opticalDiffusion.unknownRoot = src.opticalDiffusion.unknownRoot;
    dst.opticalDiffusion.unknownRecovery = src.opticalDiffusion.unknownRecovery;
    dst.filmEmulsion.unknownRoot = src.filmEmulsion.unknownRoot;
    dst.filmEmulsion.unknownHalation = src.filmEmulsion.unknownHalation;
    dst.filmEmulsion.unknownGrain = src.filmEmulsion.unknownGrain;
    dst.filmEmulsion.unknownLab = src.filmEmulsion.unknownLab;
    dst.filmEmulsion.unknownAcutance = src.filmEmulsion.unknownAcutance;
    dst.filmEmulsion.unknownNegativeScan = src.filmEmulsion.unknownNegativeScan;
}

void DevelopController::initWorkspaceAndWatcher() {
    workspaceModel_.setDataDir(editStore_.dataDir());
    workspaceModel_.loadWorkspace();
    storeWatcher_ = std::make_unique<ExternalStoreWatcher>(this);
    storeWatcher_->setDataDir(editStore_.dataDir());
    connect(storeWatcher_.get(), &ExternalStoreWatcher::externalEditsChanged, this, [this]() {
        if (handledSaveEpoch_ != queuedSaveEpoch_) {
            // 等自己的保存在界面线程登记完再看磁盘。只等保存线程写完不够：结果还排在事件队列里时，
            // lastCommittedState_ 仍是上一次的内容，自己刚写的会被当成别的程序改的。
            deferredExternalEditsCheck_ = true;
            return;
        }
        evaluateExternalEditsChange();
    });
    connect(storeWatcher_.get(), &ExternalStoreWatcher::externalPresetsChanged, this, [this]() {
        catalog_.reload();
        if (workflow_) workflow_->reloadPresets();
        emit catalogChanged();
    });
    syncFolderViewFieldsFromWorkspace();
}

void DevelopController::syncFolderViewFieldsFromWorkspace() {
    currentFolderPath_ = workspaceModel_.selectedFolderPath();
    currentFolderName_ = workspaceModel_.selectedFolderName();
    folderPhotoPaths_ = workspaceModel_.photoPaths();
    folderPhotoNames_ = workspaceModel_.photoNames();
    currentFolderIndex_ = hasPhoto_ ? workspaceModel_.indexOfPhoto(currentPath_) : -1;
}

void DevelopController::openDirectory(const QString& dirPath) {
    if (agent_ && agent_->takeoverLocked()) return;
    const QString trimmed = dirPath.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    const QFileInfo info(trimmed);
    if (!info.exists() || !info.isDir()) {
        return;
    }
    (void)workspaceModel_.addRootFolder(info.absoluteFilePath());
    (void)workspaceModel_.selectFolder(info.absoluteFilePath());
    syncFolderViewFieldsFromWorkspace();
    if (workflow_) workflow_->onFolderChanged();
    emit folderChanged();

    const QVariantList visiblePhotos = workspaceModel_.folderPhotos();
    if (!visiblePhotos.isEmpty()) {
        openFolderPhoto(visiblePhotos.at(0).toMap().value(QStringLiteral("index")).toInt());
    } else {
        clearPhoto();
        currentFolderIndex_ = -1;
        emit folderChanged();
    }
    if (photoIdentity_) photoIdentity_->scheduleFolderCandidateScan();
}

void DevelopController::openDirectoryUrl(const QUrl& dirUrl) {
    if (dirUrl.isLocalFile()) {
        openDirectory(dirUrl.toLocalFile());
    } else if (dirUrl.isValid()) {
        openDirectory(dirUrl.toString());
    }
}

void DevelopController::openFolderPhoto(int index) {
    if (agent_ && agent_->takeoverLocked()) return;
    if (index < 0 || index >= folderPhotoPaths_.size()) {
        return;
    }
    if (currentFolderIndex_ >= 0 && index != currentFolderIndex_) {
        navigationDirection_ = (index < currentFolderIndex_) ? -1 : 1;
    }
    currentFolderIndex_ = index;
    emit folderChanged();
    openFile(folderPhotoPaths_.at(index));
}

void DevelopController::addWorkspaceFolder(const QString& dirPath) {
    if (agent_ && agent_->takeoverLocked()) return;
    const QString trimmed = dirPath.trimmed();
    if (trimmed.isEmpty() || !QFileInfo(trimmed).isDir()) {
        return;
    }
    const bool wasEmpty = workspaceModel_.selectedFolderPath().isEmpty();
    (void)workspaceModel_.addRootFolder(trimmed);
    if (wasEmpty) {
        (void)workspaceModel_.selectFolder(trimmed);
    }
    syncFolderViewFieldsFromWorkspace();
    if (wasEmpty && photoIdentity_) photoIdentity_->scheduleFolderCandidateScan();
    if (workflow_) workflow_->onFolderChanged();
    emit folderChanged();
    const QVariantList visiblePhotos = workspaceModel_.folderPhotos();
    if (wasEmpty && !hasPhoto_ && !visiblePhotos.isEmpty()) {
        openFolderPhoto(visiblePhotos.at(0).toMap().value(QStringLiteral("index")).toInt());
    }
}

void DevelopController::addWorkspaceFolderUrl(const QUrl& dirUrl) {
    if (dirUrl.isLocalFile()) {
        addWorkspaceFolder(dirUrl.toLocalFile());
    } else if (dirUrl.isValid()) {
        addWorkspaceFolder(dirUrl.toString());
    }
}

void DevelopController::removeWorkspaceFolder(const QString& dirPath) {
    if (agent_ && agent_->takeoverLocked()) return;
    if (!workspaceModel_.removeRootFolder(dirPath)) {
        return;
    }
    syncFolderViewFieldsFromWorkspace();
    if (workflow_) workflow_->onFolderChanged();
    emit folderChanged();
}

void DevelopController::selectWorkspaceFolder(const QString& dirPath) {
    if (agent_ && agent_->takeoverLocked()) return;
    if (!workspaceModel_.selectFolder(dirPath)) {
        return;
    }
    syncFolderViewFieldsFromWorkspace();
    if (photoIdentity_) photoIdentity_->scheduleFolderCandidateScan();
    if (workflow_) workflow_->onFolderChanged();
    emit folderChanged();
    const QVariantList visiblePhotos = workspaceModel_.folderPhotos();
    if (!visiblePhotos.isEmpty() && currentFolderIndex_ < 0) {
        openFolderPhoto(visiblePhotos.at(0).toMap().value(QStringLiteral("index")).toInt());
    } else if (visiblePhotos.isEmpty() && hasPhoto_) {
        clearPhoto();
        currentFolderIndex_ = -1;
        emit folderChanged();
    }
}

void DevelopController::toggleWorkspaceFolderExpanded(const QString& dirPath) {
    if (!workspaceModel_.toggleFolderExpanded(dirPath)) {
        return;
    }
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
    const bool folderSwitched = workspaceModel_.ensureParentFolderTracked(filePath);
    syncFolderViewFieldsFromWorkspace();
    bool rescanned = false;
    if (currentFolderIndex_ < 0) {
        workspaceModel_.rescanActiveFolder();
        syncFolderViewFieldsFromWorkspace();
        rescanned = true;
    }
    if ((folderSwitched || rescanned) && photoIdentity_) {
        photoIdentity_->scheduleFolderCandidateScan();
    }
    if (workflow_) workflow_->onFolderChanged();
    emit folderChanged();
}

bool DevelopController::drainPendingSaves(int timeoutMs) {
    if (saveTimer_.isActive()) {
        saveTimer_.stop();
        if (dirtySave_ && hasPhoto_ && !currentPath_.isEmpty()) {
            enqueueAsyncSaveCurrent();
        }
    }
    return editStore_.drainPendingSaves(timeoutMs);
}

void DevelopController::checkExternalStoreNow() {
    if (storeWatcher_) {
        storeWatcher_->checkNow();
    }
}

void DevelopController::setAutoSaveTimerEnabled(bool enabled) {
    autoSaveTimerEnabled_ = enabled;
    if (!enabled) {
        saveTimer_.stop();
    }
}

void DevelopController::evaluateExternalEditsChange() {
    deferredExternalEditsCheck_ = false;
    if (workspaceModel_.refreshEditedState()) {
        if (workflow_) workflow_->onFolderChanged();
        emit folderChanged();
    }
    if (photoIdentity_) photoIdentity_->scheduleFolderCandidateScan();

    if (!hasPhoto_ || currentPath_.isEmpty() || editingBlockedByIdentityDecision()) {
        return;
    }

    DarkroomState diskState{};
    PhotoIdentityResolutionInfo extResolution{};
    const bool loaded = editStore_.loadPhotoEdit(
        currentPath_, catalog_, diskState, nullptr, true, true, &extResolution
    );
    if (extResolution.needsDecision()) {
        // 外部改动检查撞上同位置内容已变：保持当前打开照片的样子不动，不重置成中性。
        return;
    }
    if (!loaded) {
        diskState = DarkroomState{};
        diskState.params.x3fInput = isX3fPhoto_;
        if (!isRasterPhoto_ && !isX3fPhoto_) {
            diskState.params.captureSharpening = openBaselineCaptureSharpening_;
            diskState.params.rawDetail = openBaselineCaptureSharpening_.enabled;
        }
        diskState.params.waveletDenoise = WaveletDenoiseState::baseline(diskState.params.processingVersion, isRasterPhoto_, isX3fPhoto_, false);
        if (!isRasterPhoto_ && hasAsShotWb_) {
            diskState.params.wbTempKelvin = asShotTempKelvin_;
            diskState.params.wbTint = asShotTint_;
        }
    } else {
        diskState.params.x3fInput = isX3fPhoto_;
        diskState.params.dropAiForNormalX3f();
        if (!isRasterPhoto_ && hasAsShotWb_ &&
            diskState.params.wbMode == 0u &&
            !(diskState.lookKind == QStringLiteral("recipe") && !diskState.hasActiveRecipeOverlay())) {
            diskState.params.wbTempKelvin = asShotTempKelvin_;
            diskState.params.wbTint = asShotTint_;
        }
    }

    if (!dirtySave_) {
        if (!statesEffectivelyEqual(diskState, state_, isRasterPhoto_, isX3fPhoto_)) {
            applyExternalStateToEditor(diskState, true);
        } else {
            adoptCarriedFields(state_, diskState);
            lastCommittedState_ = diskState;
        }
        return;
    }

    // User has an unsaved local draft: never overwrite it. Stop pending auto-save timer
    // and present the non-blocking conflict banner when disk diverged from last committed state.
    if (!statesEffectivelyEqual(diskState, lastCommittedState_, isRasterPhoto_, isX3fPhoto_)) {
        saveTimer_.stop();
        pendingExternalState_ = diskState;
        hasPendingExternalState_ = true;
        if (!externalReloadBannerVisible_) {
            externalReloadBannerVisible_ = true;
            externalReloadMessage_ = trKey(QStringLiteral("检测到外部编辑更新"));
            emit externalReloadChanged();
        }
    } else {
        adoptCarriedFields(state_, diskState);
        adoptCarriedFields(lastCommittedState_, diskState);
        if (externalReloadBannerVisible_ || hasPendingExternalState_) {
            hasPendingExternalState_ = false;
            if (externalReloadBannerVisible_) {
                externalReloadBannerVisible_ = false;
                externalReloadMessage_.clear();
                emit externalReloadChanged();
            }
        }
    }
}

void DevelopController::applyExternalStateToEditor(const DarkroomState& diskState, bool notifySynced) {
    ParameterInputGuard::cancelPendingInputs();
    if (autoAdjust_) autoAdjust_->cancel();
    (void)editStore_.bumpPhotoSaveEpoch(currentPath_);
    saveTimer_.stop();
    clearDetailRoiOverlay();
    clearMaskPreviews(false);
    exitCropToolInternal(false);
    clearHistory();
    dirtySave_ = false;
    ++editGeneration_;
    lastCommittedGeneration_ = editGeneration_;
    state_ = diskState;
    state_.params.rasterInput = isRasterPhoto_;
    state_.params.x3fInput = isX3fPhoto_;
    lastCommittedState_ = state_;
    hasPendingExternalState_ = false;
    if (QFileInfo(currentPath_).isFile()) editsRead_ = true;
    if (externalReloadBannerVisible_) {
        externalReloadBannerVisible_ = false;
        externalReloadMessage_.clear();
        emit externalReloadChanged();
    }

    ThumbnailCache::shared().invalidatePhoto(currentPath_);
    (void)workspaceModel_.bumpPhotoRevision(currentPath_);
    syncFolderViewFieldsFromWorkspace();
    emit folderChanged();

    if (notifySynced) {
        saveStatusText_ = trKey(QStringLiteral("已同步外部编辑"));
        saveError_ = false;
        if (!exporting_ && !exportStatusMessage_.isEmpty()) {
            exportStatusMessage_.clear();
            emit exportStateChanged();
        }
        emit persistenceChanged();
    }

    emit adjustmentsChanged();
    if (localTools_) localTools_->onExternalStateReplaced();
    if (loupe_) loupe_->onGeometryOrLensChanged();
    scheduleRender(false);
}

void DevelopController::acceptExternalReload() {
    if (agent_ && agent_->takeoverLocked()) return;
    if (!hasPendingExternalState_) {
        if (externalReloadBannerVisible_) {
            externalReloadBannerVisible_ = false;
            externalReloadMessage_.clear();
            emit externalReloadChanged();
        }
        return;
    }
    const DarkroomState next = pendingExternalState_;
    DarkroomState onDisk{};
    const bool loaded = editStore_.loadPhotoEdit(currentPath_, catalog_, onDisk, nullptr, true, true);
    if (loaded) {
        onDisk.params.x3fInput = isX3fPhoto_;
        onDisk.params.dropAiForNormalX3f();
        if (!isRasterPhoto_ && hasAsShotWb_ && onDisk.params.wbMode == 0u &&
            !(onDisk.lookKind == QStringLiteral("recipe") && !onDisk.hasActiveRecipeOverlay())) {
            onDisk.params.wbTempKelvin = asShotTempKelvin_;
            onDisk.params.wbTint = asShotTint_;
        }
    }
    const bool diskMatches = loaded && statesEffectivelyEqual(onDisk, next, isRasterPhoto_, isX3fPhoto_);
    applyExternalStateToEditor(next, true);
    if (!diskMatches && hasPhoto_) {
        dirtySave_ = true;
        (void)flushPendingSave();
    }
}

void DevelopController::keepLocalDraftOverExternal() {
    if (agent_ && agent_->takeoverLocked()) return;
    if (hasPendingExternalState_) {
        adoptCarriedFields(state_, pendingExternalState_);
    }
    hasPendingExternalState_ = false;
    if (externalReloadBannerVisible_) {
        externalReloadBannerVisible_ = false;
        externalReloadMessage_.clear();
        emit externalReloadChanged();
    }
    if (dirtySave_ && hasPhoto_) {
        (void)flushPendingSave();
    }
}

}  // namespace rawlab
