#include "WorkflowController.h"
#include "../DevelopController.h"
#include "../../Workspace/ThumbnailCache.h"
#include "sony2fuji_c.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QPointer>

#include <algorithm>
#include <chrono>
#include <thread>

namespace rawlab {
namespace {

void detectPhotoKind(const QString& path, bool& outIsRaster, bool& outIsX3f) {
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

std::optional<std::pair<double, double>> probeRawAsShotWbWithSession(
    sony2fuji_session* session,
    const QString& path,
    uint32_t processingVersion,
    uint32_t x3fMode,
    uint32_t exposureMode
) {
    if (session == nullptr) return std::nullopt;
    const std::string utf8 = path.toStdString();
    sony2fuji_recipe_wb_request req{};
    req.version = SONY2FUJI_RECIPE_WB_REQUEST_VERSION;
    req.struct_size = sizeof(req);
    req.input_path = utf8.c_str();
    req.processing_version = static_cast<sony2fuji_processing_version>(std::clamp<uint32_t>(processingVersion, 1u, kMaxProcessingVersion));
    req.x3f_mode = static_cast<sony2fuji_x3f_mode>(x3fMode);
    req.exposure_mode = static_cast<sony2fuji_raw_exposure_mode>(exposureMode);
    req.recipe_active = 1;
    req.recipe_strength = 1.0f;
    req.custom_wb = 0;
    req.temperature = 6500.0f;
    req.tint = 1.0f;

    sony2fuji_recipe_wb_result res{};
    res.version = SONY2FUJI_RECIPE_WB_RESULT_VERSION;
    res.struct_size = sizeof(res);
    if (sony2fuji_session_resolve_recipe_wb(session, &req, &res) == SONY2FUJI_STATUS_OK &&
        res.camera_calibrated != 0 &&
        std::isfinite(res.camera_temperature) && std::isfinite(res.camera_tint)) {
        return std::make_pair(static_cast<double>(res.camera_temperature), static_cast<double>(res.camera_tint));
    }
    return std::nullopt;
}

}  // namespace

WorkflowController::WorkflowController(DevelopController* owner)
    : QObject(owner), owner_(owner) {}

WorkflowController::~WorkflowController() {
    shutdown();
}

void WorkflowController::shutdown() {
    if (owner_ != nullptr && owner_->photoIdentity_) {
        owner_->photoIdentity_->cancelBatchPrecheck();
        owner_->photoIdentity_->setBatchExportPaused(false);
    }
    batchRunner_.cancel();
    (void)batchRunner_.waitForFinished(10000);
}

void WorkflowController::setDataDir(const QString& dirPath) {
    presetStore_.setDataDir(dirPath);
    reloadPresets();
    emit marksWriteXmpChanged();
}

void WorkflowController::onFolderChanged() {
    const QStringList visible = owner_->workspaceModel_.filteredPhotoPaths();
    QSet<QString> visibleCanon;
    for (const QString& p : visible) {
        visibleCanon.insert(WorkspaceFolderModel::canonicalizePath(p));
    }
    bool selChanged = false;
    for (auto it = selectedCanonPaths_.begin(); it != selectedCanonPaths_.end(); ) {
        if (!visibleCanon.contains(*it)) {
            it = selectedCanonPaths_.erase(it);
            selChanged = true;
        } else {
            ++it;
        }
    }
    if (selChanged) emit selectionChanged();
    emit filterChanged();
    emit cullChanged();
    emit batchTargetsChanged();
}

void WorkflowController::onPhotoChanged() {
    emit cullChanged();
    emit batchTargetsChanged();
}

QVariantList WorkflowController::userPresets() const {
    QVariantList out;
    out.reserve(presets_.size());
    for (const auto& p : presets_) {
        QVariantMap row;
        row.insert(QStringLiteral("id"), p.id);
        row.insert(QStringLiteral("name"), p.name);
        row.insert(QStringLiteral("displayName"),
                   p.isCorrupt
                       ? (p.name.isEmpty() ? owner_->trKey(QStringLiteral("损坏的预设"))
                                           : QStringLiteral("%1 (%2)").arg(p.name, owner_->trKey(QStringLiteral("损坏"))))
                       : p.name);
        row.insert(QStringLiteral("createdAt"), p.createdAt);
        row.insert(QStringLiteral("updatedAt"), p.updatedAt);
        row.insert(QStringLiteral("isCorrupt"), p.isCorrupt);
        row.insert(QStringLiteral("fieldCount"), p.isCorrupt ? 0 : AdjustmentTransferBridge::summarizePayloadBrief(p.payload).toInt());
        out.push_back(row);
    }
    return out;
}

const UserPresetEntry* WorkflowController::findPresetById(const QString& id) const {
    for (const auto& p : presets_) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

bool WorkflowController::presetNameExists(const QString& name) const {
    const QString norm = PresetStoreBridge::normalizePresetName(name);
    if (norm.isEmpty()) return false;
    for (const auto& p : presets_) {
        if (p.name == norm) return true;
    }
    return false;
}

void WorkflowController::reloadPresets() {
    QVector<UserPresetEntry> loaded;
    QString err;
    if (presetStore_.listPresets(loaded, &err)) {
        presets_ = std::move(loaded);
        if (!err.isEmpty()) presetStatusMessage_ = err;
    } else if (!err.isEmpty()) {
        presetStatusMessage_ = err;
    }
    emit presetsChanged();
}

bool WorkflowController::saveCurrentAsPreset(const QString& name, const QVariantMap& scopeMap, bool overwrite) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return false;
    if (!owner_->hasPhoto()) {
        presetStatusMessage_ = owner_->trKey(QStringLiteral("请先打开照片"));
        emit presetsChanged();
        return false;
    }
    TransferModuleScope scope = TransferModuleScope::fromVariantMap(scopeMap);
    // Stored User Presets in lutools strictly accept global adjustment values (no local_masks / spot_heal).
    scope.localMasks = false;
    scope.spotHeal = false;
    QJsonObject payload;
    QString err;
    if (!AdjustmentTransferBridge::captureTransferPayload(
            owner_->state_, owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, scope, payload, &err)) {
        presetStatusMessage_ = owner_->trKey(err);
        emit presetsChanged();
        return false;
    }
    UserPresetEntry saved;
    PresetWriteStamp stamp;
    if (!presetStore_.savePreset(name, payload, overwrite, &saved, &stamp, &err)) {
        presetStatusMessage_ = owner_->trKey(err);
        emit presetsChanged();
        return false;
    }
    if (stamp.valid && owner_->storeWatcher_) {
        owner_->storeWatcher_->recordSelfPresetWriteStamp(stamp.presetsNotifySeq, stamp.presetsJsonSha256);
    }
    presetStatusMessage_ = QStringLiteral("%1 · %2").arg(owner_->trKey(QStringLiteral("已保存预设")), saved.name);
    reloadPresets();
    return true;
}

bool WorkflowController::renamePreset(const QString& id, const QString& newName) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return false;
    UserPresetEntry renamed;
    PresetWriteStamp stamp;
    QString err;
    if (!presetStore_.renamePreset(id, newName, &renamed, &stamp, &err)) {
        reloadPresets();
        presetStatusMessage_ = owner_->trKey(err);
        emit presetsChanged();
        return false;
    }
    if (stamp.valid && owner_->storeWatcher_) {
        owner_->storeWatcher_->recordSelfPresetWriteStamp(stamp.presetsNotifySeq, stamp.presetsJsonSha256, 2u);
    }
    presetStatusMessage_ = QStringLiteral("%1 · %2").arg(owner_->trKey(QStringLiteral("已重命名预设")), renamed.name);
    reloadPresets();
    return true;
}

bool WorkflowController::deletePreset(const QString& id, bool isCorrupt) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return false;
    PresetWriteStamp stamp;
    QString err;
    const bool ok = presetStore_.deletePreset(id, isCorrupt, &stamp, &err);
    if (!ok) {
        presetStatusMessage_ = err.isEmpty() ? owner_->trKey(QStringLiteral("删除预设失败")) : owner_->trKey(err);
        emit presetsChanged();
        return false;
    }
    if (stamp.valid && owner_->storeWatcher_) {
        owner_->storeWatcher_->recordSelfPresetWriteStamp(stamp.presetsNotifySeq, stamp.presetsJsonSha256);
    }
    presetStatusMessage_ = owner_->trKey(QStringLiteral("已删除预设"));
    reloadPresets();
    return true;
}

