#include "EditStoreBridge.h"
#include "LocalizedText.h"
#include "../Workspace/PhotoFileIdentity.h"
#include "../Workspace/PhotoMarkStore.h"
#include "sony2fuji_c.h"
#include "sony2fuji_photo_identity.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include <cstdlib>

namespace rawlab {

namespace edit_store_detail {
bool hasOrthogonalSettings(const QJsonObject& settings);
void parseRecordIntoDarkroomState(
    const QJsonObject& record,
    const CatalogRepository& catalog,
    DarkroomState& outState
);
QJsonObject buildMergedMacRecord(
    const PosixFileIdentity& identity,
    const DarkroomState& state,
    bool isRaster
);
}  // namespace edit_store_detail

namespace {

PhotoIdentityResolutionKind parseResolutionKind(const QString& text) {
    if (text == QStringLiteral("exact")) return PhotoIdentityResolutionKind::Exact;
    if (text == QStringLiteral("relinked")) return PhotoIdentityResolutionKind::Relinked;
    if (text == QStringLiteral("copied")) return PhotoIdentityResolutionKind::Copied;
    if (text == QStringLiteral("needs_decision")) return PhotoIdentityResolutionKind::NeedsDecision;
    return PhotoIdentityResolutionKind::None;
}

bool parseResolveResponseObject(
    const sony2fuji_blob& blob,
    const QString& dataDir,
    const PosixFileIdentity& currentId,
    PhotoIdentityResolutionInfo& outInfo,
    QJsonObject& outRecord,
    bool& outNativeTombstone,
    bool& outNativeUnusable
) {
    outInfo = PhotoIdentityResolutionInfo{};
    outRecord = {};
    outNativeTombstone = false;
    outNativeUnusable = false;
    if (blob.data == nullptr || blob.size_bytes == 0u) {
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(
        QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
    );
    if (!doc.isObject()) {
        return false;
    }
    const QJsonObject obj = doc.object();
    outInfo.resolution = parseResolutionKind(obj.value(QStringLiteral("resolution")).toString());
    outInfo.found = obj.value(QStringLiteral("found")).toBool(false);
    outInfo.matchedFromKey = obj.value(QStringLiteral("matched_from_key")).toString();
    outInfo.copiedSnapshotCount = obj.value(QStringLiteral("copied_snapshot_count")).toInt(0);
    outInfo.currentFingerprint = obj.value(QStringLiteral("current_fingerprint")).toString();

    if (!outInfo.matchedFromKey.isEmpty()) {
        PhotoMarkStore markStore;
        markStore.setDataDir(dataDir);
        outInfo.marksCopied = markStore.copyMarksIfMissing(outInfo.matchedFromKey, currentId.path);
    } else if (outInfo.resolution == PhotoIdentityResolutionKind::Relinked) {
        PhotoMarkStore markStore;
        markStore.setDataDir(dataDir);
        outInfo.marksCopied = markStore.refreshMarkIdentityIfPresent(currentId.path);
    }

    if (outInfo.found && obj.value(QStringLiteral("record")).isObject()) {
        const QJsonObject rec = obj.value(QStringLiteral("record")).toObject();
        if (rec.value(QStringLiteral("deleted_tombstone")).toBool(false)) {
            outNativeTombstone = true;
            outInfo.found = false;
        } else if (rec.value(QStringLiteral("is_unusable")).toBool(false)) {
            outNativeUnusable = true;
            outInfo.found = false;
        } else {
            outRecord = rec;
        }
    } else {
        outInfo.found = false;
    }
    return true;
}

bool callResolveDecisionOnStore(
    const std::shared_ptr<SharedEditStore>& store,
    const PosixFileIdentity& id,
    const QString& currentFingerprint,
    bool adoptPrevious,
    PhotoIdentityResolutionInfo& outInfo,
    QJsonObject& outRecord,
    bool& outNativeTombstone,
    bool& outNativeUnusable,
    QString* errorOut
) {
    const QByteArray keyUtf8 = id.path.toUtf8();
    const QByteArray idJsonUtf8 = QJsonDocument(identityToJson(id)).toJson(QJsonDocument::Compact);
    const QByteArray fpUtf8 = currentFingerprint.toUtf8();
    const std::optional<uint64_t> seqBefore = store->editsNotifySequence();

    sony2fuji_blob blob{};
    const sony2fuji_status st = sony2fuji_edits_resolve_decision(
        store->rawHandle(),
        keyUtf8.constData(),
        idJsonUtf8.constData(),
        fpUtf8.isEmpty() ? nullptr : fpUtf8.constData(),
        adoptPrevious ? 1 : 0,
        &blob
    );
    const std::optional<uint64_t> seqAfter = store->editsNotifySequence();
    if (seqAfter.has_value() && (!seqBefore.has_value() || *seqAfter > *seqBefore)) {
        store->notifySelfWrite(seqBefore.value_or(0u), *seqAfter, false);
    }
    if (st != SONY2FUJI_STATUS_OK) {
        if (errorOut != nullptr) {
            *errorOut = store->lastErrorOr(QStringLiteral("Failed to apply photo identity decision"));
        }
        sony2fuji_release_blob(&blob);
        return false;
    }
    const bool parsed = parseResolveResponseObject(
        blob, store->dataDir(), id, outInfo, outRecord, outNativeTombstone, outNativeUnusable
    );
    sony2fuji_release_blob(&blob);
    return parsed;
}

// 唯一按内容认照片入口：loadPhotoEdit 与后台预检共用。
bool resolveNativeRecord(
    const std::shared_ptr<SharedEditStore>& store,
    const PosixFileIdentity& id,
    bool allowCloudDownload,
    PhotoIdentityResolutionInfo& outInfo,
    QJsonObject& outRecord,
    bool& outNativeTombstone,
    bool& outNativeUnusable,
    QString* errorOut
) {
    const QByteArray keyUtf8 = id.path.toUtf8();
    const QByteArray idJsonUtf8 = QJsonDocument(identityToJson(id)).toJson(QJsonDocument::Compact);
    const std::optional<uint64_t> seqBefore = store->editsNotifySequence();

    sony2fuji_blob blob{};
    const sony2fuji_status st = sony2fuji_edits_resolve(
        store->rawHandle(),
        keyUtf8.constData(),
        idJsonUtf8.constData(),
        allowCloudDownload ? 1 : 0,
        &blob
    );
    const std::optional<uint64_t> seqAfter = store->editsNotifySequence();
    if (st != SONY2FUJI_STATUS_OK) {
        if (errorOut != nullptr) {
            *errorOut = store->lastErrorOr(QStringLiteral("Failed to resolve photo edit"));
        }
        sony2fuji_release_blob(&blob);
        return false;
    }

    const bool parsed = parseResolveResponseObject(
        blob, store->dataDir(), id, outInfo, outRecord, outNativeTombstone, outNativeUnusable
    );
    sony2fuji_release_blob(&blob);
    if (!parsed) {
        return false;
    }

    // 只有 resolve 真的写了库（接回、复制或带 matched_from_key 接回快照）才登记为本进程自写，
    // 避免 exact/none 期间夹进来的外部程序写入被误当成自己写的。
    const bool resolveWroteStore =
        outInfo.resolution == PhotoIdentityResolutionKind::Relinked ||
        outInfo.resolution == PhotoIdentityResolutionKind::Copied ||
        !outInfo.matchedFromKey.isEmpty();
    if (resolveWroteStore && seqAfter.has_value() && (!seqBefore.has_value() || *seqAfter > *seqBefore)) {
        // resolve 写库不触发每日备份和后台补算，只通知外部监听忽略自己的序号推进。
        store->notifySelfWrite(seqBefore.value_or(0u), *seqAfter, false);
    }

    // 本会话内已勾选“其余照片也这样处理”时，自动执行决断（打开、缩略图、导出、同步一致）。
    if (outInfo.needsDecision()) {
        if (const std::optional<bool> remembered = SharedEditStore::sessionContentChangedDecision(store->dataDir());
            remembered.has_value()) {
            const QString fp = outInfo.currentFingerprint;
            return callResolveDecisionOnStore(
                store, id, fp, *remembered, outInfo, outRecord, outNativeTombstone, outNativeUnusable, errorOut
            );
        }
    }
    return true;
}

}  // namespace

EditStoreBridge::EditStoreBridge() : dataDir_(defaultXdgDataDir()) {}

EditStoreBridge::~EditStoreBridge() {
    {
        std::lock_guard<std::mutex> lock(saveQueueMutex_);
        saveThreadShuttingDown_ = true;
    }
    saveQueueCv_.notify_all();
    if (saveThread_.joinable()) {
        saveThread_.join();
    }
    releaseSharedStore();
}

QString EditStoreBridge::defaultXdgDataDir() {
    if (const char* envDir = std::getenv("RAWLAB_DATA_DIR"); envDir != nullptr && *envDir != '\0') {
        return QDir::cleanPath(QString::fromUtf8(envDir));
    }
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg != nullptr && *xdg != '\0') {
        return QDir::cleanPath(QDir(QString::fromUtf8(xdg)).filePath(QStringLiteral("RawLab")));
    }
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (!base.isEmpty()) {
        return QDir::cleanPath(QDir(base).filePath(QStringLiteral("RawLab")));
    }
    return QDir::cleanPath(QDir::home().filePath(QStringLiteral(".local/share/RawLab")));
}

QString EditStoreBridge::dataDir() const {
    std::lock_guard<std::mutex> lock(ioMutex_);
    return dataDir_;
}

void EditStoreBridge::setDataDir(const QString& dirPath) {
    (void)drainPendingSaves(5000);
    std::shared_ptr<SharedEditStore> oldStore;
    {
        std::lock_guard<std::mutex> ioLock(ioMutex_);
        const QString cleaned = SharedEditStore::normalizeDataDir(dirPath);
        if (cleaned != dataDir_) {
            oldStore = std::move(sharedStore_);
            dataDir_ = cleaned;
        }
    }
    oldStore.reset();
}

std::shared_ptr<SharedEditStore> EditStoreBridge::sharedStore(QString* errorOut) {
    QString dirCopy;
    {
        std::lock_guard<std::mutex> ioLock(ioMutex_);
        if (sharedStore_ && sharedStore_->isOpen() && sharedStore_->dataDir() == dataDir_) {
            return sharedStore_;
        }
        dirCopy = dataDir_;
    }
    std::shared_ptr<SharedEditStore> acquired = SharedEditStore::acquire(dirCopy, errorOut);
    if (!acquired) {
        return {};
    }
    {
        std::lock_guard<std::mutex> ioLock(ioMutex_);
        if (dataDir_ == dirCopy) {
            sharedStore_ = acquired;
        }
    }
    return acquired;
}

void EditStoreBridge::releaseSharedStore() {
    std::shared_ptr<SharedEditStore> oldStore;
    {
        std::lock_guard<std::mutex> ioLock(ioMutex_);
        oldStore = std::move(sharedStore_);
    }
    oldStore.reset();
}

std::optional<bool> EditStoreBridge::sessionContentChangedDecision() const {
    return SharedEditStore::sessionContentChangedDecision(dataDir());
}

void EditStoreBridge::setSessionContentChangedDecision(std::optional<bool> adoptPrevious) {
    SharedEditStore::setSessionContentChangedDecision(dataDir(), adoptPrevious);
}

QString EditStoreBridge::editsJsonPathFor(const QString& dataDir) {
    return QDir(dataDir).filePath(QStringLiteral("Edits/edits.json"));
}

bool EditStoreBridge::readRecordFromDiskJson(
    const QString& dataDir,
    const QString& canonicalPath,
    QJsonObject& outRecord,
    bool& outFound,
    QString* errorOut
) {
    outFound = false;
    const QString jsonPath = editsJsonPathFor(dataDir);
    if (!QFileInfo::exists(jsonPath)) {
        return true;
    }
    QFile f(jsonPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to read edits.json");
        return false;
    }
    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        return true;
    }
    const QJsonObject records = doc.object().value(QStringLiteral("records")).toObject();
    if (records.contains(canonicalPath) && records.value(canonicalPath).isObject()) {
        outRecord = records.value(canonicalPath).toObject();
        outFound = true;
    }
    return true;
}

