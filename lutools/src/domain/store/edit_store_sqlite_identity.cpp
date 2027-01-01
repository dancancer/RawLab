#include "domain/store/edit_store_identity_resolve.h"

#include <filesystem>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_set>
#include <vector>

// 按内容认照片：resolve 的三个阶段与 needs_decision 的用户选择。
namespace sony2fuji {
namespace store {

using platform::ScopedFileLock;
using platform::StoreError;

// 第一阶段（锁内，0 次照片读盘）：命中同位置规则 1 则直接返回，否则收集同大小无指纹同伴与搬回候选。
std::string EditStoreSqlite::resolveFastPathOrCollectCandidates(
    const std::string& photoKey,
    const std::string& lookupKey,
    const Json& curIdObj,
    const std::string& curIdStr,
    const ParsedIdentityInfo& curInfo,
    std::optional<std::string>& outMovedBackPhotoKey,
    std::string& outMovedBackLookupKey,
    std::vector<uint8_t>& outHasCandidatesFlag,
    std::vector<std::tuple<std::string, std::string, uint64_t, int64_t>>& outUnfingerprintedPeers) {
    const bool winMode = (platform_ == StorePlatform::Windows);
    std::string fastResultJson;
    uint64_t relinkNotifySeq = 0;

    {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            fastResultJson.clear();
            outMovedBackPhotoKey.reset();
            outMovedBackLookupKey.clear();
            outHasCandidatesFlag.clear();
            outUnfingerprintedPeers.clear();
            relinkNotifySeq = 0;

            EditRecordEntry activeRec;
            const bool hasActive = selectActiveEditRecordLocked(editsDb_, lookupKey, winMode, activeRec);
            if (hasActive && activeRec.isUnusable) {
                fastResultJson = dumpCompactJson(makeResolveResponseJson("exact", true, "", 0, &activeRec, nullptr, ""));
                return;
            }

            FingerprintRow rawFpRow;
            const bool hasRawFp = selectFingerprintRowLocked(editsDb_, lookupKey, winMode, rawFpRow);
            FingerprintRow curFpRow;
            bool needsRowSyncWrite = false;
            const bool hasCurFpRow = computeSyncedFingerprintRow(
                hasActive ? &activeRec : nullptr, hasRawFp ? &rawFpRow : nullptr,
                winMode, linuxLegacyTimeCompat_, curFpRow, needsRowSyncWrite);

            const bool samePosSizeTime = hasCurFpRow &&
                curInfo.fileSize == curFpRow.fileSize &&
                absDiffInt64(curInfo.mtimeNs, curFpRow.mtimeNs) <=
                    samePosTimeToleranceNs(!curFpRow.contentFingerprint.empty(), linuxLegacyTimeCompat_);

            if (samePosSizeTime) {
                const ParsedIdentityInfo storedInfo = parseIdentityJsonString(curFpRow.identityJson, curFpRow.photoKey);
                if (!identityFileClueChanged(storedInfo, curInfo)) {
                    if (!curFpRow.contentFingerprint.empty()) {
                        const auto newerRows = queryNewerSameFingerprintRowsLocked(
                            editsDb_, curFpRow.contentFingerprint, curFpRow.updatedAtMs, lookupKey);
                        if (!newerRows.empty()) {
                            outMovedBackPhotoKey = newerRows.front().photoKey;
                            outMovedBackLookupKey = newerRows.front().lookupKey;
                            return;
                        }
                    }
                    if (needsRowSyncWrite) {
                        SqliteTx tx(editsDb_);
                        upsertFingerprintRowInTxLocked(editsDb_, winMode, curFpRow);
                        tx.commit();
                    }
                    fastResultJson = dumpCompactJson(makeResolveResponseJson(
                        hasActive ? "exact" : "none", hasActive, "", 0,
                        hasActive ? &activeRec : nullptr, nullptr, curFpRow.contentFingerprint));
                    return;
                }

                if (curFpRow.contentFingerprint.empty()) {
                    const auto cachedFp = platform::lookupCachedPhotoFingerprint(
                        curInfo.path.empty() ? photoKey : curInfo.path, curInfo.fileSize, curInfo.mtimeNs,
                        curInfo.hasPosixFileNumber ? curInfo.posixFileNumber : 0u,
                        curInfo.hasWinCreated ? curInfo.winCreatedTicks : 0,
                        curInfo.hasWinFileId ? curInfo.winFileId : "", winMode);
                    SqliteTx tx(editsDb_);
                    EditRecordEntry refreshed = refreshSameLocationIdentityInTxLocked(
                        editsDb_, winMode, photoKey, lookupKey,
                        hasActive ? &activeRec : nullptr, curFpRow, curIdObj, curIdStr, curInfo, cachedFp.value_or(""));
                    relinkNotifySeq = bumpNotifySeqInTxLocked(editsDb_);
                    lastSyncedFingerprintNotifySeq_ = relinkNotifySeq;
                    tx.commit();
                    fastResultJson = dumpCompactJson(makeResolveResponseJson(
                        hasActive ? "relinked" : "none", hasActive, "", 0,
                        hasActive ? &refreshed : nullptr, nullptr, cachedFp.value_or("")));
                    return;
                }
            }

            { SqliteTx tx(editsDb_); ensureFingerprintTableSyncedInTxLocked(); tx.commit(); }
            const auto cands = querySameSizeCandidatesLocked(editsDb_, curInfo.fileSize);
            if (!samePosSizeTime && cands.empty() && !hasActive) {
                fastResultJson = dumpCompactJson(makeResolveResponseJson("none", false, "", 0, nullptr, nullptr, ""));
                return;
            }
            outHasCandidatesFlag.push_back(1u);
            for (const auto& c : cands) {
                if (c.contentFingerprint.empty() && c.lookupKey != lookupKey) {
                    outUnfingerprintedPeers.emplace_back(c.photoKey, c.fileName, c.fileSize, c.mtimeNs);
                }
            }
        });
    }

