#pragma once

#include "domain/store/edit_store_identity_types.h"
#include "domain/store/edit_store_sqlite_internal.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sony2fuji::store {

struct FingerprintRow {
    std::string photoKey;
    std::string lookupKey;
    std::string fileName;
    uint64_t fileSize = 0;
    int64_t mtimeNs = 0;
    std::string contentFingerprint;
    std::string identityJson;
    int64_t updatedAtMs = 0;
};

struct IdentityCandidate {
    bool fromDisplaced = false;
    int64_t displacedId = 0;
    bool hasActiveEdit = false;
    std::string photoKey;
    std::string lookupKey;
    std::string fileName;
    uint64_t fileSize = 0;
    int64_t mtimeNs = 0;
    std::string contentFingerprint;
    int64_t updatedAtMs = 0;
    EditRecordEntry record;
    std::string displacedSnapshotsJson;
};

inline void createIdentityTablesSql(sqlite3* editsDb) {
    execSql(editsDb,
        "CREATE TABLE IF NOT EXISTS edit_fingerprints ("
        "  photo_key TEXT PRIMARY KEY,"
        "  lookup_key TEXT NOT NULL,"
        "  file_name TEXT NOT NULL DEFAULT '',"
        "  file_size INTEGER NOT NULL DEFAULT 0,"
        "  mtime_ns INTEGER NOT NULL DEFAULT 0,"
        "  content_fingerprint TEXT NOT NULL DEFAULT '',"
        "  identity_json TEXT NOT NULL DEFAULT '{}',"
        "  updated_at_ms INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_ef_lookup ON edit_fingerprints(lookup_key);"
        "CREATE INDEX IF NOT EXISTS idx_ef_size ON edit_fingerprints(file_size);"
        "CREATE INDEX IF NOT EXISTS idx_ef_fp ON edit_fingerprints(content_fingerprint) "
        "  WHERE content_fingerprint != '';"
        "CREATE INDEX IF NOT EXISTS idx_ef_pending ON edit_fingerprints(photo_key) "
        "  WHERE content_fingerprint = '';"
        "CREATE TABLE IF NOT EXISTS displaced_edits ("
        "  displaced_id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  photo_key TEXT NOT NULL,"
        "  lookup_key TEXT NOT NULL,"
        "  file_name TEXT NOT NULL DEFAULT '',"
        "  file_size INTEGER NOT NULL DEFAULT 0,"
        "  mtime_ns INTEGER NOT NULL DEFAULT 0,"
        "  content_fingerprint TEXT NOT NULL DEFAULT '',"
        "  platform_kind TEXT NOT NULL DEFAULT 'canonical',"
        "  identity_json TEXT NOT NULL DEFAULT '{}',"
        "  canonical_state_json TEXT NOT NULL DEFAULT '{}',"
        "  unknown_slices_json TEXT NOT NULL DEFAULT '{}',"
        "  updated_at_ms INTEGER NOT NULL DEFAULT 0,"
        "  source_kind TEXT NOT NULL DEFAULT 'user',"
        "  source_note TEXT NOT NULL DEFAULT '',"
        "  source_timestamp_ms INTEGER NOT NULL DEFAULT 0,"
        "  snapshots_json TEXT NOT NULL DEFAULT '[]',"
        "  displaced_at_ms INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_de_size ON displaced_edits(file_size);"
        "CREATE INDEX IF NOT EXISTS idx_de_fp ON displaced_edits(content_fingerprint) "
        "  WHERE content_fingerprint != '';");
}

// 当前位置的情况（两张表里有没有行、修改时间和身份）。锁外读图或查目录前后各取一次，不相等就说明库里变了。
inline std::string readLocationStampLocked(
    sqlite3* editsDb,
    const std::string& lookupKey,
    bool winMode) {
    auto field = [](const std::string& s) { return std::to_string(s.size()) + "#" + s; };
    std::string stamp;
    {
        SqliteStmt st(editsDb,
            winMode
                ? "SELECT updated_at_ms, deleted_tombstone, is_unusable, identity_json "
                  "FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
                : "SELECT updated_at_ms, deleted_tombstone, is_unusable, identity_json "
                  "FROM edit_records WHERE photo_key = ?1 LIMIT 1;");
        st.bindText(1, lookupKey);
        stamp = st.stepRow(editsDb)
            ? "r:" + std::to_string(st.colInt64(0)) + ":" + std::to_string(st.colInt(1)) + ":" +
                  std::to_string(st.colInt(2)) + ":" + field(st.colText(3))
            : std::string("r-");
    }
    {
        SqliteStmt st(editsDb,
            winMode
                ? "SELECT updated_at_ms, identity_json FROM edit_fingerprints WHERE lookup_key = ?1 LIMIT 1;"
                : "SELECT updated_at_ms, identity_json FROM edit_fingerprints WHERE photo_key = ?1 LIMIT 1;");
        st.bindText(1, lookupKey);
        stamp += st.stepRow(editsDb)
            ? "|f:" + std::to_string(st.colInt64(0)) + ":" + field(st.colText(1))
            : std::string("|f-");
    }
    return stamp;
}

