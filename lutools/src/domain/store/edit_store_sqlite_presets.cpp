#include "domain/store/edit_store_sqlite_internal.h"
#include "domain/store/edit_store_identity_sql.h"

#include <algorithm>
#include <set>
#include <optional>
#include <utility>

namespace sony2fuji {
namespace store {

using platform::ScopedFileLock;
using platform::StoreError;

namespace {

struct ParsedPresetUpsertReq {
    Json req;
    std::string normalizedName;
    bool overwrite = false;
    std::optional<std::string> requestedId;
};

ParsedPresetUpsertReq parsePresetUpsertRequest(const std::string& presetJson) {
    ParsedPresetUpsertReq parsed;
    parsed.req = parseStrictJsonObject(presetJson, 2, "invalid_argument");
    if (!parsed.req.contains("name") || !parsed.req.at("name").is_string()) {
        throw StoreError(2, "invalid_argument", "Preset upsert requires string 'name'");
    }
    if (!parsed.req.contains("payload") || !parsed.req.at("payload").is_object()) {
        throw StoreError(2, "invalid_argument", "Preset upsert requires object 'payload'");
    }
    parsed.normalizedName = platform::normalizePresetNameUtf8(parsed.req.at("name").get<std::string>());
    if (parsed.normalizedName.empty()) {
        throw StoreError(2, "invalid_argument", "Preset name cannot be empty");
    }
    parsed.overwrite = parsed.req.value("overwrite", false);
    if (parsed.req.contains("id") && !parsed.req.at("id").is_null()) {
        if (!parsed.req.at("id").is_string() || !isCanonicalUuidLower(parsed.req.at("id").get<std::string>())) {
            throw StoreError(2, "invalid_argument", "Preset id must be lowercase UUIDv4");
        }
        parsed.requestedId = parsed.req.at("id").get<std::string>();
    }
    return parsed;
}

struct ResolvedPresetMeta {
    std::string pid;
    std::string action;
    int64_t createdAt = 0;
    int64_t updatedAt = 0;
};

ResolvedPresetMeta resolvePresetIdAndTimestampsLocked(
    sqlite3* presetsDb,
    const ParsedPresetUpsertReq& parsed,
    const PresetCallbacks& callbacks) {
    {
        SqliteStmt st(presetsDb, "SELECT 1 FROM presets WHERE is_unusable = 1 AND name = ?1 LIMIT 1;");
        st.bindText(1, parsed.normalizedName);
        if (st.stepRow(presetsDb)) {
            throw StoreError(2, "invalid_argument",
                "Preset name conflicts with an unreadable future entry: " + parsed.normalizedName);
        }
    }

    std::optional<std::string> existingId;
    int64_t existingCreatedAt = 0;
    int64_t existingUpdatedAt = 0;
    {
        SqliteStmt st(presetsDb,
            "SELECT id, created_at, updated_at FROM presets WHERE is_unusable = 0 AND name = ?1 LIMIT 1;");
        st.bindText(1, parsed.normalizedName);
        if (st.stepRow(presetsDb)) {
            existingId = st.colText(0);
            existingCreatedAt = st.colInt64(1);
            existingUpdatedAt = st.colInt64(2);
        }
    }

    const int64_t nowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
    ResolvedPresetMeta meta;
    meta.createdAt = nowMs;
    meta.updatedAt = nowMs;

    if (existingId.has_value()) {
        if (!parsed.overwrite) {
            throw StoreError(2, "invalid_argument",
                "Preset '" + parsed.normalizedName + "' already exists; pass overwrite=true to update");
        }
        meta.pid = *existingId;
        meta.createdAt = existingCreatedAt;
        meta.updatedAt = std::max<int64_t>(nowMs, existingUpdatedAt + 1);
        meta.action = "updated";
        return meta;
    }

    auto isIdForbidden = [&](const std::string& cand) -> bool {
        {
            SqliteStmt rSt(presetsDb, "SELECT 1 FROM retired_preset_ids WHERE id = ?1 LIMIT 1;");
            rSt.bindText(1, cand);
            if (rSt.stepRow(presetsDb)) return true;
        }
        {
            SqliteStmt pSt(presetsDb, "SELECT 1 FROM presets WHERE id = ?1 LIMIT 1;");
            pSt.bindText(1, cand);
            if (pSt.stepRow(presetsDb)) return true;
        }
        return false;
    };
    if (parsed.requestedId.has_value()) {
        if (isIdForbidden(*parsed.requestedId)) {
            throw StoreError(2, "invalid_argument", "Preset id is retired or already in use");
        }
        meta.pid = *parsed.requestedId;
    } else {
        meta.pid = allocateUniqueStoreUuid(callbacks, isIdForbidden, "Failed to allocate unique preset UUID");
    }
    if (parsed.req.contains("created_at")) {
        if (!isStrictIntJson(parsed.req.at("created_at"), meta.createdAt) || meta.createdAt < 0) {
            throw StoreError(2, "invalid_argument", "created_at must be a non-negative integer");
        }
    }
    if (parsed.req.contains("updated_at")) {
        if (!isStrictIntJson(parsed.req.at("updated_at"), meta.updatedAt) || meta.updatedAt < meta.createdAt) {
            throw StoreError(2, "invalid_argument", "updated_at must be >= created_at");
        }
    }
    meta.action = "created";
    return meta;
}

}

std::string EditStoreSqlite::upsertPresetJson(const std::string& presetJson, const PresetCallbacks& callbacks) {
    const ParsedPresetUpsertReq parsed = parsePresetUpsertRequest(presetJson);

    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    uint64_t seq = 0;
    std::string outJson;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        const ResolvedPresetMeta meta = resolvePresetIdAndTimestampsLocked(presetsDb_, parsed, callbacks);

        Json fullEntry = {
            {"id", meta.pid},
            {"name", parsed.normalizedName},
            {"created_at", meta.createdAt},
            {"updated_at", meta.updatedAt},
            {"payload", parsed.req.at("payload")},
        };
        normalizeNegativeZeroJson(fullEntry);
        if (!isCanonicalPresetEntry(fullEntry)) {
            throw StoreError(2, "invalid_argument", "Preset payload failed canonical validation");
        }

        {
            SqliteTx tx(presetsDb_);
            SqliteStmt st(presetsDb_,
                "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
                "VALUES(?1, ?2, ?3, ?4, ?5, 0, NULL) "
                "ON CONFLICT(id) DO UPDATE SET "
                "name=excluded.name, created_at=excluded.created_at, updated_at=excluded.updated_at, "
                "payload_json=excluded.payload_json, is_unusable=0, raw_unusable_json=NULL;");
            st.bindText(1, meta.pid);
            st.bindText(2, parsed.normalizedName);
            st.bindInt64(3, meta.createdAt);
            st.bindInt64(4, meta.updatedAt);
            st.bindText(5, dumpCompactJson(fullEntry.at("payload")));
            st.stepDone(presetsDb_);
            seq = bumpNotifySeqInTxLocked(presetsDb_);
            tx.commit();
        }

        outJson = dumpCompactJson(Json{
            {"action", meta.action},
            {"id", meta.pid},
            {"name", parsed.normalizedName},
            {"created_at", meta.createdAt},
            {"updated_at", meta.updatedAt},
        });
    });
    writeNotifyFileLocked(presetsNotifyPath_, seq);
    return outJson;
}

