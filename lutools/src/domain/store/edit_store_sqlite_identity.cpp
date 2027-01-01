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

namespace {

// 锁外读过照片或查过目录之后，当前位置在库里变了就从第一阶段重来，最多重来 2 次。
constexpr int kResolveMaxRetries = 2;

bool sameCandidate(const IdentityCandidate& a, const IdentityCandidate& b) {
    return a.fromDisplaced == b.fromDisplaced && a.displacedId == b.displacedId &&
           a.photoKey == b.photoKey && a.updatedAtMs == b.updatedAtMs && a.hasActiveEdit == b.hasActiveEdit;
}

}  // namespace

// 第一阶段（锁内，0 次照片读盘）：先补登记，命中同位置规则 1 则直接返回，否则记下当前位置的情况并收集候选线索。
std::string EditStoreSqlite::resolveFastPathOrCollectCandidates(
    const std::string& photoKey,
    const std::string& lookupKey,
    const Json& curIdObj,
    const std::string& curIdStr,
    const ParsedIdentityInfo& curInfo,
    std::string& outLocationStamp,
    std::optional<std::string>& outMovedBackPhotoKey,
    std::string& outMovedBackLookupKey,
    std::vector<std::tuple<std::string, std::string, uint64_t, int64_t>>& outUnfingerprintedPeers) {
    const bool winMode = (platform_ == StorePlatform::Windows);
    std::string fastResultJson;
    uint64_t relinkNotifySeq = 0;

    {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            fastResultJson.clear();
            outLocationStamp.clear();
            outMovedBackPhotoKey.reset();
            outMovedBackLookupKey.clear();
            outUnfingerprintedPeers.clear();
            relinkNotifySeq = 0;

            // 先比对 notify_seq：别的程序或旧版写过就先补登记，再做后面的判断，不用过时的指纹行下结论。
            ensureFingerprintTableSyncedLocked();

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
                            outLocationStamp = readLocationStampLocked(editsDb_, lookupKey, winMode);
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
                    tx.commit();
                    noteOwnNotifySeqBumpLocked(relinkNotifySeq);
                    fastResultJson = dumpCompactJson(makeResolveResponseJson(
                        hasActive ? "relinked" : "none", hasActive, "", 0,
                        hasActive ? &refreshed : nullptr, nullptr, cachedFp.value_or("")));
                    return;
                }
            }

            if (!samePosSizeTime && !hasActive && !sameSizeCandidateExistsLocked(editsDb_, curInfo.fileSize)) {
                fastResultJson = dumpCompactJson(makeResolveResponseJson("none", false, "", 0, nullptr, nullptr, ""));
                return;
            }
            for (const auto& c : queryUnfingerprintedSameSizeLocked(editsDb_, curInfo.fileSize)) {
                if (c.lookupKey != lookupKey) {
                    outUnfingerprintedPeers.emplace_back(c.photoKey, c.fileName, c.fileSize, c.mtimeNs);
                }
            }
            outLocationStamp = readLocationStampLocked(editsDb_, lookupKey, winMode);
        });
    }

    if (relinkNotifySeq > 0) writeNotifyFileLocked(editsNotifyPath_, relinkNotifySeq);
    return fastResultJson;
}

// 处理“照片搬走、改过/重置、又搬回原位”：锁外查目录，重新拿锁后当前位置或候选变了就返回空（重来）。
std::optional<std::string> EditStoreSqlite::finishMovedBackResolve(
    const std::string& photoKey,
    const std::string& lookupKey,
    const std::string& newerPhotoKey,
    const std::string& newerLookupKey,
    const Json& curIdObj,
    const std::string& curIdStr,
    const ParsedIdentityInfo& curInfo,
    const std::string& locationStamp,
    const PresetCallbacks& callbacks) {
    const bool winMode = (platform_ == StorePlatform::Windows);
    const bool movedBack = didPhotoMoveAwayFromParentUnlocked(newerPhotoKey);
    std::optional<std::string> outJson;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            outJson.reset();
            seq = 0;
            if (readLocationStampLocked(editsDb_, lookupKey, winMode) != locationStamp) {
                return;
            }
            ensureFingerprintTableSyncedLocked();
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
            const auto newerRows = queryNewerSameFingerprintRowsLocked(
                editsDb_, curFpRow.contentFingerprint, curFpRow.updatedAtMs, lookupKey);
            if (newerRows.empty() || newerRows.front().lookupKey != newerLookupKey) {
                return;
            }
            SqliteTx tx(editsDb_);
            const Json resObj = applyWinnerCandidateToTargetInTxLocked(
                editsDb_, winMode, newerRows.front(), photoKey, lookupKey,
                hasActive ? &activeRec : nullptr, &curFpRow,
                curIdObj, curIdStr, curInfo, curFpRow.contentFingerprint, callbacks);
            seq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
            noteOwnNotifySeqBumpLocked(seq);
            outJson = dumpCompactJson(resObj);
        });
    }
    if (seq > 0) writeNotifyFileLocked(editsNotifyPath_, seq);
    return outJson;
}