bool WorkflowController::applyTransferPayloadToActivePhoto(
    const QJsonObject& payload,
    const QString& historyLabel,
    QString* errorOut
) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return false;
    if (!owner_->hasPhoto()) {
        if (errorOut) *errorOut = owner_->trKey(QStringLiteral("请先打开照片"));
        return false;
    }
    std::optional<std::pair<double, double>> wb;
    if (!owner_->isRasterPhoto_ && owner_->hasAsShotWb_) {
        wb = std::make_pair(static_cast<double>(owner_->asShotTempKelvin_), static_cast<double>(owner_->asShotTint_));
    }
    DarkroomState nextState;
    bool changed = false;
    QString rawErr;
    if (!AdjustmentTransferBridge::prepareAndApplyTransfer(
            payload, owner_->state_, owner_->catalog_, owner_->isRasterPhoto_, owner_->isX3fPhoto_,
            owner_->currentPath_, wb, nextState, changed, &rawErr)) {
        if (errorOut) *errorOut = owner_->trKey(rawErr);
        return false;
    }
    if (!changed) {
        return true;
    }
    const bool geomLensChanged =
        !(owner_->state_.params.geometry == nextState.params.geometry) ||
        !(owner_->state_.params.lensCorrection == nextState.params.lensCorrection);
    const bool procChanged =
        owner_->state_.params.processingVersion != nextState.params.processingVersion ||
        owner_->state_.params.exposureMode != nextState.params.exposureMode ||
        owner_->state_.params.x3fMode != nextState.params.x3fMode;
    owner_->recordHistoryBefore(historyLabel, {}, false);
    owner_->state_ = nextState;
    owner_->finalizeHistoryAfter();
    emit owner_->adjustmentsChanged();
    if (owner_->localTools_) owner_->localTools_->onExternalStateReplaced();
    if (owner_->loupe_) {
        if (geomLensChanged) owner_->loupe_->onGeometryOrLensChanged();
        else if (procChanged) owner_->loupe_->onProcessingSettingsChanged();
    }
    owner_->scheduleRender(false);
    owner_->scheduleSave(false);
    return true;
}