bool EditStoreSqlite::getPresetJson(const std::string& idOrName, bool byName, std::string& outPresetJson) {
    if (idOrName.empty()) {
        throw StoreError(2, "invalid_argument", "Preset lookup key cannot be empty");
    }
    const std::string key = byName ? platform::normalizePresetNameUtf8(idOrName) : idOrName;
    if (!byName) {
        requireValidUtf8(key, "id");
    }

    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    bool found = false;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        SqliteStmt st(presetsDb_,
            byName
                ? "SELECT id, name, created_at, updated_at, payload_json FROM presets WHERE is_unusable = 0 AND name = ?1 LIMIT 1;"
                : "SELECT id, name, created_at, updated_at, payload_json FROM presets WHERE is_unusable = 0 AND id = ?1 LIMIT 1;");
        st.bindText(1, key);
        if (!st.stepRow(presetsDb_)) {
            found = false;
            return;
        }

        Json entry = {
            {"id", st.colText(0)},
            {"name", st.colText(1)},
            {"created_at", st.colInt64(2)},
            {"updated_at", st.colInt64(3)},
            {"payload", Json::parse(st.colText(4))},
        };
        outPresetJson = dumpCompactJson(entry);
        found = true;
    });
    return found;
}

std::string EditStoreSqlite::listPresetsJson() {
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    std::string out;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        Json presets = Json::array();
        Json unusable = Json::array();
        Json retired = Json::array();

        {
            SqliteStmt st(presetsDb_,
                "SELECT id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json "
                "FROM presets ORDER BY rowid ASC;");
            while (st.stepRow(presetsDb_)) {
                if (st.colInt(5) != 0) {
                    unusable.push_back(st.colText(6));
                } else {
                    presets.push_back({
                        {"id", st.colText(0)},
                        {"name", st.colText(1)},
                        {"created_at", st.colInt64(2)},
                        {"updated_at", st.colInt64(3)},
                        {"payload", Json::parse(st.colText(4))},
                    });
                }
            }
        }
        {
            SqliteStmt st(presetsDb_, "SELECT id FROM retired_preset_ids ORDER BY id ASC;");
            while (st.stepRow(presetsDb_)) retired.push_back(st.colText(0));
        }

        out = dumpCompactJson(Json{
            {"registry_version", 1},
            {"presets", std::move(presets)},
            {"unusable_raw", std::move(unusable)},
            {"retired_ids", std::move(retired)},
        });
    });
    return out;
}