// 第三阶段（锁内）：当前位置没变才按指纹与规则 4 挑候选；确定胜出者后才开写事务，没匹配上不开。
// 要再查一次胜出者原位置的目录时，锁外查完重新拿锁，当前位置与胜出者都没变才写；变了返回空（重来）。
std::optional<std::string> EditStoreSqlite::finishCandidateMatchResolve(
    const std::string& photoKey,
    const std::string& lookupKey,
    const Json& curIdObj,
    const std::string& curIdStr,
    const ParsedIdentityInfo& curInfo,
    const std::string& fpCur,
    const std::unordered_set<std::string>& confirmedMissingOriginKeys,
    const std::string& locationStamp,
    const PresetCallbacks& callbacks) {
    const bool winMode = (platform_ == StorePlatform::Windows);
    std::optional<std::string> finalOutJson;
    uint64_t finalNotifySeq = 0;
    std::optional<IdentityCandidate> needsDirCheck;

    auto matchLocked = [&](const IdentityCandidate* checkedWinner, bool checkedMovedBack) {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            finalOutJson.reset();
            finalNotifySeq = 0;
            needsDirCheck.reset();
            if (readLocationStampLocked(editsDb_, lookupKey, winMode) != locationStamp) {
                return;
            }
            ensureFingerprintTableSyncedLocked();
            EditRecordEntry activeRec;
            const bool hasActive = selectActiveEditRecordLocked(editsDb_, lookupKey, winMode, activeRec);
            if (hasActive && activeRec.isUnusable) {
                finalOutJson = dumpCompactJson(makeResolveResponseJson("exact", true, "", 0, &activeRec, nullptr, fpCur));
                return;
            }
            FingerprintRow curFpRow;
            const bool hasCurFp = selectFingerprintRowLocked(editsDb_, lookupKey, winMode, curFpRow);

            auto matches = selectCandidateMatchesLocked(
                editsDb_, winMode, lookupKey, curInfo, fpCur, confirmedMissingOriginKeys);
            if (matches.empty()) {
                finalOutJson = dumpCompactJson(makeResolveResponseJson(
                    hasActive ? "needs_decision" : "none", false, "", 0, nullptr,
                    hasActive ? &activeRec : nullptr, fpCur));
                return;
            }
            IdentityCandidate winner = matches.front();
            const bool winnerIsSelf = !winner.fromDisplaced && winner.lookupKey == lookupKey;
            const bool dirCheckNeeded = !winnerIsSelf && !winner.fromDisplaced && hasCurFp &&
                !curFpRow.contentFingerprint.empty() && curFpRow.contentFingerprint == fpCur;
            if (checkedWinner == nullptr && dirCheckNeeded) {
                needsDirCheck = winner;
                return;
            }
            if (checkedWinner != nullptr && !sameCandidate(*checkedWinner, winner)) {
                return;
            }

            SqliteTx tx(editsDb_);
            Json result;
            if (winnerIsSelf || (dirCheckNeeded && !checkedMovedBack)) {
                EditRecordEntry refreshed = refreshSameLocationIdentityInTxLocked(
                    editsDb_, winMode, photoKey, lookupKey, hasActive ? &activeRec : nullptr,
                    hasCurFp ? curFpRow : FingerprintRow{}, curIdObj, curIdStr, curInfo, fpCur);
                result = makeResolveResponseJson(
                    hasActive ? "relinked" : "none", hasActive, "", 0,
                    hasActive ? &refreshed : nullptr, nullptr, fpCur);
            } else {
                loadCandidateBodyLocked(editsDb_, winner);
                if (!winner.fromDisplaced && winner.contentFingerprint.empty()) {
                    // 规则 4 按名字、大小、时间接回：内容刚读过，同一事务里把指纹也写给来源那一行（只在它还是空的时候）。
                    SqliteStmt upSrc(editsDb_,
                        "UPDATE edit_fingerprints SET content_fingerprint = ?1 "
                        "WHERE photo_key = ?2 AND content_fingerprint = '';");
                    upSrc.bindText(1, fpCur);
                    upSrc.bindText(2, winner.photoKey);
                    upSrc.stepDone(editsDb_);
                }
                result = applyWinnerCandidateToTargetInTxLocked(
                    editsDb_, winMode, winner, photoKey, lookupKey,
                    hasActive ? &activeRec : nullptr, hasCurFp ? &curFpRow : nullptr,
                    curIdObj, curIdStr, curInfo, fpCur, callbacks);
            }
            finalNotifySeq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
            noteOwnNotifySeqBumpLocked(finalNotifySeq);
            finalOutJson = dumpCompactJson(result);
        });
    };

    matchLocked(nullptr, false);
    if (needsDirCheck.has_value()) {
        const IdentityCandidate checked = *needsDirCheck;
        const bool movedBack = didPhotoMoveAwayFromParentUnlocked(checked.photoKey);
        matchLocked(&checked, movedBack);
    }

    if (finalNotifySeq > 0) writeNotifyFileLocked(editsNotifyPath_, finalNotifySeq);
    return finalOutJson;
}