inline bool selectActiveEditRecordLocked(
    sqlite3* editsDb,
    const std::string& lookupKey,
    bool winMode,
    EditRecordEntry& outEntry) {
    SqliteStmt st(editsDb,
        winMode
            ? "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
              "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms, "
              "source_kind, source_note, source_timestamp_ms "
              "FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
            : "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
              "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms, "
              "source_kind, source_note, source_timestamp_ms "
              "FROM edit_records WHERE photo_key = ?1 LIMIT 1;");
    st.bindText(1, lookupKey);
    if (!st.stepRow(editsDb) || st.colInt(7) != 0) {
        return false;
    }
    outEntry.photoKey = st.colText(0);
    outEntry.platformKind = st.colText(1);
    outEntry.identityJson = st.colText(2);
    outEntry.canonicalStateJson = st.colText(3);
    outEntry.unknownSlicesJson = st.colText(4);
    outEntry.rawUnusableBlob = st.colIsNull(5) ? "" : st.colText(5);
    outEntry.isUnusable = st.colInt(6) != 0;
    outEntry.deletedTombstone = false;
    outEntry.updatedAtMs = st.colInt64(8);
    outEntry.sourceKind = st.colIsNull(9) ? "user" : st.colText(9);
    outEntry.sourceNote = st.colIsNull(10) ? "" : st.colText(10);
    outEntry.sourceTimestampMs = st.colIsNull(11) ? 0 : st.colInt64(11);
    return true;
}

inline bool selectFingerprintRowLocked(
    sqlite3* editsDb,
    const std::string& lookupKey,
    bool winMode,
    FingerprintRow& outRow) {
    SqliteStmt st(editsDb,
        winMode
            ? "SELECT photo_key, lookup_key, file_name, file_size, mtime_ns, content_fingerprint, "
              "identity_json, updated_at_ms FROM edit_fingerprints WHERE lookup_key = ?1 LIMIT 1;"
            : "SELECT photo_key, lookup_key, file_name, file_size, mtime_ns, content_fingerprint, "
              "identity_json, updated_at_ms FROM edit_fingerprints WHERE photo_key = ?1 LIMIT 1;");
    st.bindText(1, lookupKey);
    if (!st.stepRow(editsDb)) {
        return false;
    }
    outRow.photoKey = st.colText(0);
    outRow.lookupKey = st.colText(1);
    outRow.fileName = st.colText(2);
    outRow.fileSize = static_cast<uint64_t>(std::max<int64_t>(0, st.colInt64(3)));
    outRow.mtimeNs = st.colInt64(4);
    outRow.contentFingerprint = st.colText(5);
    outRow.identityJson = st.colText(6);
    outRow.updatedAtMs = st.colInt64(7);
    return true;
}

inline void upsertFingerprintRowInTxLocked(
    sqlite3* editsDb,
    bool winMode,
    const FingerprintRow& row) {
    if (winMode) {
        SqliteStmt delDiff(editsDb,
            "DELETE FROM edit_fingerprints WHERE lookup_key = ?1 AND photo_key != ?2;");
        delDiff.bindText(1, row.lookupKey);
        delDiff.bindText(2, row.photoKey);
        delDiff.stepDone(editsDb);
    }
    SqliteStmt st(editsDb,
        "INSERT INTO edit_fingerprints("
        "  photo_key, lookup_key, file_name, file_size, mtime_ns, "
        "  content_fingerprint, identity_json, updated_at_ms"
        ") VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8) "
        "ON CONFLICT(photo_key) DO UPDATE SET "
        "  lookup_key=excluded.lookup_key, file_name=excluded.file_name, "
        "  file_size=excluded.file_size, mtime_ns=excluded.mtime_ns, "
        "  content_fingerprint=excluded.content_fingerprint, "
        "  identity_json=excluded.identity_json, updated_at_ms=excluded.updated_at_ms;");
    st.bindText(1, row.photoKey);
    st.bindText(2, row.lookupKey);
    st.bindText(3, row.fileName);
    st.bindInt64(4, static_cast<int64_t>(row.fileSize));
    st.bindInt64(5, row.mtimeNs);
    st.bindText(6, row.contentFingerprint);
    st.bindText(7, row.identityJson.empty() ? "{}" : row.identityJson);
    st.bindInt64(8, row.updatedAtMs);
    st.stepDone(editsDb);
}