int WorkflowController::applyTransferPayloadToPaths(
    const QJsonObject& payload,
    const QStringList& targetPaths,
    const QString& historyLabel,
    QString* statusOut
) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return 0;
    if (targetPaths.isEmpty()) return 0;
    (void)owner_->flushPendingSave();
    const QString activeCanon = owner_->hasPhoto() ? WorkspaceFolderModel::canonicalizePath(owner_->currentPath_) : QString();

    int applied = 0;
    int skipped = 0;
    QString lastErr;
    sony2fuji_session* wbProbeSession = nullptr;
    struct ProbeSessionCloser {
        sony2fuji_session*& s;
        ~ProbeSessionCloser() { if (s) (void)sony2fuji_session_destroy(s); }
    } wbSessionGuard{wbProbeSession};

    for (const QString& path : targetPaths) {
        const QString canon = WorkspaceFolderModel::canonicalizePath(path);
        if (!activeCanon.isEmpty() && canon == activeCanon) {
            QString err;
            if (applyTransferPayloadToActivePhoto(payload, historyLabel, &err)) {
                ++applied;
            } else {
                ++skipped;
                lastErr = err;
            }
            continue;
        }
        bool isRaster = false;
        bool isX3f = false;
        detectPhotoKind(path, isRaster, isX3f);
        DarkroomState curState{};
        const bool existed = owner_->editStore_.loadPhotoEdit(path, owner_->catalog_, curState, nullptr, true, true);
        if (!existed) {
            curState.params.rasterInput = isRaster;
            curState.params.x3fInput = isX3f;
            if (!isRaster && !isX3f) {
                curState.params.captureSharpening = owner_->captureSharpeningDefaults_.toNewRawSettings();
                curState.params.rawDetail = curState.params.captureSharpening.enabled;
                curState.params.waveletDenoise = WaveletDenoiseState::baseline(curState.params.processingVersion, false, false, false);
            }
        }
        std::optional<std::pair<double, double>> targetWb;
        const bool payloadHasRecipe = payload.value(QStringLiteral("source")).toObject().contains(QStringLiteral("recipe"));
        if (!isRaster && (payloadHasRecipe || curState.lookKind == QStringLiteral("recipe"))) {
            if (wbProbeSession == nullptr) {
                (void)sony2fuji_session_create(&wbProbeSession);
            }
            targetWb = probeRawAsShotWbWithSession(
                wbProbeSession, path, curState.params.processingVersion, curState.params.x3fMode, curState.params.exposureMode
            );
        }
        DarkroomState nextState;
        bool changed = false;
        QString err;
        if (!AdjustmentTransferBridge::prepareAndApplyTransfer(
                payload, curState, owner_->catalog_, isRaster, isX3f, path, targetWb, nextState, changed, &err)) {
            ++skipped;
            lastErr = owner_->trKey(err);
            continue;
        }
        if (changed) {
            EditWriteStamp writeStamp{};
            const CaptureSharpeningSettings baseline = (!isRaster && !isX3f)
                ? owner_->captureSharpeningDefaults_.toNewRawSettings()
                : CaptureSharpeningSettings::v4LegacyDefault();
            if (!owner_->editStore_.savePhotoEdit(path, nextState, isRaster, &err, &writeStamp, baseline)) {
                ++skipped;
                lastErr = err;
                continue;
            }
            if (writeStamp.valid && owner_->storeWatcher_) {
                owner_->storeWatcher_->recordSelfWriteStamp(writeStamp.editsNotifySeq);
            }
            ThumbnailCache::shared().invalidatePhoto(path);
            (void)owner_->workspaceModel_.bumpPhotoRevision(path);
        }
        ++applied;
    }

    if (applied > 0) {
        owner_->syncFolderViewFieldsFromWorkspace();
        onFolderChanged();
        emit owner_->folderChanged();
    }
    if (statusOut) {
        if (skipped > 0) {
            *statusOut = QStringLiteral("%1 %2 (%3 %4)")
                .arg(owner_->trKey(QStringLiteral("已应用")), QString::number(applied),
                     owner_->trKey(QStringLiteral("跳过")), QString::number(skipped));
        } else {
            *statusOut = QStringLiteral("%1 %2").arg(owner_->trKey(QStringLiteral("已应用")), QString::number(applied));
        }
        if (applied == 0 && !lastErr.isEmpty()) {
            *statusOut = lastErr;
        }
    }
    return applied;
}

