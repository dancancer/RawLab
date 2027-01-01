#include "domain/store/edit_store_sqlite_internal.h"
#include "base/sha256.h"
#include "domain/store/edit_store_identity_sql.h"

#include <algorithm>
#include <cstdio>
#include <optional>
#include <utility>

namespace sony2fuji {
namespace store {

using platform::ScopedFileLock;
using platform::StoreError;

bool isValidEditSourceKind(const std::string& sourceKind) {
    return sourceKind == "user" ||
           sourceKind == "agent_mcp" ||
           sourceKind == "agent_cli" ||
           sourceKind == "agent_assistant";
}

size_t countUtf8Codepoints(const std::string& s) {
    size_t count = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

EditProvenance parseAndValidateEditProvenance(
    const Json& obj,
    const EditProvenance& defaults) {
    EditProvenance out = defaults;
    if (!isValidEditSourceKind(out.sourceKind)) {
        out.sourceKind = "user";
    }
    if (out.sourceTimestampMs < 0) {
        out.sourceTimestampMs = 0;
    }

    const Json* nestedProv = nullptr;
    if (obj.contains("provenance") && !obj.at("provenance").is_null()) {
        if (!obj.at("provenance").is_object()) {
            throw StoreError(2, "invalid_argument", "provenance must be a JSON object");
        }
        nestedProv = &obj.at("provenance");
    }

    auto readOptionalString = [&](const char* key, std::optional<std::string>& outVal) {
        std::optional<std::string> topVal;
        std::optional<std::string> subVal;
        if (obj.contains(key) && !obj.at(key).is_null()) {
            if (!obj.at(key).is_string()) {
                throw StoreError(2, "invalid_argument", std::string(key) + " must be a string");
            }
            topVal = obj.at(key).get<std::string>();
        }
        if (nestedProv && nestedProv->contains(key) && !nestedProv->at(key).is_null()) {
            if (!nestedProv->at(key).is_string()) {
                throw StoreError(2, "invalid_argument", std::string("provenance.") + key + " must be a string");
            }
            subVal = nestedProv->at(key).get<std::string>();
        }
        if (topVal.has_value() && subVal.has_value() && *topVal != *subVal) {
            throw StoreError(2, "invalid_argument", std::string("Conflicting top-level and provenance.") + key);
        }
        outVal = topVal.has_value() ? topVal : subVal;
    };

    std::optional<std::string> kindOpt;
    readOptionalString("source_kind", kindOpt);
    if (kindOpt.has_value()) {
        if (!isValidEditSourceKind(*kindOpt)) {
            throw StoreError(2, "invalid_argument",
                "source_kind must be one of 'user', 'agent_mcp', 'agent_cli', 'agent_assistant'");
        }
        out.sourceKind = *kindOpt;
    }

    std::optional<std::string> noteOpt;
    readOptionalString("source_note", noteOpt);
    if (noteOpt.has_value()) {
        if (noteOpt->find('\0') != std::string::npos || !isValidUtf8Strict(*noteOpt)) {
            throw StoreError(2, "invalid_argument", "source_note must be valid UTF-8 without NUL bytes");
        }
        if (countUtf8Codepoints(*noteOpt) > 512) {
            throw StoreError(2, "invalid_argument", "source_note must not exceed 512 Unicode characters");
        }
        out.sourceNote = *noteOpt;
    }

    std::optional<int64_t> topTs;
    std::optional<int64_t> subTs;
    if (obj.contains("source_timestamp_ms") && !obj.at("source_timestamp_ms").is_null()) {
        int64_t v = 0;
        if (!isStrictIntJson(obj.at("source_timestamp_ms"), v) || v < 0) {
            throw StoreError(2, "invalid_argument", "source_timestamp_ms must be a non-negative integer");
        }
        topTs = v;
    }
    if (nestedProv && nestedProv->contains("source_timestamp_ms") && !nestedProv->at("source_timestamp_ms").is_null()) {
        int64_t v = 0;
        if (!isStrictIntJson(nestedProv->at("source_timestamp_ms"), v) || v < 0) {
            throw StoreError(2, "invalid_argument", "provenance.source_timestamp_ms must be a non-negative integer");
        }
        subTs = v;
    }
    if (topTs.has_value() && subTs.has_value() && *topTs != *subTs) {
        throw StoreError(2, "invalid_argument", "Conflicting top-level and provenance.source_timestamp_ms");
    }
    if (topTs.has_value()) {
        out.sourceTimestampMs = *topTs;
    } else if (subTs.has_value()) {
        out.sourceTimestampMs = *subTs;
    }

    return out;
}

std::string allocateUniqueStoreUuid(
    const PresetCallbacks& callbacks,
    const std::function<bool(const std::string&)>& idExists,
    const char* errMsg) {
    for (int attempt = 0; attempt < 16; ++attempt) {
        const std::string cand = callbacks.generateUuid
            ? callbacks.generateUuid()
            : platform::generateUuidV4Lowercase();
        if (isCanonicalUuidLower(cand) && !idExists(cand)) {
            return cand;
        }
    }
    throw StoreError(6, "output_io_error", errMsg);
}

namespace {

void closeDbHandleQuietly(sqlite3*& db) {
    if (db) {
        sqlite3_close_v2(db);
        db = nullptr;
    }
}

void recordOpenFileIdentity(
    const std::filesystem::path& dbPath,
    uint64_t& dev,
    uint64_t& ino,
    bool& idValid) {
    const OpenFileIdentity id = readFileDeviceInode(dbPath);
    dev = id.dev;
    ino = id.ino;
    idValid = id.valid;
}

void writePendingRecoveryNoticeInDb(
    sqlite3* editsDb,
    bool restoredFromBackup,
    const std::string& backupDate,
    const std::string& quarantinedFile) {
    const Json payload = {
        {"recovered_from_backup", restoredFromBackup},
        {"backup_date", restoredFromBackup ? backupDate : ""},
        {"quarantined_file", quarantinedFile},
    };
    SqliteTx tx(editsDb);
    setMetaValue(editsDb, kPendingRecoveryNoticeMetaKey, dumpCompactJson(payload));
    tx.commit();
}

void createEditsSchemaAndCheckColumns(
    sqlite3* editsDb,
    bool& outUpgradedFromV1,
    bool& outUpgradedColumns) {
    execSql(editsDb,
        "CREATE TABLE IF NOT EXISTS store_meta ("
        "  key TEXT PRIMARY KEY,"
        "  value TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS edit_records ("
        "  photo_key TEXT PRIMARY KEY,"
        "  lookup_key TEXT NOT NULL,"
        "  platform_kind TEXT NOT NULL,"
        "  identity_json TEXT NOT NULL DEFAULT '{}',"
        "  canonical_state_json TEXT NOT NULL DEFAULT '{}',"
        "  unknown_slices_json TEXT NOT NULL DEFAULT '{}',"
        "  raw_unusable_blob TEXT,"
        "  is_unusable INTEGER NOT NULL DEFAULT 0,"
        "  deleted_tombstone INTEGER NOT NULL DEFAULT 0,"
        "  updated_at_ms INTEGER NOT NULL DEFAULT 0,"
        "  source_kind TEXT NOT NULL DEFAULT 'user',"
        "  source_note TEXT NOT NULL DEFAULT '',"
        "  source_timestamp_ms INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_edit_records_lookup ON edit_records(lookup_key);"
        "CREATE TABLE IF NOT EXISTS processing_migrations ("
        "  photo_key TEXT PRIMARY KEY,"
        "  lookup_key TEXT NOT NULL,"
        "  migration_json TEXT NOT NULL"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_processing_migrations_lookup ON processing_migrations(lookup_key);"
        "CREATE TABLE IF NOT EXISTS edit_snapshots ("
        "  snapshot_id TEXT PRIMARY KEY,"
        "  photo_key TEXT NOT NULL,"
        "  lookup_key TEXT NOT NULL,"
        "  rendition TEXT NOT NULL CHECK (rendition IN ('sdr', 'hdr')),"
        "  name TEXT NOT NULL,"
        "  schema_version INTEGER NOT NULL,"
        "  payload_json TEXT NOT NULL,"
        "  created_at INTEGER NOT NULL,"
        "  updated_at INTEGER NOT NULL,"
        "  is_unusable INTEGER NOT NULL DEFAULT 0,"
        "  raw_unusable_blob TEXT"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_edit_snapshots_photo_rendition "
        "  ON edit_snapshots(lookup_key, rendition, created_at ASC, snapshot_id ASC);"
        "CREATE UNIQUE INDEX IF NOT EXISTS idx_edit_snapshots_unique_name "
        "  ON edit_snapshots(lookup_key, rendition, name) "
        "  WHERE is_unusable = 0;");

    const std::string prevSchemaVer = getMetaValue(editsDb, "schema_version");
    outUpgradedFromV1 = (prevSchemaVer == "1");
    outUpgradedColumns = false;
    {
        SqliteStmt stCols(editsDb, "PRAGMA table_info(edit_records);");
        bool hasKind = false;
        bool hasNote = false;
        bool hasTs = false;
        while (stCols.stepRow(editsDb)) {
            const std::string colName = stCols.colText(1);
            if (colName == "source_kind") hasKind = true;
            else if (colName == "source_note") hasNote = true;
            else if (colName == "source_timestamp_ms") hasTs = true;
        }
        if (!hasKind) {
            execSql(editsDb, "ALTER TABLE edit_records ADD COLUMN source_kind TEXT NOT NULL DEFAULT 'user';");
            outUpgradedColumns = true;
        }
        if (!hasNote) {
            execSql(editsDb, "ALTER TABLE edit_records ADD COLUMN source_note TEXT NOT NULL DEFAULT '';");
            outUpgradedColumns = true;
        }
        if (!hasTs) {
            execSql(editsDb, "ALTER TABLE edit_records ADD COLUMN source_timestamp_ms INTEGER NOT NULL DEFAULT 0;");
            outUpgradedColumns = true;
        }
    }
    if (prevSchemaVer.empty() || prevSchemaVer == "1") {
        setMetaValue(editsDb, "schema_version", "2");
    }
    if (getMetaValue(editsDb, "notify_seq").empty()) {
        setMetaValue(editsDb, "notify_seq", "0");
    }
    createIdentityTablesSql(editsDb);
}

}

std::unique_ptr<EditStoreSqlite> EditStoreSqlite::open(
    const std::filesystem::path& dataDir,
    StorePlatform platform) {
    auto store = std::unique_ptr<EditStoreSqlite>(new EditStoreSqlite(dataDir, platform));
    {
        std::lock_guard<std::mutex> lk(store->editsMutex_);
        ScopedFileLock fileLock(store->editsLockPath_);
        store->ensureEditsOpenLocked(true);
    }
    {
        std::lock_guard<std::mutex> lk(store->presetsMutex_);
        ScopedFileLock fileLock(store->presetsLockPath_);
        store->ensurePresetsOpenLocked(true);
    }
    return store;
}

std::unique_ptr<EditStoreSqlite> EditStoreSqlite::openEditsOnly(
    const std::filesystem::path& dataDir,
    StorePlatform platform) {
    auto store = std::unique_ptr<EditStoreSqlite>(new EditStoreSqlite(dataDir, platform));
    store->noCkptOnClose_ = true;
    std::lock_guard<std::mutex> lk(store->editsMutex_);
    ScopedFileLock fileLock(store->editsLockPath_);
    store->ensureEditsOpenLocked(true);
    return store;
}

std::unique_ptr<EditStoreSqlite> EditStoreSqlite::openPresetsOnly(
    const std::filesystem::path& dataDir,
    StorePlatform platform) {
    auto store = std::unique_ptr<EditStoreSqlite>(new EditStoreSqlite(dataDir, platform));
    store->noCkptOnClose_ = true;
    std::lock_guard<std::mutex> lk(store->presetsMutex_);
    ScopedFileLock fileLock(store->presetsLockPath_);
    store->ensurePresetsOpenLocked(true);
    return store;
}

EditStoreSqlite::EditStoreSqlite(std::filesystem::path dataDir, StorePlatform platform)
    : dataDir_(std::move(dataDir)), platform_(platform), linuxLegacyTimeCompat_(defaultLinuxLegacyTimeCompat()) {
#if defined(_WIN32)
    const char* editsLockName = "edits.json.lock";
    const char* presetsLockName = "presets.json.lock";
#else
    const char* editsLockName = ".edits.lock";
    const char* presetsLockName = ".presets.lock";
#endif
    editsDbPath_ = platform::resolveControlledSubpath(dataDir_, "Edits", "edits.db");
    editsLockPath_ = platform::resolveControlledSubpath(dataDir_, "Edits", editsLockName);
    editsNotifyPath_ = platform::resolveControlledSubpath(dataDir_, "Edits", ".edits.notify");
    editsJsonPath_ = platform::resolveControlledSubpath(dataDir_, "Edits", "edits.json");
    editsPropsPath_ = platform::resolveControlledSubpath(dataDir_, "Edits", "edits.properties");

    presetsDbPath_ = platform::resolveControlledSubpath(dataDir_, "Presets", "presets.db");
    presetsLockPath_ = platform::resolveControlledSubpath(dataDir_, "Presets", presetsLockName);
    presetsNotifyPath_ = platform::resolveControlledSubpath(dataDir_, "Presets", ".presets.notify");
    presetsJsonPath_ = platform::resolveControlledSubpath(dataDir_, "Presets", "presets.json");
}

EditStoreSqlite::~EditStoreSqlite() {
    auto closeDbWithLock = [&](std::mutex& mtx, sqlite3*& dbHandle, const std::filesystem::path& lockPath, const std::filesystem::path& dbPath) {
        std::lock_guard<std::mutex> lk(mtx);
        if (!dbHandle) return;
        std::optional<ScopedFileLock> fileLock;
        try {
            if (!lockPath.empty() && !dbPath.empty()) {
                std::error_code ec;
                const auto parent = dbPath.parent_path();
                const auto parentSt = std::filesystem::symlink_status(parent, ec);
                if (!ec && std::filesystem::exists(parentSt) && !std::filesystem::is_symlink(parentSt) &&
                    std::filesystem::is_directory(parentSt)) {
                    fileLock.emplace(lockPath);
                }
            }
        } catch (...) {
            fileLock.reset();
        }
        sqlite3_close_v2(dbHandle);
        dbHandle = nullptr;
    };
    closeDbWithLock(editsMutex_, editsDb_, editsLockPath_, editsDbPath_);
    closeDbWithLock(presetsMutex_, presetsDb_, presetsLockPath_, presetsDbPath_);
}

std::string EditStoreSqlite::makeLookupKey(const std::string& photoKey, StorePlatform platform, bool forceIgnoreCase) {
    if (forceIgnoreCase || platform == StorePlatform::Windows) {
        return asciiLower(photoKey);
    }
    return photoKey;
}

void EditStoreSqlite::validateEditsControlledPathsLocked() const {
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.db");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.db-wal");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.db-shm");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.db-journal");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", ".edits.notify");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.json");
    (void)platform::resolveControlledSubpath(dataDir_, "Edits", "edits.properties");
}