// 将 edit_records 中单行状态对齐到内存 FingerprintRow（必要时在写事务中落库），兼容 0.20.0 外部改写。
inline bool computeSyncedFingerprintRow(
    const EditRecordEntry* activeRec,
    const FingerprintRow* existingFp,
    bool winMode,
    bool linuxLegacyCompat,
    FingerprintRow& outRow,
    bool& outNeedsDbWrite) {
    outNeedsDbWrite = false;
    if (!activeRec || activeRec->isUnusable) {
        if (existingFp) {
            outRow = *existingFp;
            return true;
        }
        return false;
    }

    const std::string lKey = winMode ? asciiLower(activeRec->photoKey) : activeRec->photoKey;
    const ParsedIdentityInfo recInfo = parseIdentityJsonString(activeRec->identityJson, activeRec->photoKey);
    if (!existingFp) {
        outRow.photoKey = activeRec->photoKey;
        outRow.lookupKey = lKey;
        outRow.fileName = recInfo.fileName;
        outRow.fileSize = recInfo.fileSize;
        outRow.mtimeNs = recInfo.mtimeNs;
        outRow.contentFingerprint.clear();
        outRow.identityJson = activeRec->identityJson;
        outRow.updatedAtMs = activeRec->updatedAtMs;
        outNeedsDbWrite = true;
        return true;
    }

    outRow = *existingFp;
    if (existingFp->identityJson == activeRec->identityJson) {
        if (activeRec->updatedAtMs > outRow.updatedAtMs) {
            outRow.updatedAtMs = activeRec->updatedAtMs;
            outNeedsDbWrite = true;
        }
        return true;
    }

    // 0.20.0 改写过 edit_records：核对 (size, mtime) 与文件号线索是否未变，未变则保留指纹，变了则清空重算。
    const ParsedIdentityInfo oldInfo = parseIdentityJsonString(existingFp->identityJson, existingFp->photoKey);
    const int64_t tolNs = samePosTimeToleranceNs(!existingFp->contentFingerprint.empty(), linuxLegacyCompat);
    const bool samePhoto =
        oldInfo.hasSizeAndTime && recInfo.hasSizeAndTime &&
        oldInfo.fileSize == recInfo.fileSize &&
        absDiffInt64(oldInfo.mtimeNs, recInfo.mtimeNs) <= tolNs &&
        !identityFileClueChanged(oldInfo, recInfo);

    outRow.photoKey = activeRec->photoKey;
    outRow.lookupKey = lKey;
    outRow.fileName = recInfo.fileName;
    outRow.fileSize = recInfo.fileSize;
    outRow.mtimeNs = recInfo.mtimeNs;
    if (!samePhoto) {
        outRow.contentFingerprint.clear();
    }
    outRow.identityJson = activeRec->identityJson;
    outRow.updatedAtMs = std::max(existingFp->updatedAtMs, activeRec->updatedAtMs);
    outNeedsDbWrite = true;
    return true;
}