bool EditStoreSqlite::deletePreset(const std::string& id, bool retireId) {
    if (id.empty()) {
        throw StoreError(2, "invalid_argument", "Preset id cannot be empty");
    }
    requireValidUtf8(id, "id");
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    bool deleted = false;
    uint64_t seq = 0;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        deleted = false;
        seq = 0;
        SqliteTx tx(presetsDb_);
        {
            SqliteStmt findSt(presetsDb_, "SELECT 1 FROM presets WHERE id = ?1 LIMIT 1;");
            findSt.bindText(1, id);
            deleted = findSt.stepRow(presetsDb_);
        }
        if (deleted) {
            SqliteStmt delSt(presetsDb_, "DELETE FROM presets WHERE id = ?1;");
            delSt.bindText(1, id);
            delSt.stepDone(presetsDb_);
        }
        if (retireId && isCanonicalUuidLower(id)) {
            SqliteStmt retSt(presetsDb_,
                "INSERT INTO retired_preset_ids(id) VALUES(?1) ON CONFLICT(id) DO NOTHING;");
            retSt.bindText(1, id);
            retSt.stepDone(presetsDb_);
        }
        if (deleted || retireId) {
            seq = bumpNotifySeqInTxLocked(presetsDb_);
        }
        tx.commit();
    });
    if (seq > 0) {
        writeNotifyFileLocked(presetsNotifyPath_, seq);
    }
    return deleted;
}

void EditStoreSqlite::retirePresetId(const std::string& id) {
    if (!isCanonicalUuidLower(id)) {
        throw StoreError(2, "invalid_argument", "Preset id must be lowercase UUIDv4");
    }
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    uint64_t seq = 0;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        SqliteTx tx(presetsDb_);
        SqliteStmt st(presetsDb_,
            "INSERT INTO retired_preset_ids(id) VALUES(?1) ON CONFLICT(id) DO NOTHING;");
        st.bindText(1, id);
        st.stepDone(presetsDb_);
        seq = bumpNotifySeqInTxLocked(presetsDb_);
        tx.commit();
    });
    writeNotifyFileLocked(presetsNotifyPath_, seq);
}

void EditStoreSqlite::clearBackfillSkipKey(const std::string& photoKey) {
    std::lock_guard<std::mutex> lk(backfillSkipMutex_);
    sessionSkippedBackfillKeys_.erase(photoKey);
    if (platform_ == StorePlatform::Windows) {
        sessionSkippedBackfillKeys_.erase(asciiLower(photoKey));
    }
}