void EditStoreSqlite::validatePresetsControlledPathsLocked() const {
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", "presets.db");
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", "presets.db-wal");
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", "presets.db-shm");
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", "presets.db-journal");
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", ".presets.notify");
    (void)platform::resolveControlledSubpath(dataDir_, "Presets", "presets.json");
}

void EditStoreSqlite::quarantineDbFilesLocked(
    const std::filesystem::path& dbPath,
    sqlite3*& dbHandle,
    std::string& outQuarantinedName) {
    quarantineCorruptDbFiles(dbPath, dbHandle, outQuarantinedName);
}

std::optional<EditStoreSqlite::CorruptRecoveryOutcome> EditStoreSqlite::recoverCorruptDbLocked(
    const std::filesystem::path& dbPath,
    const std::filesystem::path& notifyPath,
    sqlite3*& dbHandle,
    StoreDomain domain,
    std::string& outQuarantinedName,
    bool missingFileOnly) {
    // 顺序：先从完好备份做出校验通过的临时文件 -> 再清理旧文件（或隔离坏库）-> 最后把临时文件换上。
    PreparedBackupRestore prep = prepareDatabaseRestoreFromBackup(dbPath, notifyPath, domain);
    struct TempGuard {
        std::filesystem::path path;
        ~TempGuard() { cleanupPreparedBackupTemp(path); }
    } tmpGuard{prep.stagedTmpPath};

    if (prep.outcome == BackupPrepareOutcome::FailedIo) {
        throw StoreError(6, "output_io_error", "Cannot prepare backup restore: " + prep.diagnostic);
    }
    if (missingFileOnly && prep.outcome == BackupPrepareOutcome::NoUsableBackup) return std::nullopt;
    if (missingFileOnly) removeOrphanSidecarsOrThrow(dbPath);
    else quarantineDbFilesLocked(dbPath, dbHandle, outQuarantinedName);

    CorruptRecoveryOutcome out;
    out.quarantinedFile = missingFileOnly ? std::string() : outQuarantinedName;
    if (prep.outcome == BackupPrepareOutcome::Prepared) {
        std::string commitErr;
        if (!commitPreparedBackupRestore(prep.stagedTmpPath, dbPath, notifyPath, prep.newNotifySeq, commitErr)) {
            throw StoreError(6, "output_io_error", "Cannot install prepared backup: " + commitErr);
        }
        tmpGuard.path.clear();
        out.restoredFromBackup = true;
        out.backupDate = prep.backupDate;
        out.backupPath = prep.backupPath;
    }
    return out;
}