// 批量把未建索引或被 0.20.0 改写过的 edit_records 与纯快照行同步到 edit_fingerprints（0 次磁盘读照片）。
inline void syncMissingOrStaleFingerprintsInTxLocked(
    sqlite3* editsDb,
    bool winMode,
    bool linuxLegacyCompat) {
    struct PendingSync {
        EditRecordEntry rec;
        std::optional<FingerprintRow> fp;
    };
    std::vector<PendingSync> pending;
    {
        SqliteStmt st(editsDb,
            "SELECT r.photo_key, r.platform_kind, r.identity_json, r.updated_at_ms, "
            "f.photo_key, f.lookup_key, f.file_name, f.file_size, f.mtime_ns, "
            "f.content_fingerprint, f.identity_json, f.updated_at_ms "
            "FROM edit_records r "
            "LEFT JOIN edit_fingerprints f ON f.lookup_key = r.lookup_key "
            "WHERE r.deleted_tombstone = 0 AND r.is_unusable = 0 "
            "AND (f.photo_key IS NULL OR f.identity_json != r.identity_json OR r.updated_at_ms > f.updated_at_ms);");
        while (st.stepRow(editsDb)) {
            PendingSync item;
            item.rec.photoKey = st.colText(0);
            item.rec.platformKind = st.colText(1);
            item.rec.identityJson = st.colText(2);
            item.rec.updatedAtMs = st.colInt64(3);
            if (!st.colIsNull(4)) {
                FingerprintRow f;
                f.photoKey = st.colText(4);
                f.lookupKey = st.colText(5);
                f.fileName = st.colText(6);
                f.fileSize = static_cast<uint64_t>(std::max<int64_t>(0, st.colInt64(7)));
                f.mtimeNs = st.colInt64(8);
                f.contentFingerprint = st.colText(9);
                f.identityJson = st.colText(10);
                f.updatedAtMs = st.colInt64(11);
                item.fp = std::move(f);
            }
            pending.push_back(std::move(item));
        }
    }

    for (const auto& item : pending) {
        FingerprintRow synced;
        bool needsWrite = false;
        if (computeSyncedFingerprintRow(
                &item.rec,
                item.fp.has_value() ? &(*item.fp) : nullptr,
                winMode,
                linuxLegacyCompat,
                synced,
                needsWrite) &&
            needsWrite) {
            upsertFingerprintRowInTxLocked(editsDb, winMode, synced);
        }
    }

    // 仅有有效命名快照而尚无 edit_fingerprints 行的照片也补建指纹行。
    struct SnapOnlyKey {
        std::string photoKey;
        std::string lookupKey;
        int64_t maxUpdatedAt = 0;
    };
    std::vector<SnapOnlyKey> snapOnly;
    {
        SqliteStmt st(editsDb,
            "SELECT MIN(s.photo_key), s.lookup_key, MAX(s.updated_at) "
            "FROM edit_snapshots s "
            "LEFT JOIN edit_fingerprints f ON f.lookup_key = s.lookup_key "
            "WHERE s.is_unusable = 0 AND f.photo_key IS NULL "
            "GROUP BY s.lookup_key;");
        while (st.stepRow(editsDb)) {
            snapOnly.push_back(SnapOnlyKey{st.colText(0), st.colText(1), st.colInt64(2)});
        }
    }
    for (const auto& sk : snapOnly) {
        if (sk.photoKey.empty()) {
            continue;
        }
        FingerprintRow f;
        f.photoKey = sk.photoKey;
        f.lookupKey = sk.lookupKey;
        f.fileName = platform::fp_detail::extractFileNameUtf8(sk.photoKey);
        f.identityJson = "{}";
        f.updatedAtMs = sk.maxUpdatedAt;
        upsertFingerprintRowInTxLocked(editsDb, winMode, f);
    }
}

inline std::string serializeActiveSnapshotsForLookupLocked(
    sqlite3* editsDb,
    const std::string& lookupKey) {
    Json arr = Json::array();
    SqliteStmt st(editsDb,
        "SELECT rendition, name, schema_version, payload_json, created_at, updated_at "
        "FROM edit_snapshots WHERE lookup_key = ?1 AND is_unusable = 0 "
        "ORDER BY created_at ASC, snapshot_id ASC;");
    st.bindText(1, lookupKey);
    while (st.stepRow(editsDb)) {
        arr.push_back(Json{
            {"rendition", st.colText(0)},
            {"name", st.colText(1)},
            {"schema_version", st.colInt64(2)},
            {"payload_json", st.colText(3)},
            {"created_at", st.colInt64(4)},
            {"updated_at", st.colInt64(5)},
        });
    }
    return dumpCompactJson(arr);
}