bool EditStoreBridge::resolvePhotoIdentityOnly(
    const QString& photoPath,
    bool allowCloudDownload,
    PhotoIdentityResolutionInfo& outResolution,
    QString* errorOut
) {
    outResolution = PhotoIdentityResolutionInfo{};
    const PosixFileIdentity id = readPosixFileIdentity(photoPath);
    if (!id.valid) {
        return false;
    }
    const std::shared_ptr<SharedEditStore> store = sharedStore(errorOut);
    if (!store || !store->isOpen()) {
        return false;
    }
    QJsonObject nativeRecord;
    bool nativeTombstone = false;
    bool nativeUnusable = false;
    return resolveNativeRecord(
        store, id, allowCloudDownload, outResolution, nativeRecord, nativeTombstone, nativeUnusable, errorOut
    );
}

bool EditStoreBridge::applyContentChangedDecision(
    const QString& photoPath,
    const QString& currentFingerprint,
    bool adoptPrevious,
    const CatalogRepository& catalog,
    DarkroomState* outState,
    PhotoIdentityResolutionInfo* outResolution,
    QString* errorOut
) {
    if (outState != nullptr) {
        *outState = DarkroomState{};
    }
    if (outResolution != nullptr) {
        *outResolution = PhotoIdentityResolutionInfo{};
    }
    const PosixFileIdentity id = readPosixFileIdentity(photoPath);
    if (!id.valid) {
        return false;
    }
    const std::shared_ptr<SharedEditStore> store = sharedStore(errorOut);
    if (!store || !store->isOpen()) {
        return false;
    }
    PhotoIdentityResolutionInfo info{};
    QJsonObject nativeRecord;
    bool nativeTombstone = false;
    bool nativeUnusable = false;
    if (!callResolveDecisionOnStore(
            store, id, currentFingerprint, adoptPrevious, info, nativeRecord, nativeTombstone, nativeUnusable, errorOut)) {
        return false;
    }
    if (outResolution != nullptr) {
        *outResolution = info;
    }
    if (outState != nullptr && info.found && !nativeRecord.isEmpty()) {
        edit_store_detail::parseRecordIntoDarkroomState(nativeRecord, catalog, *outState);
    }
    return true;
}

