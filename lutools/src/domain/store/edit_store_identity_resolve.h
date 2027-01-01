#pragma once

#include "domain/store/edit_store_identity_sql.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace sony2fuji::store {

inline Json makeResolveResponseJson(
    const char* resolution,
    bool found,
    const std::string& matchedFromKey,
    int copiedSnapshotCount,
    const EditRecordEntry* record,
    const EditRecordEntry* previousRecord,
    const std::string& currentFingerprint) {
    return Json{
        {"resolution", resolution},
        {"found", found},
        {"matched_from_key", matchedFromKey},
        {"copied_snapshot_count", copiedSnapshotCount},
        {"record", record ? recordEntryToPublicJson(*record) : Json(nullptr)},
        {"previous_record", previousRecord ? recordEntryToPublicJson(*previousRecord) : Json(nullptr)},
        {"current_fingerprint", currentFingerprint},
    };
}

inline bool prepareCurrentPhotoIdentityUnlocked(
    const std::string& photoKey,
    const std::string& currentIdentityJsonIn,
    bool winMode,
    Json& outIdentityObj,
    std::string& outIdentityStr,
    ParsedIdentityInfo& outInfo,
    bool& outHasIdentity) {
    outHasIdentity = false;
    if (!currentIdentityJsonIn.empty()) {
        outIdentityObj = parseStrictJsonObject(currentIdentityJsonIn, 2, "invalid_argument");
        normalizeNegativeZeroJson(outIdentityObj);
        outIdentityStr = dumpCompactJson(outIdentityObj);
        outInfo = parseIdentityJsonObject(outIdentityObj, photoKey);
        outHasIdentity = outInfo.hasSizeAndTime;
        return true;
    }

    platform::PhotoFileStamp stamp;
    if (!platform::readPhotoFileStamp(platform::pathFromUtf8(photoKey), stamp)) {
        return false;
    }
    outIdentityObj = buildIdentityJsonFromStamp(stamp, photoKey, winMode);
    normalizeNegativeZeroJson(outIdentityObj);
    outIdentityStr = dumpCompactJson(outIdentityObj);
    outInfo = parseIdentityJsonObject(outIdentityObj, photoKey);
    outHasIdentity = outInfo.hasSizeAndTime;
    return true;
}

// 检查照片是否从 newer 所在位置搬回原位：父目录仍在而该文件已不在。
inline bool didPhotoMoveAwayFromParentUnlocked(const std::string& otherPhotoKey) {
    const std::filesystem::path otherPath = platform::pathFromUtf8(otherPhotoKey);
    const std::filesystem::path parentDir = otherPath.parent_path();
    if (parentDir.empty()) {
        return false;
    }
    std::error_code ec1;
    const bool parentExists = std::filesystem::exists(parentDir, ec1) &&
                              !ec1 &&
                              std::filesystem::is_directory(parentDir, ec1) &&
                              !ec1;
    if (!parentExists) {
        return false;
    }
    std::error_code ec2;
    const bool fileExists = std::filesystem::exists(otherPath, ec2) && !ec2;
    return !fileExists;
}

// 在写事务内原地刷新同位置记录与指纹行的身份。
inline EditRecordEntry refreshSameLocationIdentityInTxLocked(
    sqlite3* editsDb,
    bool winMode,
    const std::string& photoKey,
    const std::string& lookupKey,
    const EditRecordEntry* activeRec,
    const FingerprintRow& baseFpRow,
    const Json& curIdentityObj,
    const std::string& curIdentityStr,
    const ParsedIdentityInfo& curInfo,
    const std::string& confirmedFp) {
    EditRecordEntry updatedRec;
    std::string effectiveKey = baseFpRow.photoKey.empty() ? photoKey : baseFpRow.photoKey;
    if (activeRec) {
        updatedRec = *activeRec;
        effectiveKey = activeRec->photoKey;
        updatedRec.identityJson = curIdentityStr;
        updatedRec.unknownSlicesJson = rewriteUnknownSlicesIdentity(activeRec->unknownSlicesJson, curIdentityObj);
        SqliteStmt upRec(editsDb,
            "UPDATE edit_records SET identity_json = ?1, unknown_slices_json = ?2 WHERE photo_key = ?3;");
        upRec.bindText(1, updatedRec.identityJson);
        upRec.bindText(2, updatedRec.unknownSlicesJson);
        upRec.bindText(3, effectiveKey);
        upRec.stepDone(editsDb);
    }

    FingerprintRow nextFp = baseFpRow;
    nextFp.photoKey = effectiveKey;
    nextFp.lookupKey = lookupKey;
    nextFp.fileName = curInfo.fileName;
    nextFp.fileSize = curInfo.fileSize;
    nextFp.mtimeNs = curInfo.mtimeNs;
    if (!confirmedFp.empty()) {
        nextFp.contentFingerprint = confirmedFp;
    }
    nextFp.identityJson = curIdentityStr;
    upsertFingerprintRowInTxLocked(editsDb, winMode, nextFp);
    return updatedRec;
}