// 将当前路径即将被顶替的活跃编辑（及可选移出的有效快照）归档到 displaced_edits：同指纹留最新 1 份，全表上限 500 份。
inline void archiveDisplacedEditInTxLocked(
    sqlite3* editsDb,
    const std::string& lookupKey,
    bool winMode,
    bool moveSnapshotsOut,
    int64_t nowMs) {
    EditRecordEntry rec;
    if (!selectActiveEditRecordLocked(editsDb, lookupKey, winMode, rec) || rec.isUnusable) {
        return;
    }

    FingerprintRow fpRow;
    const bool hasFpRow = selectFingerprintRowLocked(editsDb, lookupKey, winMode, fpRow);
    const ParsedIdentityInfo idInfo = parseIdentityJsonString(rec.identityJson, rec.photoKey);
    const std::string fileName = hasFpRow && !fpRow.fileName.empty() ? fpRow.fileName : idInfo.fileName;
    const uint64_t fileSize = hasFpRow && fpRow.fileSize > 0u ? fpRow.fileSize : idInfo.fileSize;
    const int64_t mtimeNs = hasFpRow && fpRow.mtimeNs != 0 ? fpRow.mtimeNs : idInfo.mtimeNs;
    const std::string fp = hasFpRow ? fpRow.contentFingerprint : "";
    const int64_t recUpdatedAt = hasFpRow ? std::max(rec.updatedAtMs, fpRow.updatedAtMs) : rec.updatedAtMs;
    const std::string snapshotsJson = serializeActiveSnapshotsForLookupLocked(editsDb, lookupKey);

    bool shouldInsert = true;
    if (!fp.empty()) {
        SqliteStmt chk(editsDb,
            "SELECT MAX(updated_at_ms) FROM displaced_edits WHERE content_fingerprint = ?1;");
        chk.bindText(1, fp);
        if (chk.stepRow(editsDb) && !chk.colIsNull(0) && chk.colInt64(0) > recUpdatedAt) {
            shouldInsert = false;
        } else {
            SqliteStmt delDup(editsDb,
                "DELETE FROM displaced_edits WHERE content_fingerprint = ?1;");
            delDup.bindText(1, fp);
            delDup.stepDone(editsDb);
        }
    }

    if (shouldInsert) {
        SqliteStmt ins(editsDb,
            "INSERT INTO displaced_edits("
            "  photo_key, lookup_key, file_name, file_size, mtime_ns, content_fingerprint, "
            "  platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
            "  updated_at_ms, source_kind, source_note, source_timestamp_ms, "
            "  snapshots_json, displaced_at_ms"
            ") VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16);");
        ins.bindText(1, rec.photoKey);
        ins.bindText(2, lookupKey);
        ins.bindText(3, fileName);
        ins.bindInt64(4, static_cast<int64_t>(fileSize));
        ins.bindInt64(5, mtimeNs);
        ins.bindText(6, fp);
        ins.bindText(7, rec.platformKind);
        ins.bindText(8, rec.identityJson);
        ins.bindText(9, rec.canonicalStateJson);
        ins.bindText(10, rec.unknownSlicesJson);
        ins.bindInt64(11, recUpdatedAt);
        ins.bindText(12, rec.sourceKind);
        ins.bindText(13, rec.sourceNote);
        ins.bindInt64(14, rec.sourceTimestampMs);
        ins.bindText(15, snapshotsJson);
        ins.bindInt64(16, nowMs);
        ins.stepDone(editsDb);

        execSql(editsDb,
            "DELETE FROM displaced_edits WHERE displaced_id NOT IN ("
            "  SELECT displaced_id FROM displaced_edits "
            "  ORDER BY displaced_at_ms DESC, displaced_id DESC LIMIT 500"
            ");");
    }

    if (moveSnapshotsOut) {
        SqliteStmt delSnaps(editsDb, "DELETE FROM edit_snapshots WHERE lookup_key = ?1;");
        delSnaps.bindText(1, lookupKey);
        delSnaps.stepDone(editsDb);
    }
}