bool WorkflowController::applyPresetToCurrent(const QString& id) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return false;
    const UserPresetEntry* p = findPresetById(id);
    if (!p || p->isCorrupt) {
        presetStatusMessage_ = owner_->trKey(QStringLiteral("损坏的预设"));
        emit presetsChanged();
        return false;
    }
    QString err;
    const bool ok = applyTransferPayloadToActivePhoto(p->payload, QStringLiteral("应用预设"), &err);
    presetStatusMessage_ = ok
        ? QStringLiteral("%1 · %2").arg(owner_->trKey(QStringLiteral("已应用预设")), p->name)
        : err;
    emit presetsChanged();
    return ok;
}

int WorkflowController::runBatchTransferWithPrecheck(
    const QJsonObject& payload,
    const QStringList& targetPaths,
    const QString& historyLabel,
    bool isPreset
) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return 0;
    if (targetPaths.isEmpty()) return 0;
    (void)owner_->flushPendingSave();

    const QString activeCanon = owner_->hasPhoto() ? WorkspaceFolderModel::canonicalizePath(owner_->currentPath_) : QString();
    QStringList nonActiveTargets;
    for (const QString& p : targetPaths) {
        if (activeCanon.isEmpty() || WorkspaceFolderModel::canonicalizePath(p) != activeCanon) {
            nonActiveTargets.push_back(p);
        }
    }

    const bool mayNeedDecision =
        owner_->photoIdentity_ &&
        !nonActiveTargets.isEmpty() &&
        !owner_->editStore_.sessionContentChangedDecision().has_value() &&
        owner_->workspaceModel_.hasPotentialNeedsDecision(nonActiveTargets);

    if (!mayNeedDecision) {
        QString status;
        const int n = applyTransferPayloadToPaths(payload, targetPaths, historyLabel, &status);
        if (isPreset) {
            presetStatusMessage_ = status;
            emit presetsChanged();
        } else {
            transferStatusMessage_ = status;
            emit transferChanged();
        }
        return n;
    }

    QPointer<WorkflowController> self(this);
    owner_->photoIdentity_->runBatchPrecheck(
        nonActiveTargets,
        [self, payload, targetPaths, historyLabel, isPreset] {
            if (!self) return;
            QString status;
            (void)self->applyTransferPayloadToPaths(payload, targetPaths, historyLabel, &status);
            if (isPreset) {
                self->presetStatusMessage_ = status;
                emit self->presetsChanged();
            } else {
                self->transferStatusMessage_ = status;
                emit self->transferChanged();
            }
        }
    );
    return 0;
}