bool EditStoreBridge::loadPhotoEdit(
    const QString& photoPath,
    const CatalogRepository& catalog,
    DarkroomState& outState,
    QString* errorOut,
    bool preferNativeDb,
    bool allowCloudDownload,
    PhotoIdentityResolutionInfo* outResolution
) {
    outState = DarkroomState{};
    if (outResolution != nullptr) {
        *outResolution = PhotoIdentityResolutionInfo{};
    }
    const PosixFileIdentity id = readPosixFileIdentity(photoPath);
    if (!id.valid) {
        return false;
    }

    const QString curDataDir = dataDir();
    const std::shared_ptr<SharedEditStore> store = sharedStore(errorOut);
    if (store && store->isOpen()) {
        PhotoIdentityResolutionInfo info{};
        QJsonObject nativeRecord;
        bool nativeTombstone = false;
        bool nativeUnusable = false;
        const bool ok = resolveNativeRecord(
            store, id, allowCloudDownload, info, nativeRecord, nativeTombstone, nativeUnusable, errorOut
        );
        if (outResolution != nullptr) {
            *outResolution = info;
        }
        if (!ok || nativeTombstone || nativeUnusable || !info.found || nativeRecord.isEmpty()) {
            return false;
        }
        QJsonObject chosenRecord;
        const QJsonObject unk = nativeRecord.value(QStringLiteral("unknown_slices")).toObject();
        const QString rawSlice = unk.value(QStringLiteral("raw_bridge_slice")).toString();
        if (!rawSlice.isEmpty() && !preferNativeDb) {
            const QJsonDocument sliceDoc = QJsonDocument::fromJson(rawSlice.toUtf8());
            if (sliceDoc.isObject()) {
                chosenRecord = sliceDoc.object();
            }
        }
        if (chosenRecord.isEmpty()) {
            chosenRecord = nativeRecord;
        }
        // 核心 resolve 返回 found == true 时直接采信，不再做二次 sameFileIdentity 严等比对。
        edit_store_detail::parseRecordIntoDarkroomState(chosenRecord, catalog, outState);
        return true;
    }

    // 数据库打不开时才兜底读 edits.json，兜底路径保留原有身份比对。
    QJsonObject diskRecord;
    bool foundOnDisk = false;
    (void)readRecordFromDiskJson(curDataDir, id.path, diskRecord, foundOnDisk, errorOut);
    if (!foundOnDisk) {
        return false;
    }
    const QJsonObject storedId = diskRecord.value(QStringLiteral("identity")).toObject();
    if (!sameFileIdentity(storedId, id)) {
        return false;
    }
    edit_store_detail::parseRecordIntoDarkroomState(diskRecord, catalog, outState);
    if (outResolution != nullptr) {
        outResolution->resolution = PhotoIdentityResolutionKind::Exact;
        outResolution->found = true;
    }
    return true;
}