// 在写事务内将胜出候选（含活跃编辑行、重置无编辑行或 displaced_edits 行）应用到目标位置。
inline Json applyWinnerCandidateToTargetInTxLocked(
    sqlite3* editsDb,
    bool winMode,
    const IdentityCandidate& winner,
    const std::string& photoKey,
    const std::string& lookupKey,
    const EditRecordEntry* curActiveRec,
    const FingerprintRow* curFpRow,
    const Json& curIdentityObj,
    const std::string& curIdentityStr,
    const ParsedIdentityInfo& curInfo,
    const std::string& confirmedFp,
    const PresetCallbacks& callbacks) {
    const std::string effectiveKey = curActiveRec
        ? curActiveRec->photoKey
        : (curFpRow && !curFpRow->photoKey.empty() ? curFpRow->photoKey : photoKey);
    const int64_t nowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();

    if (curActiveRec && !curActiveRec->isUnusable) {
        const bool oldIsDifferentContent =
            !curFpRow || curFpRow->contentFingerprint.empty() || curFpRow->contentFingerprint != confirmedFp;
        archiveDisplacedEditInTxLocked(editsDb, lookupKey, winMode, /*moveSnapshotsOut=*/oldIsDifferentContent, nowMs);
        if (oldIsDifferentContent) {
            SqliteStmt delMig(editsDb,
                winMode
                    ? "DELETE FROM processing_migrations WHERE lookup_key = ?1;"
                    : "DELETE FROM processing_migrations WHERE photo_key = ?1;");
            delMig.bindText(1, lookupKey);
            delMig.stepDone(editsDb);
        }
    }

    const int copiedSnaps = copySnapshotsToPhotoInTxLocked(editsDb, winner, effectiveKey, lookupKey, callbacks);
    const int64_t prevTs = curFpRow ? curFpRow->updatedAtMs : 0;
    const int64_t appliedUpdatedAtMs = std::max(winner.updatedAtMs, prevTs);
    const std::string finalFp = !confirmedFp.empty() ? confirmedFp : winner.contentFingerprint;

    if (!winner.hasActiveEdit) {
        SqliteStmt delRec(editsDb,
            winMode
                ? "DELETE FROM edit_records WHERE lookup_key = ?1;"
                : "DELETE FROM edit_records WHERE photo_key = ?1;");
        delRec.bindText(1, lookupKey);
        delRec.stepDone(editsDb);

        upsertFingerprintRowInTxLocked(
            editsDb,
            winMode,
            FingerprintRow{
                effectiveKey, lookupKey, curInfo.fileName, curInfo.fileSize,
                curInfo.mtimeNs, finalFp, curIdentityStr, appliedUpdatedAtMs,
            });
        return makeResolveResponseJson("none", false, winner.photoKey, copiedSnaps, nullptr, nullptr, finalFp);
    }

    EditRecordEntry copiedRec = winner.record;
    copiedRec.photoKey = effectiveKey;
    copiedRec.identityJson = curIdentityStr;
    copiedRec.unknownSlicesJson = rewriteUnknownSlicesIdentity(winner.record.unknownSlicesJson, curIdentityObj);
    copiedRec.deletedTombstone = false;
    copiedRec.isUnusable = false;
    copiedRec.rawUnusableBlob.clear();
    copiedRec.updatedAtMs = appliedUpdatedAtMs;

    if (winMode) {
        SqliteStmt delDiff(editsDb, "DELETE FROM edit_records WHERE lookup_key = ?1 AND photo_key != ?2;");
        delDiff.bindText(1, lookupKey);
        delDiff.bindText(2, effectiveKey);
        delDiff.stepDone(editsDb);
    }
    SqliteStmt upSt(editsDb,
        "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
        "canonical_state_json, unknown_slices_json, raw_unusable_blob, is_unusable, "
        "deleted_tombstone, updated_at_ms, source_kind, source_note, source_timestamp_ms) "
        "VALUES(?1, ?2, ?3, ?4, ?5, ?6, NULL, 0, 0, ?7, ?8, ?9, ?10) "
        "ON CONFLICT(photo_key) DO UPDATE SET "
        "lookup_key=excluded.lookup_key, platform_kind=excluded.platform_kind, "
        "identity_json=excluded.identity_json, canonical_state_json=excluded.canonical_state_json, "
        "unknown_slices_json=excluded.unknown_slices_json, raw_unusable_blob=NULL, "
        "is_unusable=0, deleted_tombstone=0, updated_at_ms=excluded.updated_at_ms, "
        "source_kind=excluded.source_kind, source_note=excluded.source_note, "
        "source_timestamp_ms=excluded.source_timestamp_ms;");
    upSt.bindText(1, copiedRec.photoKey);
    upSt.bindText(2, lookupKey);
    upSt.bindText(3, copiedRec.platformKind.empty() ? (winMode ? "windows" : "macos") : copiedRec.platformKind);
    upSt.bindText(4, copiedRec.identityJson);
    upSt.bindText(5, copiedRec.canonicalStateJson);
    upSt.bindText(6, copiedRec.unknownSlicesJson);
    upSt.bindInt64(7, copiedRec.updatedAtMs);
    upSt.bindText(8, copiedRec.sourceKind);
    upSt.bindText(9, copiedRec.sourceNote);
    upSt.bindInt64(10, copiedRec.sourceTimestampMs);
    upSt.stepDone(editsDb);

    upsertFingerprintRowInTxLocked(
        editsDb,
        winMode,
        FingerprintRow{
            copiedRec.photoKey, lookupKey, curInfo.fileName, curInfo.fileSize,
            curInfo.mtimeNs, finalFp, curIdentityStr, appliedUpdatedAtMs,
        });
    return makeResolveResponseJson("copied", true, winner.photoKey, copiedSnaps, &copiedRec, nullptr, finalFp);
}

}  // namespace sony2fuji::store