    if (relinkNotifySeq > 0) writeNotifyFileLocked(editsNotifyPath_, relinkNotifySeq);
    return fastResultJson;
}

// 处理“照片搬走、改过/重置、又搬回原位”的锁外目录检查与事务落库。
std::string EditStoreSqlite::finishMovedBackResolve(
    const std::string& photoKey,
    const std::string& lookupKey,
    const std::string& newerPhotoKey,
    const std::string& newerLookupKey,
    const Json& curIdObj,
    const std::string& curIdStr,
    const ParsedIdentityInfo& curInfo,
    const PresetCallbacks& callbacks) {
    const bool winMode = (platform_ == StorePlatform::Windows);
    const bool movedBack = didPhotoMoveAwayFromParentUnlocked(newerPhotoKey);
    std::string outJson;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            seq = 0;
            EditRecordEntry activeRec;
            const bool hasActive = selectActiveEditRecordLocked(editsDb_, lookupKey, winMode, activeRec);
            FingerprintRow curFpRow;
            const bool hasFp = selectFingerprintRowLocked(editsDb_, lookupKey, winMode, curFpRow);
            if (!movedBack || !hasFp || curFpRow.contentFingerprint.empty()) {
                outJson = dumpCompactJson(makeResolveResponseJson(
                    hasActive ? "exact" : "none", hasActive, "", 0,
                    hasActive ? &activeRec : nullptr, nullptr, hasFp ? curFpRow.contentFingerprint : ""));
                return;
            }
            SqliteTx tx(editsDb_);
            const auto newerRows = queryNewerSameFingerprintRowsLocked(
                editsDb_, curFpRow.contentFingerprint, curFpRow.updatedAtMs, lookupKey);
            if (newerRows.empty() || newerRows.front().lookupKey != newerLookupKey) {
                outJson = dumpCompactJson(makeResolveResponseJson(
                    hasActive ? "exact" : "none", hasActive, "", 0,
                    hasActive ? &activeRec : nullptr, nullptr, curFpRow.contentFingerprint));
                return;
            }
            const Json resObj = applyWinnerCandidateToTargetInTxLocked(
                editsDb_, winMode, newerRows.front(), photoKey, lookupKey,
                hasActive ? &activeRec : nullptr, &curFpRow,
                curIdObj, curIdStr, curInfo, curFpRow.contentFingerprint, callbacks);
            seq = bumpNotifySeqInTxLocked(editsDb_);
            lastSyncedFingerprintNotifySeq_ = seq;
            tx.commit();
            outJson = dumpCompactJson(resObj);
        });
    }
    if (seq > 0) writeNotifyFileLocked(editsNotifyPath_, seq);
    return outJson;
}