bool WorkflowController::waitForPendingBatchTransfer(int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeoutMs));
    while (owner_ != nullptr && owner_->photoIdentity_ && owner_->photoIdentity_->hasPendingBatchWork()) {
        QCoreApplication::processEvents();
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    QCoreApplication::processEvents();
    return true;
}

int WorkflowController::applyPresetToSelection(const QString& id) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return 0;
    const UserPresetEntry* p = findPresetById(id);
    if (!p || p->isCorrupt) {
        presetStatusMessage_ = owner_->trKey(QStringLiteral("损坏的预设"));
        emit presetsChanged();
        return 0;
    }
    const QStringList targets = selectedPhotoPaths();
    if (targets.isEmpty() && isActivePhotoVisibleInFilter()) {
        return applyPresetToCurrent(id) ? 1 : 0;
    }
    return runBatchTransferWithPrecheck(p->payload, targets, QStringLiteral("应用预设"), true);
}

bool WorkflowController::copyCurrentAdjustments(const QVariantMap& scopeMap) {
    if (!owner_->hasPhoto()) {
        transferStatusMessage_ = owner_->trKey(QStringLiteral("请先打开照片"));
        emit transferChanged();
        return false;
    }
    const TransferModuleScope scope = TransferModuleScope::fromVariantMap(scopeMap);
    QJsonObject payload;
    QString err;
    if (!AdjustmentTransferBridge::captureTransferPayload(
            owner_->state_, owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, scope, payload, &err)) {
        transferStatusMessage_ = owner_->trKey(err);
        emit transferChanged();
        return false;
    }
    clipboardPayload_ = payload;
    hasClipboard_ = true;
    clipboardSourceName_ = owner_->fileName_;
    clipboardSummary_ = AdjustmentTransferBridge::summarizePayloadBrief(payload);
    transferStatusMessage_ = QStringLiteral("%1 · %2")
        .arg(owner_->trKey(QStringLiteral("已复制调整")), clipboardSourceName_);
    emit transferChanged();
    return true;
}

bool WorkflowController::pasteToCurrentPhoto() {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return false;
    if (!hasClipboard_ || !owner_->hasPhoto()) return false;
    QString err;
    const bool ok = applyTransferPayloadToActivePhoto(clipboardPayload_, QStringLiteral("粘贴调整"), &err);
    transferStatusMessage_ = ok ? owner_->trKey(QStringLiteral("已粘贴调整")) : owner_->trKey(err);
    emit transferChanged();
    return ok;
}

int WorkflowController::pasteToSelectedPhotos() {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return 0;
    if (!hasClipboard_) return 0;
    QStringList targets = selectedPhotoPaths();
    if (targets.isEmpty() && isActivePhotoVisibleInFilter()) {
        return pasteToCurrentPhoto() ? 1 : 0;
    }
    return runBatchTransferWithPrecheck(clipboardPayload_, targets, QStringLiteral("粘贴调整"), false);
}

