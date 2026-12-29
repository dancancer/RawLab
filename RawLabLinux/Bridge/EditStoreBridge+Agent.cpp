#include "EditStoreBridge.h"
#include "sony2fuji_c.h"

#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <limits.h>
#include <sys/stat.h>

namespace rawlab {

namespace {

QString resolveCanonicalPhotoPath(const QString& rawPath) {
    const QByteArray utf8 = rawPath.toUtf8();
    char resolved[PATH_MAX];
    if (::realpath(utf8.constData(), resolved) == nullptr) {
        return {};
    }
    struct stat st {};
    if (::stat(resolved, &st) != 0 || !S_ISREG(st.st_mode)) {
        return {};
    }
    return QString::fromUtf8(resolved);
}

QString storeErrorOrDefault(sony2fuji_store* store, const QString& fallback) {
    if (store != nullptr) {
        const char* msg = sony2fuji_store_last_error(store);
        if (msg != nullptr && *msg != '\0') {
            return QString::fromUtf8(msg);
        }
    }
    return fallback;
}

QJsonObject sanitizeSnapshotStatePayload(const QJsonObject& rawState) {
    QJsonObject state = rawState;
    QJsonObject settings = state.value(QStringLiteral("settings")).toObject();
    settings.remove(QStringLiteral("hdr"));
    if (!settings.contains(QStringLiteral("schemaVersion"))) {
        settings.insert(QStringLiteral("schemaVersion"), 25);
    }
    state.insert(QStringLiteral("settings"), settings);
    if (!state.contains(QStringLiteral("filmID")) || !state.value(QStringLiteral("filmID")).isString()) {
        state.insert(QStringLiteral("filmID"), QString());
    }
    return state;
}

}  // namespace

bool EditStoreBridge::savePhotoEditWithProvenance(
    const QString& photoPath,
    const DarkroomState& state,
    bool isRaster,
    const EditProvenanceRecord& provenance,
    QString* errorOut,
    EditWriteStamp* outStamp,
    const CaptureSharpeningSettings& /*baselineCs*/,
    const WaveletDenoiseState& /*baselineWavelet*/
) {
    if (outStamp != nullptr) {
        *outStamp = EditWriteStamp{};
    }
    (void)drainPendingSaves(5000);
    (void)bumpPhotoSaveEpoch(photoPath);

    std::lock_guard<std::mutex> ioLock(ioMutex_);
    if (!ensureNativeMigrated(errorOut)) {
        return false;
    }

    QString canonicalPath;
    QJsonObject mergedRecord;
    if (!buildMergedRecordJson(photoPath, state, isRaster, canonicalPath, mergedRecord)) {
        if (errorOut) *errorOut = QStringLiteral("Photo path does not resolve to an existing file");
        return false;
    }

    mergedRecord.remove(QStringLiteral("source_kind"));
    mergedRecord.remove(QStringLiteral("source_note"));
    mergedRecord.remove(QStringLiteral("source_timestamp_ms"));

    const qint64 tsMs = provenance.sourceTimestampMs > 0
        ? provenance.sourceTimestampMs
        : QDateTime::currentMSecsSinceEpoch();
    QJsonObject provObj;
    provObj.insert(
        QStringLiteral("source_kind"),
        provenance.sourceKind.isEmpty() ? QStringLiteral("agent_mcp") : provenance.sourceKind
    );
    provObj.insert(QStringLiteral("source_note"), provenance.sourceNote);
    provObj.insert(QStringLiteral("source_timestamp_ms"), tsMs);
    mergedRecord.insert(QStringLiteral("provenance"), provObj);

    sony2fuji_store* store = nullptr;
    const QByteArray dirUtf8 = dataDir_.toUtf8();
    if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) != SONY2FUJI_STATUS_OK ||
        store == nullptr) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open edit store for provenance save");
        return false;
    }

    const QByteArray keyUtf8 = canonicalPath.toUtf8();
    const QByteArray payload = QJsonDocument(mergedRecord).toJson(QJsonDocument::Compact);
    const sony2fuji_status opSt = sony2fuji_edits_upsert(store, keyUtf8.constData(), payload.constData());
    if (opSt != SONY2FUJI_STATUS_OK && errorOut != nullptr) {
        *errorOut = storeErrorOrDefault(store, QStringLiteral("Native edit store provenance upsert failed"));
    }
    sony2fuji_store_close(store);
    if (opSt != SONY2FUJI_STATUS_OK) {
        return false;
    }

    const uint64_t postSeq = readNotifyFileSequence(QDir(dataDir_).filePath(QStringLiteral("Edits/.edits.notify")));
    const bool mergedOk = mergeRecordIntoDiskJson(canonicalPath, &mergedRecord, errorOut);
    if (mergedOk && outStamp != nullptr) {
        outStamp->editsNotifySeq = postSeq;
        outStamp->editsJsonSha256 = lastWrittenJsonSha256_;
        outStamp->valid = true;
    }
    return mergedOk;
}