// 锁外读当前照片内容（用户打开可触发云盘下载），再进第三阶段；读不到内容时只读不写地返回。
std::optional<std::string> EditStoreSqlite::readContentAndFinishResolve(
    const std::string& photoKey,
    const std::string& lookupKey,
    Json& curIdObj,
    std::string& curIdStr,
    ParsedIdentityInfo& curInfo,
    bool allowCloudDownload,
    const std::vector<std::tuple<std::string, std::string, uint64_t, int64_t>>& unfingerprintedPeers,
    const std::string& locationStamp,
    const PresetCallbacks& callbacks) {
    const bool winMode = (platform_ == StorePlatform::Windows);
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
        fpOutcome.fingerprintHex, confirmedMissingOriginKeys, locationStamp, callbacks);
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

    for (int attempt = 0; attempt <= kResolveMaxRetries; ++attempt) {
        std::string locationStamp;
        std::optional<std::string> movedBackPhotoKey;
        std::string movedBackLookupKey;
        std::vector<std::tuple<std::string, std::string, uint64_t, int64_t>> unfingerprintedPeers;
        const std::string fastRes = resolveFastPathOrCollectCandidates(
            photoKey, lookupKey, curIdObj, curIdStr, curInfo,
            locationStamp, movedBackPhotoKey, movedBackLookupKey, unfingerprintedPeers);
        if (!fastRes.empty()) {
            return fastRes;
        }
        const std::optional<std::string> finished = movedBackPhotoKey.has_value()
            ? finishMovedBackResolve(
                  photoKey, lookupKey, *movedBackPhotoKey, movedBackLookupKey,
                  curIdObj, curIdStr, curInfo, locationStamp, callbacks)
            : readContentAndFinishResolve(
                  photoKey, lookupKey, curIdObj, curIdStr, curInfo, allowCloudDownload,
                  unfingerprintedPeers, locationStamp, callbacks);
        if (finished.has_value()) {
            return *finished;
        }
    }

    // 连续几次读图期间库里都在变：不写库，直接返回当前位置现在的样子。
    EditRecordEntry direct;
    const bool found = getEdit(photoKey, false, direct);
    return dumpCompactJson(makeResolveResponseJson(
        found ? "exact" : "none", found, "", 0, found ? &direct : nullptr, nullptr, ""));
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
                tx.commit();
                noteOwnNotifySeqBumpLocked(seq);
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
            tx.commit();
            noteOwnNotifySeqBumpLocked(seq);
            outJson = dumpCompactJson(makeResolveResponseJson("relinked", true, "", 0, &adopted, nullptr, fpCur));
        });
    }
    if (seq > 0) writeNotifyFileLocked(editsNotifyPath_, seq);
    clearBackfillSkipKey(photoKey);
    return outJson;
}

}
}
