#include "domain/store/edit_store_sqlite_raii.h"
#include "domain/store/edit_store_identity_resolve.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <tuple>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace sony2fuji {
namespace store {

using platform::ScopedFileLock;
using platform::StoreError;

bool isSqliteCorruptRc(int rc) {
    const int base = rc & 0xFF;
    return base == SQLITE_CORRUPT || base == SQLITE_NOTADB;
}

void throwSqliteError(int rc, const std::string& msg) {
    if (isSqliteCorruptRc(rc)) {
        throw SqliteCorruptError(msg);
    }
    throw StoreError(6, "output_io_error", msg);
}

SqliteStmt::SqliteStmt(sqlite3* db, const char* sql) {
    const int rc = sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr);
    if (rc != SQLITE_OK) {
        const char* msg = sqlite3_errmsg(db);
        throwSqliteError(rc, std::string("SQLite prepare failed: ") + (msg ? msg : "unknown"));
    }
}

SqliteStmt::~SqliteStmt() {
    if (stmt_) {
        sqlite3_finalize(stmt_);
        stmt_ = nullptr;
    }
}

void SqliteStmt::reset() {
    sqlite3_reset(stmt_);
    sqlite3_clear_bindings(stmt_);
}

void SqliteStmt::bindText(int idx, const std::string& val) {
    if (sqlite3_bind_text(stmt_, idx, val.data(), static_cast<int>(val.size()), SQLITE_TRANSIENT) != SQLITE_OK) {
        throw StoreError(6, "output_io_error", "SQLite bind text failed");
    }
}

void SqliteStmt::bindNull(int idx) {
    if (sqlite3_bind_null(stmt_, idx) != SQLITE_OK) {
        throw StoreError(6, "output_io_error", "SQLite bind null failed");
    }
}

void SqliteStmt::bindInt64(int idx, int64_t val) {
    if (sqlite3_bind_int64(stmt_, idx, val) != SQLITE_OK) {
        throw StoreError(6, "output_io_error", "SQLite bind int64 failed");
    }
}

void SqliteStmt::bindInt(int idx, int val) {
    if (sqlite3_bind_int(stmt_, idx, val) != SQLITE_OK) {
        throw StoreError(6, "output_io_error", "SQLite bind int failed");
    }
}

bool SqliteStmt::stepRow(sqlite3* db) {
    const int rc = sqlite3_step(stmt_);
    if (rc == SQLITE_ROW) return true;
    if (rc == SQLITE_DONE) return false;
    const char* msg = sqlite3_errmsg(db);
    throwSqliteError(rc, std::string("SQLite step failed: ") + (msg ? msg : "unknown"));
    return false;
}

void SqliteStmt::stepDone(sqlite3* db) {
    const int rc = sqlite3_step(stmt_);
    if (rc != SQLITE_DONE) {
        const char* msg = sqlite3_errmsg(db);
        throwSqliteError(rc, std::string("SQLite execute failed: ") + (msg ? msg : "unknown"));
    }
}

std::string SqliteStmt::colText(int col) const {
    const unsigned char* p = sqlite3_column_text(stmt_, col);
    const int bytes = sqlite3_column_bytes(stmt_, col);
    if (!p || bytes <= 0) return "";
    return std::string(reinterpret_cast<const char*>(p), static_cast<size_t>(bytes));
}

bool SqliteStmt::colIsNull(int col) const {
    return sqlite3_column_type(stmt_, col) == SQLITE_NULL;
}

int64_t SqliteStmt::colInt64(int col) const {
    return sqlite3_column_int64(stmt_, col);
}

int SqliteStmt::colInt(int col) const {
    return sqlite3_column_int(stmt_, col);
}

void execSql(sqlite3* db, const char* sql) {
    char* err = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (rc != SQLITE_OK) {
        const std::string msg = err ? std::string(err) : std::string("SQLite error ") + std::to_string(rc);
        if (err) sqlite3_free(err);
        throwSqliteError(rc, msg);
    }
}