void EditStoreSqlite::reconcileExternalJsonAfterBackupRestoreLocked(
    StoreDomain domain,
    const std::filesystem::path& backupPath) {
    std::error_code ec;
    const auto& jsonPath = (domain == StoreDomain::Edits) ? editsJsonPath_ : presetsJsonPath_;
    sqlite3* db = (domain == StoreDomain::Edits) ? editsDb_ : presetsDb_;
    if (!db || !std::filesystem::exists(jsonPath, ec) || ec) return;
    auto recordCurrentFingerprint = [&]() {
        const std::string rawBytes = platform::readFileBytes(jsonPath, 6, "output_io_error");
        SqliteTx tx(db);
        setMetaValue(db, "bridge_json_sha256", hash::sha256Bytes(rawBytes.data(), rawBytes.size()));
        if (domain == StoreDomain::Edits) {
            uint64_t sz = 0;
            const std::string statSig = readFileStatSignature(jsonPath, sz);
            if (!statSig.empty()) setMetaValue(db, "bridge_json_stat", statSig);
        }
        tx.commit();
    };
    // 只有 JSON 的修改时间明确比所选备份文件新，才把备份后写入文件的改动并回来；否则只同步指纹，绝不拿旧文件盖掉恢复结果。
    std::error_code ecJson, ecBak;
    const auto jsonMtime = std::filesystem::last_write_time(jsonPath, ecJson);
    const auto bakMtime = !backupPath.empty()
        ? std::filesystem::last_write_time(backupPath, ecBak)
        : std::filesystem::file_time_type{};
    const bool jsonIsNewer = !backupPath.empty() && !ecJson && !ecBak && (jsonMtime > bakMtime);
    try {
        if (!jsonIsNewer) { recordCurrentFingerprint(); return; }
        if (domain == StoreDomain::Edits) reconcileExternalEditsJsonLocked(platform_ == StorePlatform::Windows, true);
        else reconcileExternalPresetsJsonLocked();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "RawLab: skipped unreadable %s after backup restore: %s\n",
                     platform::pathToUtf8(jsonPath.filename()).c_str(), e.what());
        try { recordCurrentFingerprint(); } catch (...) {}
    }
}