// 第三阶段（锁内写事务）：按指纹与规则 4 匹配候选、排序应用胜出项，或返回规则 5 needs_decision。
std::string EditStoreSqlite::finishCandidateMatchResolve(
    const std::string& photoKey,
    const std::string& lookupKey,
    const Json& curIdObj,
    const std::string& curIdStr,
    const ParsedIdentityInfo& curInfo,
    const std::string& fpCur,
    const std::unordered_set<std::string>& confirmedMissingOriginKeys,
    const PresetCallbacks& callbacks) {
    const bool winMode = (platform_ == StorePlatform::Windows);
    std::string finalOutJson;
    uint64_t finalNotifySeq = 0;
    std::optional<IdentityCandidate> postClueMovedBackCand;

    {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            finalNotifySeq = 0;
            postClueMovedBackCand.reset();
            EditRecordEntry activeRec;
            const bool hasActive = selectActiveEditRecordLocked(editsDb_, lookupKey, winMode, activeRec);
            if (hasActive && activeRec.isUnusable) {
                finalOutJson = dumpCompactJson(makeResolveResponseJson("exact", true, "", 0, &activeRec, nullptr, fpCur));
                return;
            }

            SqliteTx tx(editsDb_);
            ensureFingerprintTableSyncedInTxLocked();
            FingerprintRow curFpRow;
            const bool hasCurFp = selectFingerprintRowLocked(editsDb_, lookupKey, winMode, curFpRow);

            std::vector<IdentityCandidate> matches;
            for (const auto& cand : querySameSizeCandidatesLocked(editsDb_, curInfo.fileSize)) {
                if (!cand.contentFingerprint.empty()) {
                    if (cand.contentFingerprint == fpCur) matches.push_back(cand);
                } else if (cand.lookupKey != lookupKey &&
                           fileNamesEqualForPlatform(cand.fileName, curInfo.fileName, winMode) &&
                           cand.fileSize == curInfo.fileSize &&
                           absDiffInt64(cand.mtimeNs, curInfo.mtimeNs) <= kUnfingerprintedMoveTimeTolNs &&
                           confirmedMissingOriginKeys.count(cand.photoKey) > 0) {
                    matches.push_back(cand);
                }
            }

            if (!matches.empty()) {
                sortIdentityCandidates(matches);
                const IdentityCandidate& winner = matches.front();
                if (!winner.fromDisplaced && winner.lookupKey == lookupKey) {
                    EditRecordEntry refreshed = refreshSameLocationIdentityInTxLocked(
                        editsDb_, winMode, photoKey, lookupKey, hasActive ? &activeRec : nullptr,
                        hasCurFp ? curFpRow : FingerprintRow{}, curIdObj, curIdStr, curInfo, fpCur);
                    finalNotifySeq = bumpNotifySeqInTxLocked(editsDb_);
                    lastSyncedFingerprintNotifySeq_ = finalNotifySeq;
                    tx.commit();
                    finalOutJson = dumpCompactJson(makeResolveResponseJson(
                        hasActive ? "relinked" : "none", hasActive, "", 0,
                        hasActive ? &refreshed : nullptr, nullptr, fpCur));
                    return;
                }
                if (hasCurFp && !curFpRow.contentFingerprint.empty() && curFpRow.contentFingerprint == fpCur &&
                    !winner.fromDisplaced && winner.lookupKey != lookupKey) {
                    postClueMovedBackCand = winner;
                    return;
                }
                const Json applied = applyWinnerCandidateToTargetInTxLocked(
                    editsDb_, winMode, winner, photoKey, lookupKey,
                    hasActive ? &activeRec : nullptr, hasCurFp ? &curFpRow : nullptr,
                    curIdObj, curIdStr, curInfo, fpCur, callbacks);
                finalNotifySeq = bumpNotifySeqInTxLocked(editsDb_);
                lastSyncedFingerprintNotifySeq_ = finalNotifySeq;
                tx.commit();
                finalOutJson = dumpCompactJson(applied);
                return;
            }

            finalOutJson = dumpCompactJson(makeResolveResponseJson(
                hasActive ? "needs_decision" : "none", false, "", 0, nullptr,
                hasActive ? &activeRec : nullptr, fpCur));
        });
    }

    if (postClueMovedBackCand.has_value()) {
        const bool movedBack = didPhotoMoveAwayFromParentUnlocked(postClueMovedBackCand->photoKey);
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            finalNotifySeq = 0;
            EditRecordEntry activeRec;
            const bool hasActive = selectActiveEditRecordLocked(editsDb_, lookupKey, winMode, activeRec);
            FingerprintRow curFpRow;
            const bool hasCurFp = selectFingerprintRowLocked(editsDb_, lookupKey, winMode, curFpRow);
            SqliteTx tx(editsDb_);
            if (movedBack) {
                const Json applied = applyWinnerCandidateToTargetInTxLocked(
                    editsDb_, winMode, *postClueMovedBackCand, photoKey, lookupKey,
                    hasActive ? &activeRec : nullptr, hasCurFp ? &curFpRow : nullptr,
                    curIdObj, curIdStr, curInfo, fpCur, callbacks);
                finalNotifySeq = bumpNotifySeqInTxLocked(editsDb_);
                lastSyncedFingerprintNotifySeq_ = finalNotifySeq;
                tx.commit();
                finalOutJson = dumpCompactJson(applied);
                return;
            }
            EditRecordEntry refreshed = refreshSameLocationIdentityInTxLocked(
                editsDb_, winMode, photoKey, lookupKey, hasActive ? &activeRec : nullptr,
                hasCurFp ? curFpRow : FingerprintRow{}, curIdObj, curIdStr, curInfo, fpCur);
            finalNotifySeq = bumpNotifySeqInTxLocked(editsDb_);
            lastSyncedFingerprintNotifySeq_ = finalNotifySeq;
            tx.commit();
            finalOutJson = dumpCompactJson(makeResolveResponseJson(
                hasActive ? "relinked" : "none", hasActive, "", 0,
                hasActive ? &refreshed : nullptr, nullptr, fpCur));
        });
    }

    if (finalNotifySeq > 0) writeNotifyFileLocked(editsNotifyPath_, finalNotifySeq);
    return finalOutJson;
}