int WorkflowController::syncCurrentToSelectedPhotos(const QVariantMap& scopeMap) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return 0;
    if (!copyCurrentAdjustments(scopeMap)) return 0;
    const QString activeCanon = WorkspaceFolderModel::canonicalizePath(owner_->currentPath_);
    QStringList targets;
    for (const QString& p : selectedPhotoPaths()) {
        if (WorkspaceFolderModel::canonicalizePath(p) != activeCanon) {
            targets.push_back(p);
        }
    }
    if (targets.isEmpty()) {
        transferStatusMessage_ = owner_->trKey(QStringLiteral("请选择其他目标照片"));
        emit transferChanged();
        return 0;
    }
    return runBatchTransferWithPrecheck(clipboardPayload_, targets, QStringLiteral("同步调整"), false);
}

// --- Library Filtering ---

int WorkflowController::filterMinRating() const noexcept { return owner_->workspaceModel_.filterSpec().minRating; }
int WorkflowController::filterFlag() const noexcept { return owner_->workspaceModel_.filterSpec().flagFilter; }
QString WorkflowController::filterColor() const { return owner_->workspaceModel_.filterSpec().colorFilter; }
bool WorkflowController::filterEditedOnly() const noexcept { return owner_->workspaceModel_.filterSpec().editedOnly; }
QString WorkflowController::filterSearchQuery() const { return owner_->workspaceModel_.filterSpec().searchQuery; }
bool WorkflowController::hasActiveFilter() const noexcept { return !owner_->workspaceModel_.filterSpec().isDefault(); }
int WorkflowController::totalFolderPhotoCount() const noexcept { return owner_->workspaceModel_.totalPhotoCount(); }
int WorkflowController::filteredFolderPhotoCount() const noexcept { return owner_->workspaceModel_.filteredPhotoPaths().size(); }

void WorkflowController::applyFilterSpec(const LibraryFilterSpec& next) {
    if (next == owner_->workspaceModel_.filterSpec()) return;
    owner_->workspaceModel_.setFilterSpec(next);
    onFolderChanged();
    emit owner_->folderChanged();
}

void WorkflowController::setFilterMinRating(int rating) {
    LibraryFilterSpec s = owner_->workspaceModel_.filterSpec();
    s.minRating = std::clamp(rating, 0, 5);
    applyFilterSpec(s);
}

void WorkflowController::setFilterFlag(int flagFilter) {
    LibraryFilterSpec s = owner_->workspaceModel_.filterSpec();
    s.flagFilter = (flagFilter == 1 || flagFilter == -1 || flagFilter == 2) ? flagFilter : 0;
    applyFilterSpec(s);
}

void WorkflowController::setFilterColor(const QString& color) {
    LibraryFilterSpec s = owner_->workspaceModel_.filterSpec();
    s.colorFilter = XmpSidecarMetadata::normalizeColorLabel(color);
    applyFilterSpec(s);
}

void WorkflowController::setFilterEditedOnly(bool editedOnly) {
    LibraryFilterSpec s = owner_->workspaceModel_.filterSpec();
    s.editedOnly = editedOnly;
    applyFilterSpec(s);
}

void WorkflowController::setFilterSearchQuery(const QString& query) {
    LibraryFilterSpec s = owner_->workspaceModel_.filterSpec();
    s.searchQuery = query;
    applyFilterSpec(s);
}

void WorkflowController::clearFilters() {
    applyFilterSpec(LibraryFilterSpec{});
}

// --- Multi-Selection ---

QStringList WorkflowController::selectedPhotoPaths() const {
    QStringList out;
    const QStringList visible = owner_->workspaceModel_.filteredPhotoPaths();
    for (const QString& p : visible) {
        if (selectedCanonPaths_.contains(WorkspaceFolderModel::canonicalizePath(p))) {
            out.push_back(p);
        }
    }
    return out;
}