StoreBackupResult EditStoreSqlite::backupIfDue(const std::string& dateOverride) const noexcept {
    // 独立只读连接备份，不拿 editsMutex_/presetsMutex_，也不拿跨进程文件锁。
    StoreBackupResult result;
    result.edits = backupSqliteDatabaseIfDue(editsDbPath_, StoreDomain::Edits, dateOverride);
    result.presets = backupSqliteDatabaseIfDue(presetsDbPath_, StoreDomain::Presets, dateOverride);
    return result;
}

StoreRecoveryNotice EditStoreSqlite::takeRecoveryNotice() {
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);
    StoreRecoveryNotice out;
    executeWithEditsCorruptRecoveryLocked([&]() {
        const std::string raw = getMetaValue(editsDb_, kPendingRecoveryNoticeMetaKey);
        if (raw.empty()) return;
        {
            SqliteTx tx(editsDb_);
            SqliteStmt del(editsDb_, "DELETE FROM store_meta WHERE key = ?1;");
            del.bindText(1, kPendingRecoveryNoticeMetaKey);
            del.stepDone(editsDb_);
            tx.commit();
        }
        try {
            const Json j = Json::parse(raw);
            if (j.is_object()) {
                out.hasNotice = true;
                out.recoveredFromBackup = j.value("recovered_from_backup", false);
                out.backupDate = j.value("backup_date", std::string());
                out.quarantinedFile = j.value("quarantined_file", std::string());
            }
        } catch (...) {
        }
    });
    return out;
}