void EditStoreSqlite::ensureFingerprintTableSyncedInTxLocked() {
    if (!isDesktopIdentityPlatform(platform_)) {
        return;
    }
    uint64_t curSeq = 0;
    try {
        curSeq = std::stoull(getMetaValue(editsDb_, "notify_seq", "0"));
    } catch (...) {
        curSeq = 0;
    }
    if (curSeq == lastSyncedFingerprintNotifySeq_) {
        return;
    }
    syncMissingOrStaleFingerprintsInTxLocked(
        editsDb_,
        platform_ == StorePlatform::Windows,
        linuxLegacyTimeCompat_);
    lastSyncedFingerprintNotifySeq_ = curSeq;
}

void EditStoreSqlite::recordSnapshotFingerprintRowInTxLocked(
    const std::string& photoKey,
    const std::string& lookupKey,
    int64_t updatedAtMs) {
    if (!isDesktopIdentityPlatform(platform_)) {
        return;
    }
    const bool winMode = (platform_ == StorePlatform::Windows);
    FingerprintRow existing;
    if (selectFingerprintRowLocked(editsDb_, lookupKey, winMode, existing)) {
        return;
    }
    EditRecordEntry activeRec;
    if (selectActiveEditRecordLocked(editsDb_, lookupKey, winMode, activeRec) && !activeRec.isUnusable) {
        FingerprintRow synced;
        bool needsWrite = false;
        if (computeSyncedFingerprintRow(&activeRec, nullptr, winMode, linuxLegacyTimeCompat_, synced, needsWrite)) {
            synced.updatedAtMs = std::max(synced.updatedAtMs, updatedAtMs);
            upsertFingerprintRowInTxLocked(editsDb_, winMode, synced);
        }
        return;
    }
    FingerprintRow snapRow;
    snapRow.photoKey = photoKey;
    snapRow.lookupKey = lookupKey;
    snapRow.fileName = platform::fp_detail::extractFileNameUtf8(photoKey);
    snapRow.identityJson = "{}";
    snapRow.updatedAtMs = updatedAtMs;
    upsertFingerprintRowInTxLocked(editsDb_, winMode, snapRow);
}

// 保存路径零读盘准备指纹：若同位置原记录是另一张照片则先归档至 displaced_edits，并单调推进 updated_at_ms。
std::string EditStoreSqlite::syncSingleRowFingerprintForSaveInTxLocked(
    const std::string& effectiveKey,
    const std::string& lookupKey,
    const std::string& identityJsonStr,
    int64_t& inOutUpdatedAtMs,
    bool moveSnapshotsOnDisplace) {
    const bool winMode = (platform_ == StorePlatform::Windows);
    EditRecordEntry oldRec;
    const bool hasOldRec = selectActiveEditRecordLocked(editsDb_, lookupKey, winMode, oldRec) && !oldRec.isUnusable;
    FingerprintRow rawOldFp;
    const bool hasRawOldFp = selectFingerprintRowLocked(editsDb_, lookupKey, winMode, rawOldFp);

    FingerprintRow oldFp;
    bool dummyWrite = false;
    const bool hasOldFp = computeSyncedFingerprintRow(
        hasOldRec ? &oldRec : nullptr,
        hasRawOldFp ? &rawOldFp : nullptr,
        winMode,
        linuxLegacyTimeCompat_,
        oldFp,
        dummyWrite);

    if (hasOldFp && inOutUpdatedAtMs <= oldFp.updatedAtMs) {
        inOutUpdatedAtMs = oldFp.updatedAtMs + 1;
    }

    const ParsedIdentityInfo newInfo = parseIdentityJsonString(identityJsonStr, effectiveKey);
    const ParsedIdentityInfo oldInfo = hasOldFp
        ? parseIdentityJsonString(oldFp.identityJson, oldFp.photoKey)
        : ParsedIdentityInfo{};

    std::string nextFp;
    if (newInfo.hasSizeAndTime) {
        if (const auto cached = platform::lookupCachedPhotoFingerprint(
                newInfo.path.empty() ? effectiveKey : newInfo.path,
                newInfo.fileSize,
                newInfo.mtimeNs,
                newInfo.hasPosixFileNumber ? newInfo.posixFileNumber : 0u,
                newInfo.hasWinCreated ? newInfo.winCreatedTicks : 0,
                newInfo.hasWinFileId ? newInfo.winFileId : "",
                winMode);
            cached.has_value()) {
            nextFp = *cached;
        } else if (hasOldFp && !oldFp.contentFingerprint.empty() && oldInfo.hasSizeAndTime &&
                   newInfo.fileSize == oldFp.fileSize &&
                   absDiffInt64(newInfo.mtimeNs, oldFp.mtimeNs) <=
                       samePosTimeToleranceNs(true, linuxLegacyTimeCompat_) &&
                   !identityFileClueChanged(oldInfo, newInfo)) {
            nextFp = oldFp.contentFingerprint;
        }
    }

    if (hasOldRec) {
        bool differentPhoto = false;
        if (!nextFp.empty() && hasOldFp && !oldFp.contentFingerprint.empty()) {
            differentPhoto = (nextFp != oldFp.contentFingerprint);
        } else if (oldInfo.hasSizeAndTime && newInfo.hasSizeAndTime) {
            const int64_t tolNs = samePosTimeToleranceNs(
                hasOldFp && !oldFp.contentFingerprint.empty(), linuxLegacyTimeCompat_);
            differentPhoto = (newInfo.fileSize != oldInfo.fileSize) ||
                             (absDiffInt64(newInfo.mtimeNs, oldInfo.mtimeNs) > tolNs);
        }
        if (differentPhoto) {
            archiveDisplacedEditInTxLocked(editsDb_, lookupKey, winMode, moveSnapshotsOnDisplace, inOutUpdatedAtMs);
            if (moveSnapshotsOnDisplace) {
                SqliteStmt delMig(editsDb_,
                    winMode
                        ? "DELETE FROM processing_migrations WHERE lookup_key = ?1;"
                        : "DELETE FROM processing_migrations WHERE photo_key = ?1;");
                delMig.bindText(1, lookupKey);
                delMig.stepDone(editsDb_);
            }
        }
    }
    return nextFp;
}