std::string EditStoreSqlite::resolveEditJson(
    const std::string& photoKey,
    const std::string& currentIdentityJson,
    bool allowCloudDownload,
    const PresetCallbacks& callbacks) {
    requireValidPhotoKey(photoKey);
    if (!isDesktopIdentityPlatform(platform_)) {
        EditRecordEntry direct;
        const bool found = getEdit(photoKey, false, direct);
        return dumpCompactJson(makeResolveResponseJson(
            found ? "exact" : "none", found, "", 0, found ? &direct : nullptr, nullptr, ""));
    }

    const bool winMode = (platform_ == StorePlatform::Windows);
    const std::string lookupKey = makeLookupKey(photoKey, platform_);

    Json curIdObj = Json::object();
    std::string curIdStr;
    ParsedIdentityInfo curInfo;
    bool hasCurIdentity = false;
    (void)prepareCurrentPhotoIdentityUnlocked(
        photoKey, currentIdentityJson, winMode, curIdObj, curIdStr, curInfo, hasCurIdentity);
    if (!hasCurIdentity) {
        EditRecordEntry direct;
        const bool found = getEdit(photoKey, false, direct);
        return dumpCompactJson(makeResolveResponseJson(
            found ? "exact" : "none", found, "", 0, found ? &direct : nullptr, nullptr, ""));
    }

    std::optional<std::string> movedBackPhotoKey;
    std::string movedBackLookupKey;
    std::vector<uint8_t> hasCandsFlag;
    std::vector<std::tuple<std::string, std::string, uint64_t, int64_t>> unfingerprintedPeers;
    const std::string fastRes = resolveFastPathOrCollectCandidates(
        photoKey, lookupKey, curIdObj, curIdStr, curInfo,
        movedBackPhotoKey, movedBackLookupKey, hasCandsFlag, unfingerprintedPeers);
    if (!fastRes.empty()) {
        return fastRes;
    }
    if (movedBackPhotoKey.has_value()) {
        return finishMovedBackResolve(
            photoKey, lookupKey, *movedBackPhotoKey, movedBackLookupKey,
            curIdObj, curIdStr, curInfo, callbacks);
    }

    const std::string probePathUtf8 = curInfo.path.empty() ? photoKey : curInfo.path;
    std::filesystem::path probeFsPath = platform::pathFromUtf8(photoKey);
    std::error_code probeEc;
    if (!std::filesystem::exists(probeFsPath, probeEc) && !probePathUtf8.empty()) {
        probeFsPath = platform::pathFromUtf8(probePathUtf8);
    }

    const auto fpOutcome = platform::getOrComputePhotoFileFingerprint(probeFsPath, allowCloudDownload);
    if (fpOutcome.status == platform::PhotoFingerprintStatus::SkippedCloudOnly) {
        return dumpCompactJson(makeResolveResponseJson("none", false, "", 0, nullptr, nullptr, ""));
    }
    if (fpOutcome.status != platform::PhotoFingerprintStatus::Ok) {
        EditRecordEntry direct;
        if (!getEdit(photoKey, false, direct)) {
            return dumpCompactJson(makeResolveResponseJson("none", false, "", 0, nullptr, nullptr, ""));
        }
        const ParsedIdentityInfo directInfo = parseIdentityJsonString(direct.identityJson, direct.photoKey);
        const bool sameWithoutRead = directInfo.hasSizeAndTime &&
            directInfo.fileSize == curInfo.fileSize &&
            absDiffInt64(directInfo.mtimeNs, curInfo.mtimeNs) <=
                samePosTimeToleranceNs(false, linuxLegacyTimeCompat_);
        return dumpCompactJson(makeResolveResponseJson(
            sameWithoutRead ? "exact" : "needs_decision", sameWithoutRead, "", 0,
            sameWithoutRead ? &direct : nullptr, sameWithoutRead ? nullptr : &direct, ""));
    }

    if (fpOutcome.stamp.fileSize != curInfo.fileSize ||
        absDiffInt64(fpOutcome.stamp.mtimeNs, curInfo.mtimeNs) > kSamePosStrictTimeTolNs) {
        curIdObj = buildIdentityJsonFromStamp(fpOutcome.stamp, photoKey, winMode);
        normalizeNegativeZeroJson(curIdObj);
        curIdStr = dumpCompactJson(curIdObj);
        curInfo = parseIdentityJsonObject(curIdObj, photoKey);
    }

    std::unordered_set<std::string> confirmedMissingOriginKeys;
    for (const auto& [candPk, candName, candSize, candMtime] : unfingerprintedPeers) {
        if (fileNamesEqualForPlatform(candName, curInfo.fileName, winMode) &&
            candSize == curInfo.fileSize &&
            absDiffInt64(candMtime, curInfo.mtimeNs) <= kUnfingerprintedMoveTimeTolNs) {
            std::error_code ec;
            if (!std::filesystem::exists(platform::pathFromUtf8(candPk), ec) && !ec) {
                confirmedMissingOriginKeys.insert(candPk);
            }
        }
    }

    return finishCandidateMatchResolve(
        photoKey, lookupKey, curIdObj, curIdStr, curInfo,
        fpOutcome.fingerprintHex, confirmedMissingOriginKeys, callbacks);
}