bool EditStoreBridge::savePhotoEdit(
    const QString& photoPath,
    const DarkroomState& state,
    bool isRaster,
    QString* errorOut,
    EditWriteStamp* outStamp,
    const CaptureSharpeningSettings& baselineCs
) {
    if (outStamp != nullptr) {
        *outStamp = EditWriteStamp{};
    }
    const PosixFileIdentity id = readPosixFileIdentity(photoPath);
    if (!id.valid) {
        if (errorOut) *errorOut = localizedText(QStringLiteral("无法识别原始照片，调整尚未保存。"));
        return false;
    }
    const std::shared_ptr<SharedEditStore> store = sharedStore(errorOut);
    if (!store || !store->isOpen()) {
        if (errorOut && errorOut->isEmpty()) *errorOut = QStringLiteral("Failed to open edit store for save");
        return false;
    }

    bool hasUnpackedUnknownSlice = false;
    for (auto it = state.preservedUnknownSlices.constBegin(); it != state.preservedUnknownSlices.constEnd(); ++it) {
        if (it.key() != QStringLiteral("raw_bridge_slice")) {
            hasUnpackedUnknownSlice = true;
            break;
        }
    }
    const bool isX3f = state.params.x3fInput || id.path.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);
    const CaptureSharpeningSettings effCs = (!isRaster && !isX3f &&
        supportsRawFrontEndV4(state.params.processingVersion))
            ? CaptureSharpeningSettings::resolveEffective(state.params.rawDetail, state.params.captureSharpening)
            : CaptureSharpeningSettings::v4LegacyDefault();
    const CaptureSharpeningSettings expectedBaseline = (!isRaster && !isX3f &&
        supportsRawFrontEndV4(state.params.processingVersion))
            ? baselineCs.normalized()
            : CaptureSharpeningSettings::v4LegacyDefault();
    const bool hasCustomProcessing =
        state.params.processingVersion != kDefaultProcessingVersion ||
        (effCs != expectedBaseline) ||
        (!isRaster && state.params.x3fMode != static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY)) ||
        (!isRaster && state.params.exposureMode != static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY));
    const bool hasPreservedRasterLens = isRaster && [&]() {
        const QJsonObject origLens = state.preservedSettings.value(QStringLiteral("lensCorrection")).isObject()
            ? state.preservedSettings.value(QStringLiteral("lensCorrection")).toObject()
            : state.preservedSettings.value(QStringLiteral("lens_correction")).toObject();
        if (origLens.isEmpty()) return false;
        return origLens.value(QStringLiteral("distortion")).toBool(false) ||
               origLens.value(QStringLiteral("tca")).toBool(false) ||
               origLens.value(QStringLiteral("vignetting")).toBool(false) ||
               origLens.contains(QStringLiteral("focalLength")) ||
               origLens.contains(QStringLiteral("cropFactor")) ||
               origLens.value(QStringLiteral("mode")).toString() == QStringLiteral("manual");
    }();
    DarkroomState neutralEvalState = state;
    neutralEvalState.params.rasterInput = isRaster;
    neutralEvalState.params.x3fInput = isX3f;
    const bool keepForOrthogonal =
        !state.preservedWrapper.isEmpty() ||
        !state.preservedState.isEmpty() ||
        hasUnpackedUnknownSlice ||
        hasPreservedRasterLens ||
        edit_store_detail::hasOrthogonalSettings(state.preservedSettings);
    const bool shouldDelete = neutralEvalState.isNeutral(expectedBaseline) && !hasCustomProcessing && !keepForOrthogonal;

    QJsonObject mergedRecord;
    if (!shouldDelete) {
        mergedRecord = edit_store_detail::buildMergedMacRecord(id, state, isRaster);
    }

    const QByteArray keyUtf8 = id.path.toUtf8();
    const QByteArray payload = QJsonDocument(mergedRecord).toJson(QJsonDocument::Compact);
    const std::optional<uint64_t> seqBefore = store->editsNotifySequence();
    sony2fuji_status opSt = SONY2FUJI_STATUS_OK;
    if (shouldDelete) {
        opSt = sony2fuji_edits_delete(store->rawHandle(), keyUtf8.constData(), 0, 1);
    } else {
        opSt = sony2fuji_edits_upsert(store->rawHandle(), keyUtf8.constData(), payload.constData());
    }
    if (opSt != SONY2FUJI_STATUS_OK) {
        if (errorOut != nullptr) {
            *errorOut = store->lastErrorOr(QStringLiteral("Native edit store write failed"));
        }
        return false;
    }

    const uint64_t postSeq = store->editsNotifySequence().value_or(
        readNotifyFileSequence(QDir(store->dataDir()).filePath(QStringLiteral("Edits/.edits.notify")))
    );
    const bool didMutate = (!seqBefore.has_value() || postSeq > *seqBefore || !shouldDelete);
    if (didMutate) {
        store->notifySelfWrite(seqBefore.value_or(0u), postSeq, true);
    }
    if (outStamp != nullptr) {
        outStamp->editsNotifySeq = postSeq;
        outStamp->valid = true;
    }
    return true;
}

bool EditStoreBridge::buildMergedRecordJson(
    const QString& photoPath, const DarkroomState& state, bool isRaster, QString& outCanonicalPath, QJsonObject& outRecord
) {
    const PosixFileIdentity id = readPosixFileIdentity(photoPath);
    if (!id.valid) return false;
    outCanonicalPath = id.path;
    outRecord = edit_store_detail::buildMergedMacRecord(id, state, isRaster);
    return true;
}

void EditStoreBridge::parseRecordJsonIntoState(const QJsonObject& record, const CatalogRepository& catalog, DarkroomState& outState) {
    edit_store_detail::parseRecordIntoDarkroomState(record, catalog, outState);
}

}  // namespace rawlab
