#include "domain/store/edit_store_sqlite_internal.h"
#include "domain/store/edit_store_identity_sql.h"

#include <algorithm>
#include <optional>
#include <set>
#include <utility>

// 按内容认照片：指纹索引同步、保存时的零读盘指纹、列表索引与后台补算。
namespace sony2fuji {
namespace store {

using platform::ScopedFileLock;
using platform::StoreError;

void EditStoreSqlite::clearBackfillSkipKey(const std::string& photoKey) {
    std::lock_guard<std::mutex> lk(backfillSkipMutex_);
    sessionSkippedBackfillKeys_.erase(photoKey);
    if (platform_ == StorePlatform::Windows) {
        sessionSkippedBackfillKeys_.erase(asciiLower(photoKey));
    }
}

// 比对 notify_seq（只读），和上次登记到的编号不同才开写事务补登记；提交后才记下新编号。必须在锁内、任何事务之外调用。
void EditStoreSqlite::ensureFingerprintTableSyncedLocked() {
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
    SqliteTx tx(editsDb_);
    syncMissingOrStaleFingerprintsInTxLocked(
        editsDb_,
        platform_ == StorePlatform::Windows,
        linuxLegacyTimeCompat_);
    tx.commit();
    lastSyncedFingerprintNotifySeq_ = curSeq;
}

// 自己写完库（已提交）后唯一推进登记编号的地方：只有写之前已经是最新（旧值 + 1 等于新编号）才推进；
// 中间夹着别的程序或旧版写下的就不动，下次 ensureFingerprintTableSyncedLocked 自动补登记。
void EditStoreSqlite::noteOwnNotifySeqBumpLocked(uint64_t newSeq) {
    if (lastSyncedFingerprintNotifySeq_ != UINT64_MAX && lastSyncedFingerprintNotifySeq_ + 1u == newSeq) {
        lastSyncedFingerprintNotifySeq_ = newSeq;
    }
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
        // 只有新旧两个指纹都已知并且不同，才确定是另一张照片，把快照和迁移回执一起移走。
        // 只有大小或时间不同、缺任一指纹时拿不准（别的程序改了时间或写了元数据）：旧编辑照样归档一份，快照和回执不动。
        const bool bothFpKnown = !nextFp.empty() && hasOldFp && !oldFp.contentFingerprint.empty();
        if (bothFpKnown) {
            if (nextFp != oldFp.contentFingerprint) {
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
        } else if (oldInfo.hasSizeAndTime && newInfo.hasSizeAndTime) {
            const int64_t tolNs = samePosTimeToleranceNs(
                hasOldFp && !oldFp.contentFingerprint.empty(), linuxLegacyTimeCompat_);
            if (newInfo.fileSize != oldInfo.fileSize ||
                absDiffInt64(newInfo.mtimeNs, oldInfo.mtimeNs) > tolNs) {
                archiveDisplacedEditInTxLocked(editsDb_, lookupKey, winMode, /*moveSnapshotsOut=*/false, inOutUpdatedAtMs);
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
        ensureFingerprintTableSyncedLocked();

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
            ensureFingerprintTableSyncedLocked();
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