bool EditStoreBridge::ensurePreAgentBaselineSnapshot(
    const QString& photoPath,
    const DarkroomState& preEditState,
    bool isRaster,
    const QString& baseName,
    EditSnapshotSummary& outSnapshot,
    QString* errorOut
) {
    outSnapshot = EditSnapshotSummary{};
    (void)drainPendingSaves(5000);

    std::lock_guard<std::mutex> ioLock(ioMutex_);
    if (!ensureNativeMigrated(errorOut)) {
        return false;
    }

    QString canonicalPath;
    QJsonObject currentRecord;
    if (!buildMergedRecordJson(photoPath, preEditState, isRaster, canonicalPath, currentRecord)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to inspect photo identity for baseline snapshot");
        return false;
    }

    sony2fuji_store* store = nullptr;
    const QByteArray dirUtf8 = dataDir_.toUtf8();
    if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) != SONY2FUJI_STATUS_OK ||
        store == nullptr) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open edit store for baseline snapshot");
        return false;
    }

    const QByteArray keyUtf8 = canonicalPath.toUtf8();
    QSet<QString> existingNames;
    sony2fuji_blob listBlob{};
    if (sony2fuji_edits_snapshots_list(store, keyUtf8.constData(), "sdr", &listBlob) == SONY2FUJI_STATUS_OK &&
        listBlob.data != nullptr && listBlob.size_bytes > 0u) {
        const QJsonDocument listDoc = QJsonDocument::fromJson(
            QByteArray(static_cast<const char*>(listBlob.data), static_cast<qsizetype>(listBlob.size_bytes))
        );
        const QJsonArray snaps = listDoc.object().value(QStringLiteral("snapshots")).toArray();
        for (const QJsonValue& item : snaps) {
            const QString n = item.toObject().value(QStringLiteral("name")).toString();
            if (!n.isEmpty()) existingNames.insert(n);
        }
    }
    sony2fuji_release_blob(&listBlob);

    const QString cleanBase = baseName.trimmed().isEmpty() ? QStringLiteral("Before agent edit") : baseName.trimmed();
    QString chosenName = cleanBase;
    int suffix = 2;
    while (existingNames.contains(chosenName)) {
        chosenName = QStringLiteral("%1 (%2)").arg(cleanBase).arg(suffix++);
    }

    const QJsonObject payloadObj = sanitizeSnapshotStatePayload(currentRecord.value(QStringLiteral("state")).toObject());
    QJsonObject createReq;
    createReq.insert(QStringLiteral("photo_key"), canonicalPath);
    createReq.insert(QStringLiteral("rendition"), QStringLiteral("sdr"));
    createReq.insert(QStringLiteral("name"), chosenName);
    createReq.insert(QStringLiteral("schema_version"), 25);
    createReq.insert(QStringLiteral("payload"), payloadObj);
    createReq.insert(QStringLiteral("created_at_ms"), QDateTime::currentMSecsSinceEpoch());

    sony2fuji_blob createBlob{};
    const QByteArray reqUtf8 = QJsonDocument(createReq).toJson(QJsonDocument::Compact);
    const sony2fuji_status createSt = sony2fuji_edits_snapshots_create(store, reqUtf8.constData(), &createBlob);
    if (createSt != SONY2FUJI_STATUS_OK || createBlob.data == nullptr || createBlob.size_bytes == 0u) {
        if (errorOut) *errorOut = storeErrorOrDefault(store, QStringLiteral("Failed to create pre-agent baseline snapshot"));
        sony2fuji_release_blob(&createBlob);
        sony2fuji_store_close(store);
        return false;
    }

    const QJsonDocument createdDoc = QJsonDocument::fromJson(
        QByteArray(static_cast<const char*>(createBlob.data), static_cast<qsizetype>(createBlob.size_bytes))
    );
    sony2fuji_release_blob(&createBlob);
    sony2fuji_store_close(store);

    const QJsonObject createdObj = createdDoc.object();
    outSnapshot.snapshotId = createdObj.value(QStringLiteral("snapshot_id")).toString();
    outSnapshot.photoKey = createdObj.value(QStringLiteral("photo_key")).toString(canonicalPath);
    outSnapshot.rendition = createdObj.value(QStringLiteral("rendition")).toString(QStringLiteral("sdr"));
    outSnapshot.name = createdObj.value(QStringLiteral("name")).toString(chosenName);
    outSnapshot.createdAtMs = createdObj.value(QStringLiteral("created_at")).toVariant().toLongLong();
    outSnapshot.payload = createdObj.value(QStringLiteral("payload")).toObject();
    if (outSnapshot.snapshotId.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Baseline snapshot response missing snapshot_id");
        return false;
    }
    return true;
}

