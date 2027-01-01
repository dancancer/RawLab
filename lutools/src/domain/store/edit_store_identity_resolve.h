#pragma once

#include "domain/store/edit_store_identity_sql.h"

#include <algorithm>
#include <filesystem>
#include <functional>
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

enum class MissingPhotoRules { MacOS, Linux, Windows };

inline MissingPhotoRules hostMissingPhotoRules() noexcept {
#if defined(_WIN32)
    return MissingPhotoRules::Windows;
#elif defined(__APPLE__)
    return MissingPhotoRules::MacOS;
#else
    return MissingPhotoRules::Linux;
#endif
}

// 纯字符串取上一级目录（Windows 规则同时认 '\\' 和 '/'），已到根或拆不出来时返回空串。
inline std::string parentDirOfPathString(const std::string& path, bool windowsSeparators) {
    auto isSep = [&](char ch) { return ch == '/' || (windowsSeparators && ch == '\\'); };
    std::string p = path;
    while (p.size() > 1 && isSep(p.back()) && !(p.size() == 3 && p[1] == ':')) {
        p.pop_back();
    }
    size_t cut = std::string::npos;
    for (size_t i = p.size(); i > 0; --i) {
        if (isSep(p[i - 1])) {
            cut = i - 1;
            break;
        }
    }
    if (cut == std::string::npos || cut + 1 == p.size()) {
        return "";
    }
    std::string parent = p.substr(0, cut);
    if (parent.empty()) {
        return windowsSeparators ? "" : "/";  // POSIX 根目录；Windows 的 \\server 之上不再往上走
    }
    if (windowsSeparators && parent.size() == 2 && parent[1] == ':') {
        return parent + "\\";  // 盘符根，例如 "D:" 补成 "D:" 加反斜杠
    }
    if (windowsSeparators && parent.find_first_not_of("\\/") == std::string::npos) {
        return "";
    }
    return parent;
}

// 照片文件已经不在原处时，判断是整个搬走了（true），还是它所在的盘没插、共享没连上（false）。
// 只看给定的目录是否存在、是否为空，不碰磁盘，三个平台的规则都能在任一平台上测。
inline bool classifyMissingPhotoMovedAway(
    const std::string& photoPath,
    MissingPhotoRules rules,
    const std::function<bool(const std::string&)>& dirExists,
    const std::function<bool(const std::string&)>& dirIsEmpty) {
    const bool winSep = (rules == MissingPhotoRules::Windows);
    const std::string originalDir = parentDirOfPathString(photoPath, winSep);
    std::string firstExisting = originalDir;
    while (!firstExisting.empty() && !dirExists(firstExisting)) {
        const std::string up = parentDirOfPathString(firstExisting, winSep);
        firstExisting = (up == firstExisting) ? std::string() : up;
    }
    if (firstExisting.empty()) {
        return false;  // 一个都不存在：Windows 盘符没了、网络共享连不上，当作盘没插
    }
    if (firstExisting == originalDir) {
        return true;  // 原来的文件夹还在、照片不在：搬走了
    }
    if (rules == MissingPhotoRules::MacOS && firstExisting == "/Volumes") {
        return false;
    }
    if (rules == MissingPhotoRules::Linux) {
        const std::string up = parentDirOfPathString(firstExisting, false);
        if (firstExisting == "/media" || firstExisting == "/run/media" || firstExisting == "/mnt" ||
            up == "/media" || up == "/run/media") {
            return false;  // 挂盘的地方：/media、/media/<用户>、/run/media、/run/media/<用户>、/mnt
        }
        if (dirIsEmpty(firstExisting)) {
            return false;  // 空目录可能是没挂上的自定义挂载点
        }
    }
    return true;  // 其余：整个文件夹搬走了
}

// 检查照片是否已从 other 所在位置搬走（用于搬走改过又搬回原位）：照片还在就没搬走；
// 照片不在时按它原来文件夹往上第一个还存在的目录判断，盘没插、共享没连上都不算搬走。
inline bool didPhotoMoveAwayFromParentUnlocked(const std::string& otherPhotoKey) {
    std::error_code ec;
    if (std::filesystem::exists(platform::pathFromUtf8(otherPhotoKey), ec) || ec) {
        return false;
    }
    return classifyMissingPhotoMovedAway(
        otherPhotoKey,
        hostMissingPhotoRules(),
        [](const std::string& dir) {
            std::error_code e;
            return std::filesystem::is_directory(platform::pathFromUtf8(dir), e) && !e;
        },
        [](const std::string& dir) {
            std::error_code e;
            return std::filesystem::is_empty(platform::pathFromUtf8(dir), e) && !e;
        });
}

// 锁内按当前内容指纹与规则 4 挑出候选（只读判断要用的列），按 (updated_at_ms DESC, photo_key ASC) 排好。
inline std::vector<IdentityCandidate> selectCandidateMatchesLocked(
    sqlite3* editsDb,
    bool winMode,
    const std::string& lookupKey,
    const ParsedIdentityInfo& curInfo,
    const std::string& fpCur,
    const std::unordered_set<std::string>& confirmedMissingOriginKeys) {
    std::vector<IdentityCandidate> matches = queryFingerprintMatchesLocked(editsDb, fpCur);
    for (auto& cand : queryUnfingerprintedSameSizeLocked(editsDb, curInfo.fileSize)) {
        if (cand.lookupKey != lookupKey &&
            fileNamesEqualForPlatform(cand.fileName, curInfo.fileName, winMode) &&
            absDiffInt64(cand.mtimeNs, curInfo.mtimeNs) <= kUnfingerprintedMoveTimeTolNs &&
            confirmedMissingOriginKeys.count(cand.photoKey) > 0) {
            matches.push_back(std::move(cand));
        }
    }
    for (auto& cand : matches) {
        fillCandidateActiveEditLocked(editsDb, cand);
    }
    sortIdentityCandidates(matches);
    return matches;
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