bool WorkflowController::isPhotoSelected(const QString& photoPath) const {
    return selectedCanonPaths_.contains(WorkspaceFolderModel::canonicalizePath(photoPath));
}

void WorkflowController::selectPhotoSingle(const QString& photoPath) {
    const QString canon = WorkspaceFolderModel::canonicalizePath(photoPath);
    if (canon.isEmpty()) return;
    selectedCanonPaths_.clear();
    selectedCanonPaths_.insert(canon);
    selectionAnchorPath_ = canon;
    emit selectionChanged();
    emit batchTargetsChanged();
}

void WorkflowController::togglePhotoSelected(const QString& photoPath) {
    const QString canon = WorkspaceFolderModel::canonicalizePath(photoPath);
    if (canon.isEmpty()) return;
    if (selectedCanonPaths_.contains(canon)) {
        selectedCanonPaths_.remove(canon);
    } else {
        selectedCanonPaths_.insert(canon);
        selectionAnchorPath_ = canon;
    }
    emit selectionChanged();
    emit batchTargetsChanged();
}

void WorkflowController::selectPhotoRangeTo(const QString& photoPath) {
    const QString targetCanon = WorkspaceFolderModel::canonicalizePath(photoPath);
    if (targetCanon.isEmpty()) return;
    const QStringList visible = owner_->workspaceModel_.filteredPhotoPaths();
    QStringList visibleCanon;
    visibleCanon.reserve(visible.size());
    for (const QString& p : visible) visibleCanon.push_back(WorkspaceFolderModel::canonicalizePath(p));

    const int targetIdx = visibleCanon.indexOf(targetCanon);
    if (targetIdx < 0) return;
    int anchorIdx = selectionAnchorPath_.isEmpty() ? -1 : visibleCanon.indexOf(selectionAnchorPath_);
    if (anchorIdx < 0 && owner_->hasPhoto()) {
        anchorIdx = visibleCanon.indexOf(WorkspaceFolderModel::canonicalizePath(owner_->currentPath_));
    }
    if (anchorIdx < 0) anchorIdx = targetIdx;
    const int lo = std::min(anchorIdx, targetIdx);
    const int hi = std::max(anchorIdx, targetIdx);
    for (int i = lo; i <= hi; ++i) {
        selectedCanonPaths_.insert(visibleCanon.at(i));
    }
    emit selectionChanged();
    emit batchTargetsChanged();
}

void WorkflowController::selectAllVisible() {
    selectedCanonPaths_.clear();
    for (const QString& p : owner_->workspaceModel_.filteredPhotoPaths()) {
        selectedCanonPaths_.insert(WorkspaceFolderModel::canonicalizePath(p));
    }
    emit selectionChanged();
    emit batchTargetsChanged();
}

void WorkflowController::clearSelection() {
    if (selectedCanonPaths_.isEmpty()) return;
    selectedCanonPaths_.clear();
    selectionAnchorPath_.clear();
    emit selectionChanged();
    emit batchTargetsChanged();
}

// --- Star Rating, Pick/Reject Flag, Color Label ---

int WorkflowController::currentPhotoRating() const {
    if (!owner_->hasPhoto()) return 0;
    return owner_->workspaceModel_.photoCullMetadata(owner_->currentPath_).rating;
}

int WorkflowController::currentPhotoPickFlag() const {
    if (!owner_->hasPhoto()) return 0;
    return owner_->workspaceModel_.photoCullMetadata(owner_->currentPath_).pickFlag;
}

QString WorkflowController::currentPhotoColorLabel() const {
    if (!owner_->hasPhoto()) return {};
    return owner_->workspaceModel_.photoCullMetadata(owner_->currentPath_).colorLabel;
}

bool WorkflowController::isActivePhotoVisibleInFilter() const {
    if (!owner_->hasPhoto() || owner_->currentPath_.isEmpty()) return false;
    if (owner_->workspaceModel_.totalPhotoCount() == 0) return true;
    const QString activeCanon = WorkspaceFolderModel::canonicalizePath(owner_->currentPath_);
    for (const QString& p : owner_->workspaceModel_.filteredPhotoPaths()) {
        if (WorkspaceFolderModel::canonicalizePath(p) == activeCanon) return true;
    }
    return false;
}