SqliteTx::SqliteTx(sqlite3* db) : db_(db) {
    execSql(db_, "BEGIN IMMEDIATE;");
    active_ = true;
}

SqliteTx::~SqliteTx() {
    if (active_ && db_) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        active_ = false;
    }
}

void SqliteTx::commit() {
    if (active_) {
        execSql(db_, "COMMIT;");
        active_ = false;
    }
}

std::string getMetaValue(sqlite3* db, const char* key, const std::string& fallback) {
    SqliteStmt stmt(db, "SELECT value FROM store_meta WHERE key = ?1;");
    stmt.bindText(1, key);
    if (stmt.stepRow(db)) {
        return stmt.colText(0);
    }
    return fallback;
}

void setMetaValue(sqlite3* db, const char* key, const std::string& value) {
    SqliteStmt stmt(db,
        "INSERT INTO store_meta(key, value) VALUES(?1, ?2) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;");
    stmt.bindText(1, key);
    stmt.bindText(2, value);
    stmt.stepDone(db);
}

std::string utcTimestampCompact() {
    const std::time_t now = std::time(nullptr);
    std::tm tmUtc{};
#if defined(_WIN32)
    gmtime_s(&tmUtc, &now);
#else
    gmtime_r(&now, &tmUtc);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d",
                  tmUtc.tm_year + 1900, tmUtc.tm_mon + 1, tmUtc.tm_mday,
                  tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec);
    return std::string(buf);
}

bool isSymlinkCheck(const std::filesystem::path& p) {
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    return !ec && std::filesystem::is_symlink(st);
}

void writeBackupBytesOnce(const std::string& rawBytes, const std::filesystem::path& backupFile) {
    std::error_code ec;
    if (std::filesystem::exists(backupFile, ec) || isSymlinkCheck(backupFile)) {
        return;
    }
    platform::atomicWriteBytes(backupFile, rawBytes);
}

bool hasSqliteHeader100(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    char hdr[100]{};
    in.read(hdr, sizeof(hdr));
    if (in.gcount() < 100) return false;
    static constexpr char kMagic[16] = {'S','Q','L','i','t','e',' ','f','o','r','m','a','t',' ','3','\0'};
    return std::memcmp(hdr, kMagic, 16) == 0;
}

std::string readFileStatSignature(const std::filesystem::path& p, uint64_t& outSize) {
    outSize = 0;
#if !defined(_WIN32)
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) {
        return "";
    }
    outSize = static_cast<uint64_t>(st.st_size);
#if defined(__APPLE__)
    const int64_t mSec = static_cast<int64_t>(st.st_mtimespec.tv_sec);
    const int64_t mNsec = static_cast<int64_t>(st.st_mtimespec.tv_nsec);
    const int64_t cSec = static_cast<int64_t>(st.st_ctimespec.tv_sec);
    const int64_t cNsec = static_cast<int64_t>(st.st_ctimespec.tv_nsec);
#else
    const int64_t mSec = static_cast<int64_t>(st.st_mtim.tv_sec);
    const int64_t mNsec = static_cast<int64_t>(st.st_mtim.tv_nsec);
    const int64_t cSec = static_cast<int64_t>(st.st_ctim.tv_sec);
    const int64_t cNsec = static_cast<int64_t>(st.st_ctim.tv_nsec);
#endif
    return std::to_string(outSize) + ":" +
           std::to_string(static_cast<uint64_t>(st.st_ino)) + ":" +
           std::to_string(mSec) + "." + std::to_string(mNsec) + ":" +
           std::to_string(cSec) + "." + std::to_string(cNsec);
#else
    std::error_code ec;
    const auto sz = std::filesystem::file_size(p, ec);
    if (ec) return "";
    const auto mtime = std::filesystem::last_write_time(p, ec);
    if (ec) return "";
    outSize = static_cast<uint64_t>(sz);
    return std::to_string(outSize) + ":" +
           std::to_string(static_cast<int64_t>(mtime.time_since_epoch().count()));
#endif
}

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