void EditStoreSqlite::commitSavedRowFingerprintInTxLocked(
    bool isWindows,
    const std::string& effectiveKey,
    const std::string& lookupKey,
    const std::string& identityJsonStr,
    const std::string& resolvedFp,
    int64_t savedUpdatedAtMs) {
    const ParsedIdentityInfo parsedId = parseIdentityJsonString(identityJsonStr, effectiveKey);
    upsertFingerprintRowInTxLocked(
        editsDb_,
        isWindows,
        FingerprintRow{
            effectiveKey,
            lookupKey,
            parsedId.fileName,
            parsedId.fileSize,
            parsedId.mtimeNs,
            resolvedFp,
            identityJsonStr,
            savedUpdatedAtMs,
        });
}

std::string EditStoreSqlite::listEditsIndexJson() {
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::string out;
    executeWithEditsCorruptRecoveryLocked([&]() {
        if (!isDesktopIdentityPlatform(platform_)) {
            out = dumpCompactJson(Json{{"entries", Json::array()}, {"candidate_sizes", Json::array()}});
            return;
        }
        {
            SqliteTx tx(editsDb_);
            ensureFingerprintTableSyncedInTxLocked();
            tx.commit();
        }

        Json entries = Json::array();
        std::set<uint64_t> candidateSizes;
        {
            SqliteStmt st(editsDb_,
                "SELECT f.photo_key, f.lookup_key, f.file_size, f.mtime_ns, "
                "CASE WHEN r.photo_key IS NOT NULL AND r.deleted_tombstone = 0 AND r.is_unusable = 0 THEN 1 ELSE 0 END AS has_edit, "
                "EXISTS(SELECT 1 FROM edit_snapshots s WHERE s.lookup_key = f.lookup_key AND s.is_unusable = 0) AS has_snaps "
                "FROM edit_fingerprints f "
                "LEFT JOIN edit_records r ON r.lookup_key = f.lookup_key "
                "ORDER BY f.photo_key ASC;");
            while (st.stepRow(editsDb_)) {
                const uint64_t fSize = static_cast<uint64_t>(std::max<int64_t>(0, st.colInt64(2)));
                const bool hasEdit = (st.colInt(4) != 0);
                const bool hasSnaps = (st.colInt(5) != 0);
                if (!hasEdit && !hasSnaps) {
                    continue;
                }
                if (fSize > 0u) {
                    candidateSizes.insert(fSize);
                }
                entries.push_back(Json{
                    {"photo_key", st.colText(0)},
                    {"lookup_key", st.colText(1)},
                    {"file_size", fSize},
                    {"mtime_ns", st.colInt64(3)},
                    {"has_edit", hasEdit},
                    {"has_snapshots", hasSnaps},
                });
            }
        }
        {
            SqliteStmt stDe(editsDb_, "SELECT DISTINCT file_size FROM displaced_edits WHERE file_size > 0;");
            while (stDe.stepRow(editsDb_)) {
                candidateSizes.insert(static_cast<uint64_t>(stDe.colInt64(0)));
            }
        }

        Json sizesArr = Json::array();
        for (uint64_t sz : candidateSizes) {
            sizesArr.push_back(sz);
        }
        out = dumpCompactJson(Json{
            {"entries", std::move(entries)},
            {"candidate_sizes", std::move(sizesArr)},
        });
    });
    return out;
}