bool EditStoreBridge::loadSnapshotState(
    const QString& photoPath,
    const QString& snapshotId,
    const CatalogRepository& catalog,
    DarkroomState& outState,
    QString* errorOut
) {
    outState = DarkroomState{};
    if (snapshotId.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Snapshot id is empty");
        return false;
    }
    std::lock_guard<std::mutex> ioLock(ioMutex_);
    if (!ensureNativeMigrated(errorOut)) {
        return false;
    }

    sony2fuji_store* store = nullptr;
    const QByteArray dirUtf8 = dataDir_.toUtf8();
    if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) != SONY2FUJI_STATUS_OK ||
        store == nullptr) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open edit store for snapshot lookup");
        return false;
    }

    int32_t found = 0;
    sony2fuji_blob blob{};
    const QByteArray sidUtf8 = snapshotId.trimmed().toUtf8();
    const sony2fuji_status st = sony2fuji_edits_snapshots_get(store, sidUtf8.constData(), &found, &blob);
    if (st != SONY2FUJI_STATUS_OK || found == 0 || blob.data == nullptr || blob.size_bytes == 0u) {
        if (errorOut) *errorOut = storeErrorOrDefault(store, QStringLiteral("Baseline snapshot not found"));
        sony2fuji_release_blob(&blob);
        sony2fuji_store_close(store);
        return false;
    }

    const QJsonDocument snapDoc = QJsonDocument::fromJson(
        QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
    );
    sony2fuji_release_blob(&blob);
    sony2fuji_store_close(store);

    const QJsonObject snapObj = snapDoc.object();
    const QString canonicalPath = resolveCanonicalPhotoPath(photoPath);
    const QString snapKey = snapObj.value(QStringLiteral("photo_key")).toString();
    if (!canonicalPath.isEmpty() && !snapKey.isEmpty() && snapKey != canonicalPath) {
        if (errorOut) *errorOut = QStringLiteral("Snapshot belongs to a different photo");
        return false;
    }

    QJsonObject payload = snapObj.value(QStringLiteral("payload")).toObject();
    if (payload.isEmpty() && snapObj.value(QStringLiteral("payload_json")).isString()) {
        payload = QJsonDocument::fromJson(snapObj.value(QStringLiteral("payload_json")).toString().toUtf8()).object();
    }
    if (payload.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Snapshot payload is empty");
        return false;
    }

    QJsonObject syntheticRecord;
    syntheticRecord.insert(QStringLiteral("state"), payload);
    parseRecordJsonIntoState(syntheticRecord, catalog, outState);
    return true;
}

bool EditStoreBridge::readPhotoProvenance(
    const QString& photoPath,
    EditProvenanceRecord& outProvenance,
    QString* errorOut
) {
    outProvenance = EditProvenanceRecord{};
    const QString canonicalPath = resolveCanonicalPhotoPath(photoPath);
    if (canonicalPath.isEmpty()) {
        return false;
    }
    std::lock_guard<std::mutex> ioLock(ioMutex_);
    if (!ensureNativeMigrated(errorOut)) {
        return false;
    }

    sony2fuji_store* store = nullptr;
    const QByteArray dirUtf8 = dataDir_.toUtf8();
    if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) != SONY2FUJI_STATUS_OK ||
        store == nullptr) {
        return false;
    }

    int32_t found = 0;
    sony2fuji_blob blob{};
    const QByteArray keyUtf8 = canonicalPath.toUtf8();
    const sony2fuji_status st = sony2fuji_edits_get(store, keyUtf8.constData(), 0, &found, &blob);
    bool ok = false;
    if (st == SONY2FUJI_STATUS_OK && found != 0 && blob.data != nullptr && blob.size_bytes > 0u) {
        const QJsonDocument doc = QJsonDocument::fromJson(
            QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
        );
        const QJsonObject obj = doc.object();
        const QJsonObject prov = obj.value(QStringLiteral("provenance")).toObject();
        outProvenance.sourceKind = prov.value(QStringLiteral("source_kind")).toString(
            obj.value(QStringLiteral("source_kind")).toString()
        );
        outProvenance.sourceNote = prov.value(QStringLiteral("source_note")).toString(
            obj.value(QStringLiteral("source_note")).toString()
        );
        outProvenance.sourceTimestampMs = prov.contains(QStringLiteral("source_timestamp_ms"))
            ? prov.value(QStringLiteral("source_timestamp_ms")).toVariant().toLongLong()
            : obj.value(QStringLiteral("source_timestamp_ms")).toVariant().toLongLong();
        ok = !outProvenance.sourceKind.isEmpty();
    }
    sony2fuji_release_blob(&blob);
    sony2fuji_store_close(store);
    return ok;
}

}  // namespace rawlab