void EditStoreSqlite::ensureEditsOpenLocked(bool allowMigrate, const CorruptRecoveryOutcome* externalRecovery) {
    validateEditsControlledPathsLocked();
    closeIfDiskFileReplaced(editsDbPath_, editsDb_, editsDbDev_, editsDbIno_, editsDbIdValid_);
    if (editsDb_) {
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(editsDbPath_.parent_path(), ec);
    if (ec) {
        throw StoreError(6, "output_io_error", "Cannot create Edits directory: " + ec.message());
    }

    bool existedBeforeOpen = std::filesystem::exists(editsDbPath_, ec);
    if (ec) {
        throw StoreError(3, "io_error", "Cannot stat edits.db: " + ec.message());
    }

    std::optional<CorruptRecoveryOutcome> recovery;
    if (externalRecovery) recovery = *externalRecovery;
    if (!existedBeforeOpen && !recovery.has_value()) {
        std::string unusedQuarantine;
        if (auto restored = recoverCorruptDbLocked(
                editsDbPath_, editsNotifyPath_, editsDb_, StoreDomain::Edits, unusedQuarantine, true)) {
            recovery = std::move(*restored);
            existedBeforeOpen = true;
        }
    }

    bool schemaReady = false;
    std::string openErr;
    const DbOpenOutcome openOutcome = openAndValidateStoreDb(
        editsDbPath_, true, noCkptOnClose_, existedBeforeOpen, editsDb_, schemaReady, openErr);
    if (openOutcome == DbOpenOutcome::UnsupportedVersion) throw StoreError(4, "unsupported", openErr);
    if (openOutcome == DbOpenOutcome::FailedIo) throw StoreError(3, "io_error", "Cannot open edits.db: " + openErr);
    if (openOutcome == DbOpenOutcome::Corrupt) {
        recovery = recoverCorruptDbLocked(
            editsDbPath_, editsNotifyPath_, editsDb_, StoreDomain::Edits, lastSummary_.quarantinedEditsPath);
        existedBeforeOpen = recovery->restoredFromBackup;
        if (openAndValidateStoreDb(
                editsDbPath_, true, noCkptOnClose_, existedBeforeOpen, editsDb_, schemaReady, openErr)
            != DbOpenOutcome::Ok) {
            throw StoreError(6, "output_io_error", "Failed to initialize edits.db after quarantine: " + openErr);
        }
    }
    recordOpenFileIdentity(editsDbPath_, editsDbDev_, editsDbIno_, editsDbIdValid_);

    const bool effectiveAllowMigrate = allowMigrate && !(recovery.has_value() && recovery->restoredFromBackup);
    if (!(schemaReady && (!effectiveAllowMigrate || getMetaValue(editsDb_, "legacy_migrated") == "1"))) {
        const uint64_t prevNotifySeq = existedBeforeOpen ? 0u : readNotifyFileSequence(editsNotifyPath_);
        SqliteTx tx(editsDb_);
        bool upgradedFromV1 = false;
        bool upgradedColumns = false;
        createEditsSchemaAndCheckColumns(editsDb_, upgradedFromV1, upgradedColumns);
        if (prevNotifySeq > 0u) {
            setMetaValue(editsDb_, "notify_seq", std::to_string(prevNotifySeq));
        }

        std::optional<uint64_t> migratedSeq;
        if (effectiveAllowMigrate && getMetaValue(editsDb_, "legacy_migrated") != "1") {
            migrateLegacyEditsInTxLocked();
            migratedSeq = bumpNotifySeqInTxLocked(editsDb_);
        } else if (upgradedFromV1 || upgradedColumns || prevNotifySeq > 0u) {
            migratedSeq = bumpNotifySeqInTxLocked(editsDb_);
        }
        tx.commit();
        if (migratedSeq.has_value()) {
            writeNotifyFileLocked(editsNotifyPath_, *migratedSeq);
        }
    }

    if (recovery.has_value()) {
        if (recovery->restoredFromBackup) {
            reconcileExternalJsonAfterBackupRestoreLocked(StoreDomain::Edits, recovery->backupPath);
        }
        writePendingRecoveryNoticeInDb(
            editsDb_, recovery->restoredFromBackup, recovery->backupDate, recovery->quarantinedFile);
    }
}

void EditStoreSqlite::ensurePresetsOpenLocked(bool allowMigrate, const CorruptRecoveryOutcome* externalRecovery) {
    validatePresetsControlledPathsLocked();
    closeIfDiskFileReplaced(presetsDbPath_, presetsDb_, presetsDbDev_, presetsDbIno_, presetsDbIdValid_);
    if (presetsDb_) {
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(presetsDbPath_.parent_path(), ec);
    if (ec) {
        throw StoreError(6, "output_io_error", "Cannot create Presets directory: " + ec.message());
    }

    bool existedBeforeOpen = std::filesystem::exists(presetsDbPath_, ec);
    if (ec) {
        throw StoreError(3, "io_error", "Cannot stat presets.db: " + ec.message());
    }

    std::optional<CorruptRecoveryOutcome> recovery;
    if (externalRecovery) recovery = *externalRecovery;
    if (!existedBeforeOpen && !recovery.has_value()) {
        std::string unusedQuarantine;
        if (auto restored = recoverCorruptDbLocked(
                presetsDbPath_, presetsNotifyPath_, presetsDb_, StoreDomain::Presets, unusedQuarantine, true)) {
            recovery = std::move(*restored);
            existedBeforeOpen = true;
        }
    }

    bool schemaReady = false;
    std::string openErr;
    const DbOpenOutcome openOutcome = openAndValidateStoreDb(
        presetsDbPath_, false, noCkptOnClose_, existedBeforeOpen, presetsDb_, schemaReady, openErr);
    if (openOutcome == DbOpenOutcome::UnsupportedVersion) throw StoreError(4, "unsupported", openErr);
    if (openOutcome == DbOpenOutcome::FailedIo) throw StoreError(3, "io_error", "Cannot open presets.db: " + openErr);
    if (openOutcome == DbOpenOutcome::Corrupt) {
        recovery = recoverCorruptDbLocked(
            presetsDbPath_, presetsNotifyPath_, presetsDb_, StoreDomain::Presets, lastSummary_.quarantinedPresetsPath);
        existedBeforeOpen = recovery->restoredFromBackup;
        if (openAndValidateStoreDb(
                presetsDbPath_, false, noCkptOnClose_, existedBeforeOpen, presetsDb_, schemaReady, openErr)
            != DbOpenOutcome::Ok) {
            throw StoreError(6, "output_io_error", "Failed to initialize presets.db after quarantine: " + openErr);
        }
    }
    recordOpenFileIdentity(presetsDbPath_, presetsDbDev_, presetsDbIno_, presetsDbIdValid_);

    const bool effectiveAllowMigrate = allowMigrate && !(recovery.has_value() && recovery->restoredFromBackup);
    if (!(schemaReady && (!effectiveAllowMigrate || getMetaValue(presetsDb_, "legacy_migrated") == "1"))) {
        const uint64_t prevNotifySeq = existedBeforeOpen ? 0u : readNotifyFileSequence(presetsNotifyPath_);
        SqliteTx tx(presetsDb_);
        execSql(presetsDb_,
            "CREATE TABLE IF NOT EXISTS store_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS presets ("
            "  id TEXT PRIMARY KEY, name TEXT NOT NULL, created_at INTEGER NOT NULL,"
            "  updated_at INTEGER NOT NULL, payload_json TEXT NOT NULL,"
            "  is_unusable INTEGER NOT NULL DEFAULT 0, raw_unusable_json TEXT);"
            "CREATE INDEX IF NOT EXISTS idx_presets_name ON presets(name);"
            "CREATE INDEX IF NOT EXISTS idx_presets_unusable_name ON presets(is_unusable, name);"
            "CREATE TABLE IF NOT EXISTS retired_preset_ids (id TEXT PRIMARY KEY);");

        if (getMetaValue(presetsDb_, "registry_version").empty()) setMetaValue(presetsDb_, "registry_version", "1");
        if (getMetaValue(presetsDb_, "notify_seq").empty()) setMetaValue(presetsDb_, "notify_seq", "0");
        if (prevNotifySeq > 0u) setMetaValue(presetsDb_, "notify_seq", std::to_string(prevNotifySeq));

        std::optional<uint64_t> migratedSeq;
        if (effectiveAllowMigrate && getMetaValue(presetsDb_, "legacy_migrated") != "1") {
            migrateLegacyPresetsInTxLocked();
            migratedSeq = bumpNotifySeqInTxLocked(presetsDb_);
        } else if (prevNotifySeq > 0u) {
            migratedSeq = bumpNotifySeqInTxLocked(presetsDb_);
        }
        tx.commit();
        if (migratedSeq.has_value()) {
            writeNotifyFileLocked(presetsNotifyPath_, *migratedSeq);
        }
    }

    if (recovery.has_value() && recovery->restoredFromBackup) {
        reconcileExternalJsonAfterBackupRestoreLocked(StoreDomain::Presets, recovery->backupPath);
    }
}

uint64_t EditStoreSqlite::bumpNotifySeqInTxLocked(sqlite3* db) {
    const std::string curStr = getMetaValue(db, "notify_seq", "0");
    uint64_t nextSeq = 1;
    try {
        nextSeq = std::stoull(curStr) + 1;
    } catch (...) {
        nextSeq = 1;
    }
    setMetaValue(db, "notify_seq", std::to_string(nextSeq));
    const std::string pragmaSql = "PRAGMA user_version=" + std::to_string(static_cast<int64_t>(nextSeq & 0x7FFFFFFFULL)) + ";";
    execSql(db, pragmaSql.c_str());
    return nextSeq;
}

void EditStoreSqlite::writeNotifyFileLocked(const std::filesystem::path& notifyPath, uint64_t seq) {
    platform::atomicWriteBytesFast(notifyPath, std::to_string(seq) + "\n");
}

void EditStoreSqlite::executeWithEditsCorruptRecoveryLocked(const std::function<void()>& fn) {
    ensureEditsOpenLocked(true);
    try {
        fn();
    } catch (const SqliteCorruptError&) {
        closeDbHandleQuietly(editsDb_);
        clearProcessQuickChecked(OpenFileIdentity{editsDbIdValid_, editsDbDev_, editsDbIno_});
        editsDbIdValid_ = false;
        std::error_code ec;
        const bool existsNow = std::filesystem::exists(editsDbPath_, ec);
        if (ec) throw StoreError(3, "io_error", "Cannot stat edits.db: " + ec.message());
        bool ready = false;
        std::string openErr;
        const DbOpenOutcome recheck = existsNow
            ? openAndValidateStoreDb(editsDbPath_, true, noCkptOnClose_, true, editsDb_, ready, openErr)
            : DbOpenOutcome::Corrupt;
        if (recheck == DbOpenOutcome::UnsupportedVersion) throw StoreError(4, "unsupported", openErr);
        if (recheck == DbOpenOutcome::FailedIo) throw StoreError(3, "io_error", "Cannot reopen edits.db: " + openErr);
        if (recheck == DbOpenOutcome::Ok) {
            recordOpenFileIdentity(editsDbPath_, editsDbDev_, editsDbIno_, editsDbIdValid_);
        } else {
            const auto rec = *recoverCorruptDbLocked(
                editsDbPath_, editsNotifyPath_, editsDb_, StoreDomain::Edits, lastSummary_.quarantinedEditsPath);
            ensureEditsOpenLocked(!rec.restoredFromBackup, &rec);
        }
        fn();
    }
}

void EditStoreSqlite::executeWithPresetsCorruptRecoveryLocked(const std::function<void()>& fn) {
    ensurePresetsOpenLocked(true);
    try {
        fn();
    } catch (const SqliteCorruptError&) {
        closeDbHandleQuietly(presetsDb_);
        clearProcessQuickChecked(OpenFileIdentity{presetsDbIdValid_, presetsDbDev_, presetsDbIno_});
        presetsDbIdValid_ = false;
        std::error_code ec;
        const bool existsNow = std::filesystem::exists(presetsDbPath_, ec);
        if (ec) throw StoreError(3, "io_error", "Cannot stat presets.db: " + ec.message());
        bool ready = false;
        std::string openErr;
        const DbOpenOutcome recheck = existsNow
            ? openAndValidateStoreDb(presetsDbPath_, false, noCkptOnClose_, true, presetsDb_, ready, openErr)
            : DbOpenOutcome::Corrupt;
        if (recheck == DbOpenOutcome::UnsupportedVersion) throw StoreError(4, "unsupported", openErr);
        if (recheck == DbOpenOutcome::FailedIo) throw StoreError(3, "io_error", "Cannot reopen presets.db: " + openErr);
        if (recheck == DbOpenOutcome::Ok) {
            recordOpenFileIdentity(presetsDbPath_, presetsDbDev_, presetsDbIno_, presetsDbIdValid_);
        } else {
            const auto rec = *recoverCorruptDbLocked(
                presetsDbPath_, presetsNotifyPath_, presetsDb_, StoreDomain::Presets, lastSummary_.quarantinedPresetsPath);
            ensurePresetsOpenLocked(!rec.restoredFromBackup, &rec);
        }
        fn();
    }
}

StoreMigrationSummary EditStoreSqlite::migrateLegacy() {
    {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        executeWithEditsCorruptRecoveryLocked([&]() {
            SqliteStmt qc(editsDb_, "PRAGMA quick_check(1);");
            if (!qc.stepRow(editsDb_) || qc.colText(0) != "ok") {
                throw SqliteCorruptError("edits.db failed integrity check");
            }
            if (getMetaValue(editsDb_, "legacy_migrated") != "1") {
                SqliteTx tx(editsDb_);
                migrateLegacyEditsInTxLocked();
                const uint64_t seq = bumpNotifySeqInTxLocked(editsDb_);
                tx.commit();
                writeNotifyFileLocked(editsNotifyPath_, seq);
            }
        });
    }
    {
        std::lock_guard<std::mutex> lk(presetsMutex_);
        ScopedFileLock fileLock(presetsLockPath_);
        executeWithPresetsCorruptRecoveryLocked([&]() {
            SqliteStmt qc(presetsDb_, "PRAGMA quick_check(1);");
            if (!qc.stepRow(presetsDb_) || qc.colText(0) != "ok") {
                throw SqliteCorruptError("presets.db failed integrity check");
            }
            if (getMetaValue(presetsDb_, "legacy_migrated") != "1") {
                SqliteTx tx(presetsDb_);
                migrateLegacyPresetsInTxLocked();
                const uint64_t seq = bumpNotifySeqInTxLocked(presetsDb_);
                tx.commit();
                writeNotifyFileLocked(presetsNotifyPath_, seq);
            }
        });
    }
    return lastSummary_;
}

uint64_t EditStoreSqlite::notifySequence(StoreDomain domain) {
    if (domain == StoreDomain::Edits) {
        std::lock_guard<std::mutex> lk(editsMutex_);
        ScopedFileLock fileLock(editsLockPath_);
        uint64_t out = 0;
        executeWithEditsCorruptRecoveryLocked([&]() {
            const std::string s = getMetaValue(editsDb_, "notify_seq", "0");
            out = std::stoull(s);
        });
        return out;
    }
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);
    uint64_t out = 0;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        const std::string s = getMetaValue(presetsDb_, "notify_seq", "0");
        out = std::stoull(s);
    });
    return out;
}

}
}