namespace {

struct BackfillWorkItem {
    std::string photoKey;
    std::string lookupKey;
    std::string identityJson;
    uint64_t expectedSize = 0;
    int64_t expectedMtimeNs = 0;
    bool hasExpectedStamp = false;
};

struct BackfillComputedItem {
    BackfillWorkItem work;
    platform::PhotoFileStamp stamp;
    std::string fingerprintHex;
};

int64_t selectPendingBackfillBatchLocked(
    sqlite3* editsDb,
    bool winMode,
    uint32_t batchLimit,
    const std::unordered_set<std::string>& skippedKeys,
    std::vector<BackfillWorkItem>& outBatch) {
    int64_t totalEligible = 0;
    SqliteStmt st(editsDb,
        "SELECT photo_key, lookup_key, identity_json, file_size, mtime_ns "
        "FROM edit_fingerprints WHERE content_fingerprint = '' ORDER BY photo_key ASC;");
    while (st.stepRow(editsDb)) {
        const std::string pk = st.colText(0);
        const std::string lkStr = st.colText(1);
        if (skippedKeys.count(winMode ? lkStr : pk) > 0) {
            continue;
        }
        ++totalEligible;
        if (outBatch.size() < batchLimit) {
            const std::string idStr = st.colText(2);
            const ParsedIdentityInfo pInfo = parseIdentityJsonString(idStr, pk);
            outBatch.push_back(BackfillWorkItem{
                pk, lkStr, idStr,
                static_cast<uint64_t>(std::max<int64_t>(0, st.colInt64(3))),
                st.colInt64(4), pInfo.hasSizeAndTime,
            });
        }
    }
    return totalEligible;
}

}  // namespace

