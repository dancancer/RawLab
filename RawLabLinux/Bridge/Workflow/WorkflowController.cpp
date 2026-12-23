#include "WorkflowController.h"
#include "../DevelopController.h"
#include "../../Workspace/ThumbnailCache.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>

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

std::optional<std::pair<double, double>> probeRawAsShotWb(const QString& path) {
    sony2fuji_session* session = nullptr;
    if (sony2fuji_session_create(&session) != SONY2FUJI_STATUS_OK || session == nullptr) {
        return std::nullopt;
    }
    struct SessionCloser {
        sony2fuji_session* s;
        ~SessionCloser() { if (s) (void)sony2fuji_session_destroy(s); }
    } closer{session};

    sony2fuji_gpu_config gpu{};
    gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
    gpu.struct_size = sizeof(gpu);
    gpu.mode = SONY2FUJI_GPU_OFF;
    (void)sony2fuji_session_set_gpu_config(session, &gpu);

    const std::string utf8 = path.toStdString();
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_RAW;
    opts.input_path = utf8.c_str();
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
    opts.long_edge = 256u;

    sony2fuji_buffer outBuf{};
    const sony2fuji_status st = sony2fuji_session_render_committed(session, &opts, &outBuf, nullptr);
    sony2fuji_release_buffer(&outBuf);
    if (st != SONY2FUJI_STATUS_OK) {
        return std::nullopt;
    }
    float temp = 6500.0f;
    float tint = 0.0f;
    if (sony2fuji_session_get_effective_raw_white_balance(session, &temp, &tint) == SONY2FUJI_STATUS_OK) {
        return std::make_pair(static_cast<double>(temp), static_cast<double>(tint));
    }
    if (sony2fuji_session_get_raw_white_balance(session, &temp, &tint) == SONY2FUJI_STATUS_OK) {
        return std::make_pair(static_cast<double>(temp), static_cast<double>(tint));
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
    batchRunner_.cancel();
    (void)batchRunner_.waitForFinished(10000);
}

void WorkflowController::setDataDir(const QString& dirPath) {
    presetStore_.setDataDir(dirPath);
    reloadPresets();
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
}

void WorkflowController::onPhotoChanged() {
    emit cullChanged();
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
    UserPresetEntry renamed;
    PresetWriteStamp stamp;
    QString err;
    if (!presetStore_.renamePreset(id, newName, &renamed, &stamp, &err)) {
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
    PresetWriteStamp stamp;
    QString err;
    const bool ok = presetStore_.deletePreset(id, !isCorrupt, &stamp, &err);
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
    if (!AdjustmentTransferBridge::prepareAndApplyTransfer(
            payload, owner_->state_, owner_->catalog_, owner_->isRasterPhoto_, owner_->isX3fPhoto_,
            owner_->currentPath_, wb, nextState, changed, errorOut)) {
        return false;
    }
    if (!changed) {
        return true;
    }
    owner_->recordHistoryBefore(historyLabel, {}, false);
    owner_->state_ = nextState;
    owner_->finalizeHistoryAfter();
    emit owner_->adjustmentsChanged();
    if (owner_->localTools_) owner_->localTools_->onExternalStateReplaced();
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
    if (targetPaths.isEmpty()) return 0;
    (void)owner_->flushPendingSave();
    const QString activeCanon = owner_->hasPhoto() ? WorkspaceFolderModel::canonicalizePath(owner_->currentPath_) : QString();

    int applied = 0;
    int skipped = 0;
    QString lastErr;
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
        const bool existed = owner_->editStore_.loadPhotoEdit(path, owner_->catalog_, curState, nullptr, true);
        if (!existed) {
            curState.params.rasterInput = isRaster;
            curState.params.x3fInput = isX3f;
            if (!isRaster && !isX3f) {
                curState.params.captureSharpening = owner_->captureSharpeningDefaults_.toNewRawSettings();
                curState.params.rawDetail = curState.params.captureSharpening.enabled;
            }
        }
        std::optional<std::pair<double, double>> targetWb;
        const bool payloadHasRecipe = payload.value(QStringLiteral("source")).toObject().contains(QStringLiteral("recipe"));
        if (!isRaster && (payloadHasRecipe || curState.lookKind == QStringLiteral("recipe"))) {
            targetWb = probeRawAsShotWb(path);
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
                owner_->storeWatcher_->recordSelfWriteStamp(writeStamp.editsNotifySeq, writeStamp.editsJsonSha256);
            }
            ThumbnailCache::shared().invalidatePhoto(path);
            (void)owner_->workspaceModel_.bumpPhotoRevision(path);
        }
        ++applied;
    }

    if (applied > 0) {
        owner_->syncFolderViewFieldsFromWorkspace();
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

int WorkflowController::applyPresetToSelection(const QString& id) {
    const UserPresetEntry* p = findPresetById(id);
    if (!p || p->isCorrupt) {
        presetStatusMessage_ = owner_->trKey(QStringLiteral("损坏的预设"));
        emit presetsChanged();
        return 0;
    }
    const QStringList targets = selectedPhotoPaths();
    if (targets.isEmpty() && owner_->hasPhoto()) {
        return applyPresetToCurrent(id) ? 1 : 0;
    }
    QString status;
    const int n = applyTransferPayloadToPaths(p->payload, targets, QStringLiteral("应用预设"), &status);
    presetStatusMessage_ = status;
    emit presetsChanged();
    return n;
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
    if (!hasClipboard_ || !owner_->hasPhoto()) return false;
    QString err;
    const bool ok = applyTransferPayloadToActivePhoto(clipboardPayload_, QStringLiteral("粘贴调整"), &err);
    transferStatusMessage_ = ok ? owner_->trKey(QStringLiteral("已粘贴调整")) : owner_->trKey(err);
    emit transferChanged();
    return ok;
}

int WorkflowController::pasteToSelectedPhotos() {
    if (!hasClipboard_) return 0;
    QStringList targets = selectedPhotoPaths();
    if (targets.isEmpty() && owner_->hasPhoto()) {
        return pasteToCurrentPhoto() ? 1 : 0;
    }
    QString status;
    const int n = applyTransferPayloadToPaths(clipboardPayload_, targets, QStringLiteral("粘贴调整"), &status);
    transferStatusMessage_ = status;
    emit transferChanged();
    return n;
}

int WorkflowController::syncCurrentToSelectedPhotos(const QVariantMap& scopeMap) {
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
    QString status;
    const int n = applyTransferPayloadToPaths(clipboardPayload_, targets, QStringLiteral("同步调整"), &status);
    transferStatusMessage_ = status;
    emit transferChanged();
    return n;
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
}

void WorkflowController::selectAllVisible() {
    selectedCanonPaths_.clear();
    for (const QString& p : owner_->workspaceModel_.filteredPhotoPaths()) {
        selectedCanonPaths_.insert(WorkspaceFolderModel::canonicalizePath(p));
    }
    emit selectionChanged();
}

void WorkflowController::clearSelection() {
    if (selectedCanonPaths_.isEmpty()) return;
    selectedCanonPaths_.clear();
    selectionAnchorPath_.clear();
    emit selectionChanged();
}

// --- Star Rating, Pick/Reject Flag, Color Label (XMP Sidecars) ---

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

QStringList WorkflowController::resolveCullTargets(bool applyToSelection) const {
    if (applyToSelection && !selectedCanonPaths_.isEmpty()) {
        return selectedPhotoPaths();
    }
    if (owner_->hasPhoto() && !owner_->currentPath_.isEmpty()) {
        return {owner_->currentPath_};
    }
    return {};
}

bool WorkflowController::setRating(int rating, bool applyToSelection) {
    const QStringList targets = resolveCullTargets(applyToSelection);
    if (targets.isEmpty()) return false;
    const int clamped = std::clamp(rating, 0, 5);
    bool anyOk = false;
    for (const QString& p : targets) {
        PhotoCullMetadata meta = owner_->workspaceModel_.photoCullMetadata(p);
        meta.rating = clamped;
        if (XmpSidecarMetadata::writeSidecar(p, meta)) {
            const bool hasSidecar = !XmpSidecarMetadata::findExistingSidecar(p).isEmpty();
            (void)owner_->workspaceModel_.updatePhotoCullMetadata(p, meta, hasSidecar);
            anyOk = true;
        }
    }
    if (anyOk) {
        onFolderChanged();
        emit owner_->folderChanged();
        emit cullChanged();
    }
    return anyOk;
}

bool WorkflowController::togglePickFlag(bool applyToSelection) {
    const QStringList targets = resolveCullTargets(applyToSelection);
    if (targets.isEmpty()) return false;
    const int nextFlag = (owner_->workspaceModel_.photoCullMetadata(targets.first()).pickFlag == 1) ? 0 : 1;
    bool anyOk = false;
    for (const QString& p : targets) {
        PhotoCullMetadata meta = owner_->workspaceModel_.photoCullMetadata(p);
        meta.pickFlag = nextFlag;
        if (XmpSidecarMetadata::writeSidecar(p, meta)) {
            const bool hasSidecar = !XmpSidecarMetadata::findExistingSidecar(p).isEmpty();
            (void)owner_->workspaceModel_.updatePhotoCullMetadata(p, meta, hasSidecar);
            anyOk = true;
        }
    }
    if (anyOk) {
        onFolderChanged();
        emit owner_->folderChanged();
        emit cullChanged();
    }
    return anyOk;
}

bool WorkflowController::toggleRejectFlag(bool applyToSelection) {
    const QStringList targets = resolveCullTargets(applyToSelection);
    if (targets.isEmpty()) return false;
    const int nextFlag = (owner_->workspaceModel_.photoCullMetadata(targets.first()).pickFlag == -1) ? 0 : -1;
    bool anyOk = false;
    for (const QString& p : targets) {
        PhotoCullMetadata meta = owner_->workspaceModel_.photoCullMetadata(p);
        meta.pickFlag = nextFlag;
        if (XmpSidecarMetadata::writeSidecar(p, meta)) {
            const bool hasSidecar = !XmpSidecarMetadata::findExistingSidecar(p).isEmpty();
            (void)owner_->workspaceModel_.updatePhotoCullMetadata(p, meta, hasSidecar);
            anyOk = true;
        }
    }
    if (anyOk) {
        onFolderChanged();
        emit owner_->folderChanged();
        emit cullChanged();
    }
    return anyOk;
}

bool WorkflowController::clearPickFlag(bool applyToSelection) {
    const QStringList targets = resolveCullTargets(applyToSelection);
    if (targets.isEmpty()) return false;
    bool anyOk = false;
    for (const QString& p : targets) {
        PhotoCullMetadata meta = owner_->workspaceModel_.photoCullMetadata(p);
        meta.pickFlag = 0;
        if (XmpSidecarMetadata::writeSidecar(p, meta)) {
            const bool hasSidecar = !XmpSidecarMetadata::findExistingSidecar(p).isEmpty();
            (void)owner_->workspaceModel_.updatePhotoCullMetadata(p, meta, hasSidecar);
            anyOk = true;
        }
    }
    if (anyOk) {
        onFolderChanged();
        emit owner_->folderChanged();
        emit cullChanged();
    }
    return anyOk;
}

bool WorkflowController::toggleColorLabel(const QString& color, bool applyToSelection) {
    const QStringList targets = resolveCullTargets(applyToSelection);
    if (targets.isEmpty()) return false;
    const QString norm = XmpSidecarMetadata::normalizeColorLabel(color);
    const QString nextColor = (owner_->workspaceModel_.photoCullMetadata(targets.first()).colorLabel == norm) ? QString() : norm;
    bool anyOk = false;
    for (const QString& p : targets) {
        PhotoCullMetadata meta = owner_->workspaceModel_.photoCullMetadata(p);
        meta.colorLabel = nextColor;
        if (XmpSidecarMetadata::writeSidecar(p, meta)) {
            const bool hasSidecar = !XmpSidecarMetadata::findExistingSidecar(p).isEmpty();
            (void)owner_->workspaceModel_.updatePhotoCullMetadata(p, meta, hasSidecar);
            anyOk = true;
        }
    }
    if (anyOk) {
        onFolderChanged();
        emit owner_->folderChanged();
        emit cullChanged();
    }
    return anyOk;
}

}  // namespace rawlab