// 克隆候选记录名下的有效命名快照到目标照片（同名同 rendition 已存在时不重复复制）。
inline int copySnapshotsToPhotoInTxLocked(
    sqlite3* editsDb,
    const IdentityCandidate& src,
    const std::string& dstPhotoKey,
    const std::string& dstLookupKey,
    const PresetCallbacks& callbacks = {}) {
    if (!src.fromDisplaced && src.lookupKey == dstLookupKey) {
        return 0;
    }

    struct RawSnapItem {
        std::string rendition;
        std::string name;
        int64_t schemaVer = 25;
        std::string payloadJson;
        int64_t createdAt = 0;
        int64_t updatedAt = 0;
    };
    std::vector<RawSnapItem> srcItems;
    if (!src.fromDisplaced) {
        SqliteStmt st(editsDb,
            "SELECT rendition, name, schema_version, payload_json, created_at, updated_at "
            "FROM edit_snapshots WHERE lookup_key = ?1 AND is_unusable = 0 "
            "ORDER BY created_at ASC, snapshot_id ASC;");
        st.bindText(1, src.lookupKey);
        while (st.stepRow(editsDb)) {
            srcItems.push_back(RawSnapItem{
                st.colText(0), st.colText(1), st.colInt64(2),
                st.colText(3), st.colInt64(4), st.colInt64(5),
            });
        }
    } else if (!src.displacedSnapshotsJson.empty() && src.displacedSnapshotsJson != "[]") {
        try {
            const Json arr = Json::parse(src.displacedSnapshotsJson);
            if (arr.is_array()) {
                for (const auto& el : arr) {
                    if (!el.is_object()) continue;
                    srcItems.push_back(RawSnapItem{
                        el.value("rendition", "sdr"),
                        el.value("name", ""),
                        el.value("schema_version", int64_t(25)),
                        el.value("payload_json", "{}"),
                        el.value("created_at", int64_t(0)),
                        el.value("updated_at", int64_t(0)),
                    });
                }
            }
        } catch (...) {
        }
    }
    if (srcItems.empty()) {
        return 0;
    }

    std::unordered_set<std::string> existingNames;
    {
        SqliteStmt exSt(editsDb,
            "SELECT rendition, name FROM edit_snapshots WHERE lookup_key = ?1 AND is_unusable = 0;");
        exSt.bindText(1, dstLookupKey);
        while (exSt.stepRow(editsDb)) {
            existingNames.insert(exSt.colText(0) + "\n" + exSt.colText(1));
        }
    }

    auto idExists = [&](const std::string& cand) -> bool {
        SqliteStmt idSt(editsDb, "SELECT 1 FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
        idSt.bindText(1, cand);
        return idSt.stepRow(editsDb);
    };

    SqliteStmt insSt(editsDb,
        "INSERT INTO edit_snapshots("
        "  snapshot_id, photo_key, lookup_key, rendition, name, schema_version, "
        "  payload_json, created_at, updated_at, is_unusable, raw_unusable_blob"
        ") VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, 0, NULL);");

    int copied = 0;
    for (const auto& item : srcItems) {
        if (item.name.empty() || (item.rendition != "sdr" && item.rendition != "hdr")) {
            continue;
        }
        const std::string dedupKey = item.rendition + "\n" + item.name;
        if (!existingNames.insert(dedupKey).second) {
            continue;
        }
        const std::string newSid = allocateUniqueStoreUuid(
            callbacks, idExists, "Failed to allocate unique snapshot UUID");
        insSt.reset();
        insSt.bindText(1, newSid);
        insSt.bindText(2, dstPhotoKey);
        insSt.bindText(3, dstLookupKey);
        insSt.bindText(4, item.rendition);
        insSt.bindText(5, item.name);
        insSt.bindInt64(6, item.schemaVer);
        insSt.bindText(7, item.payloadJson);
        insSt.bindInt64(8, item.createdAt);
        insSt.bindInt64(9, item.updatedAt);
        insSt.stepDone(editsDb);
        ++copied;
    }
    return copied;
}

// 严格按两条规则排候选：1) updated_at_ms 降序（新的在前）；2) photo_key 字典序升序。
inline void sortIdentityCandidates(std::vector<IdentityCandidate>& cands) {
    std::sort(cands.begin(), cands.end(), [](const IdentityCandidate& a, const IdentityCandidate& b) {
        if (a.updatedAtMs != b.updatedAtMs) {
            return a.updatedAtMs > b.updatedAtMs;
        }
        if (a.photoKey != b.photoKey) {
            return a.photoKey < b.photoKey;
        }
        if (a.fromDisplaced != b.fromDisplaced) {
            return !a.fromDisplaced;
        }
        return a.displacedId > b.displacedId;
    });
}

inline IdentityCandidate readCandidateFromJoinedStmt(SqliteStmt& st) {
    IdentityCandidate c;
    c.fromDisplaced = false;
    c.photoKey = st.colText(0);
    c.lookupKey = st.colText(1);
    c.fileName = st.colText(2);
    c.fileSize = static_cast<uint64_t>(std::max<int64_t>(0, st.colInt64(3)));
    c.mtimeNs = st.colInt64(4);
    c.contentFingerprint = st.colText(5);
    const int64_t fpUpdatedAt = st.colInt64(6);
    const bool hasRec = !st.colIsNull(7) && st.colInt(12) == 0 && st.colInt(11) == 0;
    c.hasActiveEdit = hasRec;
    if (hasRec) {
        c.record.photoKey = st.colText(7);
        c.record.platformKind = st.colText(8);
        c.record.identityJson = st.colText(9);
        c.record.canonicalStateJson = st.colText(10);
        c.record.unknownSlicesJson = st.colText(13);
        c.record.updatedAtMs = st.colInt64(14);
        c.record.sourceKind = st.colIsNull(15) ? "user" : st.colText(15);
        c.record.sourceNote = st.colIsNull(16) ? "" : st.colText(16);
        c.record.sourceTimestampMs = st.colIsNull(17) ? 0 : st.colInt64(17);
        c.updatedAtMs = std::max(fpUpdatedAt, c.record.updatedAtMs);
    } else {
        c.updatedAtMs = fpUpdatedAt;
    }
    return c;
}

// 找候选只取判断要用的列（两张表的路径、名字、大小、时间、指纹、修改时间），不取编辑正文、蒙版和快照正文。
inline void readLightCandidates(
    sqlite3* editsDb,
    const std::string& whereSql,
    const std::function<void(SqliteStmt&)>& bind,
    std::vector<IdentityCandidate>& out) {
    {
        const std::string sql =
            "SELECT photo_key, lookup_key, file_name, file_size, mtime_ns, content_fingerprint, updated_at_ms "
            "FROM edit_fingerprints WHERE " + whereSql + ";";
        SqliteStmt st(editsDb, sql.c_str());
        bind(st);
        while (st.stepRow(editsDb)) {
            IdentityCandidate c;
            c.photoKey = st.colText(0);
            c.lookupKey = st.colText(1);
            c.fileName = st.colText(2);
            c.fileSize = static_cast<uint64_t>(std::max<int64_t>(0, st.colInt64(3)));
            c.mtimeNs = st.colInt64(4);
            c.contentFingerprint = st.colText(5);
            c.updatedAtMs = st.colInt64(6);
            out.push_back(std::move(c));
        }
    }
    {
        const std::string sql =
            "SELECT displaced_id, photo_key, lookup_key, file_name, file_size, mtime_ns, content_fingerprint, "
            "updated_at_ms FROM displaced_edits WHERE " + whereSql + ";";
        SqliteStmt st(editsDb, sql.c_str());
        bind(st);
        while (st.stepRow(editsDb)) {
            IdentityCandidate c;
            c.fromDisplaced = true;
            c.displacedId = st.colInt64(0);
            c.hasActiveEdit = true;
            c.photoKey = st.colText(1);
            c.lookupKey = st.colText(2);
            c.fileName = st.colText(3);
            c.fileSize = static_cast<uint64_t>(std::max<int64_t>(0, st.colInt64(4)));
            c.mtimeNs = st.colInt64(5);
            c.contentFingerprint = st.colText(6);
            c.updatedAtMs = st.colInt64(7);
            out.push_back(std::move(c));
        }
    }
}

inline bool sameSizeCandidateExistsLocked(sqlite3* editsDb, uint64_t targetSize) {
    SqliteStmt st(editsDb,
        "SELECT EXISTS(SELECT 1 FROM edit_fingerprints WHERE file_size = ?1) "
        "OR EXISTS(SELECT 1 FROM displaced_edits WHERE file_size = ?1);");
    st.bindInt64(1, static_cast<int64_t>(targetSize));
    return st.stepRow(editsDb) && st.colInt(0) != 0;
}

// 同大小、还没有指纹的候选（规则 4 按名字、大小、时间接回用）。
inline std::vector<IdentityCandidate> queryUnfingerprintedSameSizeLocked(sqlite3* editsDb, uint64_t targetSize) {
    std::vector<IdentityCandidate> out;
    readLightCandidates(editsDb, "file_size = ?1 AND content_fingerprint = ''",
        [&](SqliteStmt& st) { st.bindInt64(1, static_cast<int64_t>(targetSize)); }, out);
    return out;
}

// 指纹相同的候选（指纹里含文件大小，相同即同大小）。
inline std::vector<IdentityCandidate> queryFingerprintMatchesLocked(sqlite3* editsDb, const std::string& fingerprintHex) {
    std::vector<IdentityCandidate> out;
    if (fingerprintHex.empty()) {
        return out;
    }
    readLightCandidates(editsDb, "content_fingerprint != '' AND content_fingerprint = ?1",
        [&](SqliteStmt& st) { st.bindText(1, fingerprintHex); }, out);
    return out;
}

// 只为入选的少数候选补上“有没有编辑”和编辑的修改时间（不取正文）。
inline void fillCandidateActiveEditLocked(sqlite3* editsDb, IdentityCandidate& c) {
    if (c.fromDisplaced) {
        return;
    }
    SqliteStmt st(editsDb,
        "SELECT updated_at_ms, deleted_tombstone, is_unusable FROM edit_records WHERE lookup_key = ?1 LIMIT 1;");
    st.bindText(1, c.lookupKey);
    c.hasActiveEdit = st.stepRow(editsDb) && st.colInt(1) == 0 && st.colInt(2) == 0;
    if (c.hasActiveEdit) {
        c.updatedAtMs = std::max(c.updatedAtMs, st.colInt64(0));
    }
}

// 确定了用哪一条，再按它的键取正文（编辑记录，或被顶替归档的编辑与快照）。
inline void loadCandidateBodyLocked(sqlite3* editsDb, IdentityCandidate& c) {
    if (c.fromDisplaced) {
        SqliteStmt st(editsDb,
            "SELECT platform_kind, identity_json, canonical_state_json, unknown_slices_json, updated_at_ms, "
            "source_kind, source_note, source_timestamp_ms, snapshots_json "
            "FROM displaced_edits WHERE displaced_id = ?1;");
        st.bindInt64(1, c.displacedId);
        if (st.stepRow(editsDb)) {
            c.record.photoKey = c.photoKey;
            c.record.platformKind = st.colText(0);
            c.record.identityJson = st.colText(1);
            c.record.canonicalStateJson = st.colText(2);
            c.record.unknownSlicesJson = st.colText(3);
            c.record.updatedAtMs = st.colInt64(4);
            c.record.sourceKind = st.colText(5);
            c.record.sourceNote = st.colText(6);
            c.record.sourceTimestampMs = st.colInt64(7);
            c.displacedSnapshotsJson = st.colText(8);
        }
        return;
    }
    if (!c.hasActiveEdit) {
        return;
    }
    // 候选按 lookup_key 关联编辑记录，所以这里固定按 lookup_key 取（winMode 分支即按 lookup_key 查）。
    EditRecordEntry rec;
    if (selectActiveEditRecordLocked(editsDb, c.lookupKey, /*winMode=*/true, rec) && !rec.isUnusable) {
        c.record = std::move(rec);
    } else {
        c.hasActiveEdit = false;
    }
}

// 查询同指纹、且 updated_at_ms 严格大于当前行的其他位置行（用于检测搬走改过/重置后又搬回原位）。
inline std::vector<IdentityCandidate> queryNewerSameFingerprintRowsLocked(
    sqlite3* editsDb,
    const std::string& fingerprintHex,
    int64_t minExclusiveUpdatedAtMs,
    const std::string& excludeLookupKey) {
    std::vector<IdentityCandidate> out;
    if (fingerprintHex.empty()) {
        return out;
    }
    SqliteStmt st(editsDb,
        "SELECT f.photo_key, f.lookup_key, f.file_name, f.file_size, f.mtime_ns, "
        "f.content_fingerprint, f.updated_at_ms, "
        "r.photo_key, r.platform_kind, r.identity_json, r.canonical_state_json, "
        "r.is_unusable, r.deleted_tombstone, r.unknown_slices_json, r.updated_at_ms, "
        "r.source_kind, r.source_note, r.source_timestamp_ms "
        "FROM edit_fingerprints f "
        "LEFT JOIN edit_records r ON r.lookup_key = f.lookup_key "
        "WHERE f.content_fingerprint != '' AND f.content_fingerprint = ?1 "
        "AND f.lookup_key != ?2;");
    st.bindText(1, fingerprintHex);
    st.bindText(2, excludeLookupKey);
    while (st.stepRow(editsDb)) {
        IdentityCandidate c = readCandidateFromJoinedStmt(st);
        if (c.updatedAtMs > minExclusiveUpdatedAtMs) {
            out.push_back(std::move(c));
        }
    }
    sortIdentityCandidates(out);
    return out;
}

inline int64_t maxKnownUpdatedAtForFingerprintLocked(
    sqlite3* editsDb,
    const std::string& fingerprintHex) {
    if (fingerprintHex.empty()) {
        return 0;
    }
    int64_t best = 0;
    {
        SqliteStmt st(editsDb,
            "SELECT MAX(updated_at_ms) FROM edit_fingerprints "
            "WHERE content_fingerprint != '' AND content_fingerprint = ?1;");
        st.bindText(1, fingerprintHex);
        if (st.stepRow(editsDb) && !st.colIsNull(0)) {
            best = std::max(best, st.colInt64(0));
        }
    }
    {
        SqliteStmt st(editsDb,
            "SELECT MAX(updated_at_ms) FROM displaced_edits "
            "WHERE content_fingerprint != '' AND content_fingerprint = ?1;");
        st.bindText(1, fingerprintHex);
        if (st.stepRow(editsDb) && !st.colIsNull(0)) {
            best = std::max(best, st.colInt64(0));
        }
    }
    return best;
}

}  // namespace sony2fuji::store