std::string EditStoreSqlite::backfillFingerprintsStepJson(
    uint32_t maxItems,
    const std::function<bool()>& isCancelled) {
    if (!isDesktopIdentityPlatform(platform_)) {
        return dumpCompactJson(Json{
            {"processed", 0}, {"updated", 0}, {"skipped_missing", 0},
            {"skipped_cloud_only", 0}, {"remaining_estimate", 0}, {"done_for_session", true},
        });
    }
    if (isCancelled && isCancelled()) throw StoreError(7, "cancelled", "Fingerprint backfill cancelled");

    const uint32_t batchLimit = (maxItems == 0u) ? 16u : std::min<uint32_t>(maxItems, 256u);
    const bool winMode = (platform_ == StorePlatform::Windows);
    std::vector<BackfillWorkItem> batch;
    int64_t totalEligiblePending = 0;
    {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            { SqliteTx tx(editsDb_); ensureFingerprintTableSyncedInTxLocked(); tx.commit(); }
            std::lock_guard<std::mutex> skipLk(backfillSkipMutex_);
            totalEligiblePending = selectPendingBackfillBatchLocked(
                editsDb_, winMode, batchLimit, sessionSkippedBackfillKeys_, batch);
        });
    }

    if (batch.empty()) {
        return dumpCompactJson(Json{
            {"processed", 0}, {"updated", 0}, {"skipped_missing", 0},
            {"skipped_cloud_only", 0}, {"remaining_estimate", 0}, {"done_for_session", true},
        });
    }

    std::vector<BackfillComputedItem> computed;
    int processed = 0;
    int skippedMissing = 0;
    int skippedCloud = 0;
    auto markSkip = [&](const std::string& skipKey, const std::string& missingPrefix) {
        std::lock_guard<std::mutex> skipLk(backfillSkipMutex_);
        sessionSkippedBackfillKeys_.insert(skipKey);
        if (!missingPrefix.empty()) {
            sessionMissingDirPrefixes_.insert(missingPrefix);
        }
    };

    for (const auto& item : batch) {
        if (isCancelled && isCancelled()) throw StoreError(7, "cancelled", "Fingerprint backfill cancelled");
        ++processed;
        const std::string skipKey = winMode ? item.lookupKey : item.photoKey;
        const std::filesystem::path fsPath = platform::pathFromUtf8(item.photoKey);
        const std::filesystem::path parentDir = fsPath.parent_path();
        const std::string parentPrefix = parentDir.empty()
            ? std::string()
            : (winMode ? asciiLower(platform::pathToUtf8(parentDir)) : platform::pathToUtf8(parentDir));

        {
            std::lock_guard<std::mutex> skipLk(backfillSkipMutex_);
            if (!parentPrefix.empty() && sessionMissingDirPrefixes_.count(parentPrefix) > 0) {
                sessionSkippedBackfillKeys_.insert(skipKey);
                ++skippedMissing;
                continue;
            }
        }

        const auto fpRes = platform::getOrComputePhotoFileFingerprint(fsPath, false, isCancelled);
        if (fpRes.status == platform::PhotoFingerprintStatus::Cancelled) {
            throw StoreError(7, "cancelled", "Fingerprint backfill cancelled");
        }
        if (fpRes.status == platform::PhotoFingerprintStatus::SkippedCloudOnly) {
            markSkip(skipKey, "");
            ++skippedCloud;
            continue;
        }
        if (fpRes.status != platform::PhotoFingerprintStatus::Ok) {
            std::error_code ec;
            const bool pMiss = !parentDir.empty() && !std::filesystem::exists(parentDir, ec);
            markSkip(skipKey, pMiss ? parentPrefix : "");
            ++skippedMissing;
            continue;
        }
        if (item.hasExpectedStamp &&
            (fpRes.stamp.fileSize != item.expectedSize ||
             absDiffInt64(fpRes.stamp.mtimeNs, item.expectedMtimeNs) >
                 samePosTimeToleranceNs(false, linuxLegacyTimeCompat_))) {
            markSkip(skipKey, "");
            ++skippedMissing;
            continue;
        }
        computed.push_back(BackfillComputedItem{item, fpRes.stamp, fpRes.fingerprintHex});
    }

    int updatedCount = 0;
    if (!computed.empty()) {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            SqliteTx tx(editsDb_);
            for (const auto& c : computed) {
                FingerprintRow curRow;
                if (!selectFingerprintRowLocked(editsDb_, c.work.lookupKey, winMode, curRow)) {
                    continue;
                }
                if (!curRow.contentFingerprint.empty() || curRow.identityJson != c.work.identityJson) {
                    continue;
                }
                curRow.contentFingerprint = c.fingerprintHex;
                if (!c.work.hasExpectedStamp && (curRow.identityJson.empty() || curRow.identityJson == "{}")) {
                    curRow.fileName = c.stamp.fileName;
                    curRow.fileSize = c.stamp.fileSize;
                    curRow.mtimeNs = c.stamp.mtimeNs;
                    curRow.identityJson = dumpCompactJson(buildIdentityJsonFromStamp(c.stamp, curRow.photoKey, winMode));
                }
                upsertFingerprintRowInTxLocked(editsDb_, winMode, curRow);
                ++updatedCount;
            }
            tx.commit();
        });
    }

    const int64_t remaining = std::max<int64_t>(0, totalEligiblePending - processed);
    return dumpCompactJson(Json{
        {"processed", processed},
        {"updated", updatedCount},
        {"skipped_missing", skippedMissing},
        {"skipped_cloud_only", skippedCloud},
        {"remaining_estimate", remaining},
        {"done_for_session", remaining == 0},
    });
}

}
}