std::string EditStoreSqlite::resolveEditDecisionJson(
    const std::string& photoKey,
    const std::string& currentIdentityJson,
    const std::string& currentFingerprintHex,
    bool adoptPrevious) {
    requireValidPhotoKey(photoKey);
    if (!isDesktopIdentityPlatform(platform_)) {
        EditRecordEntry direct;
        const bool found = getEdit(photoKey, false, direct);
        return dumpCompactJson(makeResolveResponseJson(
            found ? "exact" : "none", found, "", 0, found ? &direct : nullptr, nullptr, ""));
    }

    const bool winMode = (platform_ == StorePlatform::Windows);
    const std::string lookupKey = makeLookupKey(photoKey, platform_);

    Json curIdObj = Json::object();
    std::string curIdStr;
    ParsedIdentityInfo curInfo;
    bool hasCurIdentity = false;
    (void)prepareCurrentPhotoIdentityUnlocked(
        photoKey, currentIdentityJson, winMode, curIdObj, curIdStr, curInfo, hasCurIdentity);

    std::string fpCur = currentFingerprintHex;
    if (adoptPrevious && fpCur.empty()) {
        const auto fpOut = platform::getOrComputePhotoFileFingerprint(platform::pathFromUtf8(photoKey), true);
        if (fpOut.status == platform::PhotoFingerprintStatus::Ok) {
            fpCur = fpOut.fingerprintHex;
            if (!hasCurIdentity) {
                curIdObj = buildIdentityJsonFromStamp(fpOut.stamp, photoKey, winMode);
                normalizeNegativeZeroJson(curIdObj);
                curIdStr = dumpCompactJson(curIdObj);
                curInfo = parseIdentityJsonObject(curIdObj, photoKey);
            }
        }
    }

    std::string outJson;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            seq = 0;
            EditRecordEntry activeRec;
            if (!selectActiveEditRecordLocked(editsDb_, lookupKey, winMode, activeRec) || activeRec.isUnusable) {
                outJson = dumpCompactJson(makeResolveResponseJson("none", false, "", 0, nullptr, nullptr, fpCur));
                return;
            }

            const int64_t nowMs = platform::currentUnixMillis();
            SqliteTx tx(editsDb_);
            if (!adoptPrevious) {
                archiveDisplacedEditInTxLocked(editsDb_, lookupKey, winMode, true, nowMs);
                for (const char* tbl : {"edit_records", "edit_fingerprints", "processing_migrations"}) {
                    const std::string sql = std::string("DELETE FROM ") + tbl +
                        (winMode ? " WHERE lookup_key = ?1;" : " WHERE photo_key = ?1;");
                    SqliteStmt delSt(editsDb_, sql.c_str());
                    delSt.bindText(1, lookupKey);
                    delSt.stepDone(editsDb_);
                }
                seq = bumpNotifySeqInTxLocked(editsDb_);
                lastSyncedFingerprintNotifySeq_ = seq;
                tx.commit();
                outJson = dumpCompactJson(makeResolveResponseJson("none", false, "", 0, nullptr, nullptr, fpCur));
                return;
            }

            archiveDisplacedEditInTxLocked(editsDb_, lookupKey, winMode, false, nowMs);
            FingerprintRow baseFp;
            (void)selectFingerprintRowLocked(editsDb_, lookupKey, winMode, baseFp);
            const int64_t nextTs = std::max({nowMs, activeRec.updatedAtMs + 1, baseFp.updatedAtMs + 1});
            baseFp.updatedAtMs = nextTs;
            activeRec.updatedAtMs = nextTs;
            {
                SqliteStmt upTs(editsDb_, "UPDATE edit_records SET updated_at_ms = ?1 WHERE photo_key = ?2;");
                upTs.bindInt64(1, nextTs);
                upTs.bindText(2, activeRec.photoKey);
                upTs.stepDone(editsDb_);
            }
            EditRecordEntry adopted = refreshSameLocationIdentityInTxLocked(
                editsDb_, winMode, photoKey, lookupKey, &activeRec, baseFp,
                curIdObj, curIdStr.empty() ? activeRec.identityJson : curIdStr, curInfo, fpCur);
            seq = bumpNotifySeqInTxLocked(editsDb_);
            lastSyncedFingerprintNotifySeq_ = seq;
            tx.commit();
            outJson = dumpCompactJson(makeResolveResponseJson("relinked", true, "", 0, &adopted, nullptr, fpCur));
        });
    }
    if (seq > 0) writeNotifyFileLocked(editsNotifyPath_, seq);
    clearBackfillSkipKey(photoKey);
    return outJson;
}

}
}