QStringList WorkflowController::resolveCullTargets(bool applyToSelection) const {
    if (applyToSelection) {
        if (!selectedCanonPaths_.isEmpty()) {
            return selectedPhotoPaths();
        }
        return isActivePhotoVisibleInFilter() ? QStringList{owner_->currentPath_} : QStringList{};
    }
    if (owner_->hasPhoto() && !owner_->currentPath_.isEmpty()) {
        return {owner_->currentPath_};
    }
    return {};
}

bool WorkflowController::changeMarks(const QStringList& targets, const std::function<void(PhotoCullMetadata&)>& change) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return false;
    if (targets.isEmpty()) return false;
    QString error;
    if (owner_->workspaceModel_.changePhotoMarks(targets, change, error)) {
        onFolderChanged();
        emit owner_->folderChanged();
        emit cullChanged();
    }
    reportMarkError(error);
    return error.isEmpty();
}

// 和编辑保存失败用同一个位置：状态栏，所有工作区都看得到。
void WorkflowController::reportMarkError(const QString& error) {
    if (error.isEmpty() && (markError_.isEmpty() || owner_->saveStatusText_ != markError_)) return;
    markError_ = error;
    owner_->saveStatusText_ = error;
    owner_->saveError_ = !error.isEmpty();
    if (!error.isEmpty() && owner_->agent_) owner_->agent_->clearStatusNotice();
    if (!error.isEmpty() && !owner_->exporting_ && !owner_->exportStatusMessage_.isEmpty()) {
        owner_->exportStatusMessage_.clear();
        emit owner_->exportStateChanged();
    }
    emit owner_->persistenceChanged();
}

PhotoCullMetadata WorkflowController::firstTargetMarks(const QStringList& targets) const {
    return targets.isEmpty() ? PhotoCullMetadata{} : owner_->workspaceModel_.photoCullMetadata(targets.constFirst());
}

bool WorkflowController::setRating(int rating, bool applyToSelection) {
    const int next = std::clamp(rating, 0, 5);
    return changeMarks(resolveCullTargets(applyToSelection), [next](PhotoCullMetadata& m) { m.rating = next; });
}

bool WorkflowController::togglePickFlag(bool applyToSelection) {
    const QStringList targets = resolveCullTargets(applyToSelection);
    const int next = firstTargetMarks(targets).pickFlag == 1 ? 0 : 1;
    return changeMarks(targets, [next](PhotoCullMetadata& m) { m.pickFlag = next; });
}

bool WorkflowController::toggleRejectFlag(bool applyToSelection) {
    const QStringList targets = resolveCullTargets(applyToSelection);
    const int next = firstTargetMarks(targets).pickFlag == -1 ? 0 : -1;
    return changeMarks(targets, [next](PhotoCullMetadata& m) { m.pickFlag = next; });
}

bool WorkflowController::clearPickFlag(bool applyToSelection) {
    return changeMarks(resolveCullTargets(applyToSelection), [](PhotoCullMetadata& m) { m.pickFlag = 0; });
}

bool WorkflowController::toggleColorLabel(const QString& color, bool applyToSelection) {
    const QStringList targets = resolveCullTargets(applyToSelection);
    const QString norm = XmpSidecarMetadata::normalizeColorLabel(color);
    const QString next = firstTargetMarks(targets).colorLabel == norm ? QString() : norm;
    return changeMarks(targets, [next](PhotoCullMetadata& m) { m.colorLabel = next; });
}

bool WorkflowController::marksWriteXmp() const noexcept { return owner_->workspaceModel_.markStore().writesXmp(); }

void WorkflowController::setMarksWriteXmp(bool enabled) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return;
    if (!owner_->workspaceModel_.markStore().setWritesXmp(enabled)) {
        reportMarkError(owner_->trKey(QStringLiteral("无法读取或写入文件，请检查路径和访问权限。")));
    }
    emit marksWriteXmpChanged();
}

}  // namespace rawlab
