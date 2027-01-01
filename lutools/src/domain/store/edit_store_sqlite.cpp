#include "domain/store/edit_store_sqlite_internal.h"

#include <algorithm>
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

bool openAndValidateEditsDb(
    const std::filesystem::path& editsDbPath,
    bool noCkptOnClose,
    bool existedBeforeOpen,
    sqlite3*& editsDb,
    bool& outSchemaReady) {
    outSchemaReady = false;
    const std::string utf8Path = platform::pathToUtf8(editsDbPath);
    const int rc = sqlite3_open_v2(
        utf8Path.c_str(),
        &editsDb,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (rc != SQLITE_OK || !editsDb) {
        return false;
    }
    try {
        if (noCkptOnClose) {
            sqlite3_db_config(editsDb, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
        }
        execSql(editsDb, "PRAGMA busy_timeout=5000;");
        execSql(editsDb, "PRAGMA foreign_keys=ON;");
        if (existedBeforeOpen) {
            int totalTables = 0;
            {
                SqliteStmt stAll(editsDb, "SELECT count(*) FROM sqlite_master WHERE type='table';");
                if (stAll.stepRow(editsDb)) totalTables = stAll.colInt(0);
            }
            if (totalTables > 0) {
                {
                    SqliteStmt qc(editsDb, "PRAGMA quick_check(1);");
                    if (!qc.stepRow(editsDb) || qc.colText(0) != "ok") {
                        return false;
                    }
                }
                SqliteStmt stReq(editsDb,
                    "SELECT count(*) FROM sqlite_master WHERE type='table' "
                    "AND name IN ('store_meta','edit_records','processing_migrations');");
                if (!stReq.stepRow(editsDb) || stReq.colInt(0) != 3) {
                    return false;
                }
                const std::string schemaVer = getMetaValue(editsDb, "schema_version");
                if (schemaVer != "1" && schemaVer != "2") {
                    return false;
                }
                SqliteStmt stSnap(editsDb,
                    "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='edit_snapshots';");
                const bool hasSnapshotsTable = stSnap.stepRow(editsDb) && stSnap.colInt(0) == 1;
                bool hasProvenanceCols = false;
                if (schemaVer == "2" && hasSnapshotsTable) {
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
                    hasProvenanceCols = hasKind && hasNote && hasTs;
                }
                outSchemaReady = (schemaVer == "2") && hasSnapshotsTable && hasProvenanceCols;
            }
        }
        bool alreadyWal = false;
        if (existedBeforeOpen) {
            SqliteStmt jm(editsDb, "PRAGMA journal_mode;");
            if (jm.stepRow(editsDb)) {
                alreadyWal = (asciiLower(jm.colText(0)) == "wal");
            }
        }
        if (!alreadyWal) {
            execSql(editsDb, "PRAGMA journal_mode=WAL;");
        }
        execSql(editsDb, "PRAGMA synchronous=NORMAL;");
        return true;
    } catch (const StoreError&) {
        return false;
    }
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
}

bool openAndValidatePresetsDb(
    const std::filesystem::path& presetsDbPath,
    bool noCkptOnClose,
    bool existedBeforeOpen,
    sqlite3*& presetsDb,
    bool& outSchemaReady) {
    outSchemaReady = false;
    const std::string utf8Path = platform::pathToUtf8(presetsDbPath);
    const int rc = sqlite3_open_v2(
        utf8Path.c_str(),
        &presetsDb,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (rc != SQLITE_OK || !presetsDb) {
        return false;
    }
    try {
        if (noCkptOnClose) {
            sqlite3_db_config(presetsDb, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
        }
        execSql(presetsDb, "PRAGMA busy_timeout=5000;");
        execSql(presetsDb, "PRAGMA foreign_keys=ON;");
        if (existedBeforeOpen) {
            int totalTables = 0;
            {
                SqliteStmt stAll(presetsDb, "SELECT count(*) FROM sqlite_master WHERE type='table';");
                if (stAll.stepRow(presetsDb)) totalTables = stAll.colInt(0);
            }
            if (totalTables > 0) {
                {
                    SqliteStmt qc(presetsDb, "PRAGMA quick_check(1);");
                    if (!qc.stepRow(presetsDb) || qc.colText(0) != "ok") {
                        return false;
                    }
                }
                SqliteStmt stReq(presetsDb,
                    "SELECT count(*) FROM sqlite_master WHERE type='table' "
                    "AND name IN ('store_meta','presets','retired_preset_ids');");
                if (!stReq.stepRow(presetsDb) || stReq.colInt(0) != 3) {
                    return false;
                }
                outSchemaReady = (getMetaValue(presetsDb, "registry_version") == "1");
            }
        }
        bool alreadyWal = false;
        if (existedBeforeOpen) {
            SqliteStmt jm(presetsDb, "PRAGMA journal_mode;");
            if (jm.stepRow(presetsDb)) {
                alreadyWal = (asciiLower(jm.colText(0)) == "wal");
            }
        }
        if (!alreadyWal) {
            execSql(presetsDb, "PRAGMA journal_mode=WAL;");
        }
        execSql(presetsDb, "PRAGMA synchronous=NORMAL;");
        return true;
    } catch (const StoreError&) {
        return false;
    }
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
    : dataDir_(std::move(dataDir)), platform_(platform) {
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
    if (dbHandle) {
        sqlite3_close_v2(dbHandle);
        dbHandle = nullptr;
    }
    const std::string ts = utcTimestampCompact();
    const std::string base = platform::pathToUtf8(dbPath.filename()) + ".corrupt-" + ts;
    const std::filesystem::path parent = dbPath.parent_path();
    std::filesystem::path target = parent / platform::pathFromUtf8(base);
    int suffix = 1;
    std::error_code ec;
    while (std::filesystem::exists(std::filesystem::symlink_status(target, ec)) && !ec) {
        target = parent / platform::pathFromUtf8(base + "-" + std::to_string(suffix++));
    }
    if (std::filesystem::exists(dbPath, ec)) {
        std::filesystem::rename(dbPath, target, ec);
        if (ec) {
            throw StoreError(6, "output_io_error", "Cannot quarantine corrupt DB: " + ec.message());
        }
    }
    for (const char* sidecar : {"-wal", "-shm"}) {
        const std::filesystem::path srcSidecar = platform::pathFromUtf8(platform::pathToUtf8(dbPath) + sidecar);
        if (std::filesystem::exists(srcSidecar, ec)) {
            const std::filesystem::path dstSidecar = platform::pathFromUtf8(platform::pathToUtf8(target) + sidecar);
            std::filesystem::rename(srcSidecar, dstSidecar, ec);
        }
    }
    outQuarantinedName = platform::pathToUtf8(target.filename());
}

bool EditStoreSqlite::recoverCorruptDbLocked(
    const std::filesystem::path& dbPath,
    const std::filesystem::path& notifyPath,
    sqlite3*& dbHandle,
    StoreDomain domain,
    std::string& outQuarantinedName) {
    quarantineDbFilesLocked(dbPath, dbHandle, outQuarantinedName);
    std::string restoredDate;
    uint64_t restoredSeq = 0;
    const bool restored = tryRestoreDatabaseFromBackup(
        dbPath, notifyPath, domain, restoredDate, restoredSeq);
    if (domain == StoreDomain::Edits) {
        std::lock_guard<std::mutex> noticeLk(recoveryNoticeMutex_);
        pendingRecoveryNotice_.hasNotice = true;
        pendingRecoveryNotice_.recoveredFromBackup = restored;
        pendingRecoveryNotice_.backupDate = restored ? restoredDate : "";
        pendingRecoveryNotice_.quarantinedFile = outQuarantinedName;
    }
    return restored;
}

StoreBackupResult EditStoreSqlite::backupIfDue(const std::string& dateOverride) const noexcept {
    // 独立只读连接备份，不拿 editsMutex_/presetsMutex_，也不拿跨进程文件锁。
    StoreBackupResult result;
    result.edits = backupSqliteDatabaseIfDue(editsDbPath_, StoreDomain::Edits, dateOverride);
    result.presets = backupSqliteDatabaseIfDue(presetsDbPath_, StoreDomain::Presets, dateOverride);
    return result;
}

StoreRecoveryNotice EditStoreSqlite::takeRecoveryNotice() {
    std::lock_guard<std::mutex> noticeLk(recoveryNoticeMutex_);
    StoreRecoveryNotice out = pendingRecoveryNotice_;
    pendingRecoveryNotice_ = StoreRecoveryNotice{};
    return out;
}

void EditStoreSqlite::ensureEditsOpenLocked(bool allowMigrate) {
    validateEditsControlledPathsLocked();
    if (editsDb_) {
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(editsDbPath_.parent_path(), ec);
    if (ec) {
        throw StoreError(6, "output_io_error", "Cannot create Edits directory: " + ec.message());
    }

    bool existedBeforeOpen = std::filesystem::exists(editsDbPath_, ec);
    const uintmax_t preSize = existedBeforeOpen ? std::filesystem::file_size(editsDbPath_, ec) : 0;
    if (existedBeforeOpen && (preSize < 100 || !hasSqliteHeader100(editsDbPath_))) {
        existedBeforeOpen = recoverCorruptDbLocked(
            editsDbPath_, editsNotifyPath_, editsDb_, StoreDomain::Edits, lastSummary_.quarantinedEditsPath);
    }

    bool schemaReady = false;
    if (!openAndValidateEditsDb(editsDbPath_, noCkptOnClose_, existedBeforeOpen, editsDb_, schemaReady)) {
        existedBeforeOpen = recoverCorruptDbLocked(
            editsDbPath_, editsNotifyPath_, editsDb_, StoreDomain::Edits, lastSummary_.quarantinedEditsPath);
        if (!openAndValidateEditsDb(editsDbPath_, noCkptOnClose_, existedBeforeOpen, editsDb_, schemaReady)) {
            throw StoreError(6, "output_io_error", "Failed to initialize edits.db after quarantine");
        }
    }

    if (schemaReady && (!allowMigrate || getMetaValue(editsDb_, "legacy_migrated") == "1")) {
        return;
    }

    const uint64_t prevNotifySeq = existedBeforeOpen ? 0u : readNotifyFileSequence(editsNotifyPath_);
    SqliteTx tx(editsDb_);
    bool upgradedFromV1 = false;
    bool upgradedColumns = false;
    createEditsSchemaAndCheckColumns(editsDb_, upgradedFromV1, upgradedColumns);
    if (prevNotifySeq > 0u) {
        setMetaValue(editsDb_, "notify_seq", std::to_string(prevNotifySeq));
    }

    std::optional<uint64_t> migratedSeq;
    if (allowMigrate && getMetaValue(editsDb_, "legacy_migrated") != "1") {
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

void EditStoreSqlite::ensurePresetsOpenLocked(bool allowMigrate) {
    validatePresetsControlledPathsLocked();
    if (presetsDb_) {
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(presetsDbPath_.parent_path(), ec);
    if (ec) {
        throw StoreError(6, "output_io_error", "Cannot create Presets directory: " + ec.message());
    }

    bool existedBeforeOpen = std::filesystem::exists(presetsDbPath_, ec);
    const uintmax_t preSize = existedBeforeOpen ? std::filesystem::file_size(presetsDbPath_, ec) : 0;
    if (existedBeforeOpen && (preSize < 100 || !hasSqliteHeader100(presetsDbPath_))) {
        existedBeforeOpen = recoverCorruptDbLocked(
            presetsDbPath_, presetsNotifyPath_, presetsDb_, StoreDomain::Presets, lastSummary_.quarantinedPresetsPath);
    }

    bool schemaReady = false;
    if (!openAndValidatePresetsDb(presetsDbPath_, noCkptOnClose_, existedBeforeOpen, presetsDb_, schemaReady)) {
        existedBeforeOpen = recoverCorruptDbLocked(
            presetsDbPath_, presetsNotifyPath_, presetsDb_, StoreDomain::Presets, lastSummary_.quarantinedPresetsPath);
        if (!openAndValidatePresetsDb(presetsDbPath_, noCkptOnClose_, existedBeforeOpen, presetsDb_, schemaReady)) {
            throw StoreError(6, "output_io_error", "Failed to initialize presets.db after quarantine");
        }
    }

    if (schemaReady && (!allowMigrate || getMetaValue(presetsDb_, "legacy_migrated") == "1")) {
        return;
    }

    const uint64_t prevNotifySeq = existedBeforeOpen ? 0u : readNotifyFileSequence(presetsNotifyPath_);
    SqliteTx tx(presetsDb_);
    execSql(presetsDb_,
        "CREATE TABLE IF NOT EXISTS store_meta ("
        "  key TEXT PRIMARY KEY,"
        "  value TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS presets ("
        "  id TEXT PRIMARY KEY,"
        "  name TEXT NOT NULL,"
        "  created_at INTEGER NOT NULL,"
        "  updated_at INTEGER NOT NULL,"
        "  payload_json TEXT NOT NULL,"
        "  is_unusable INTEGER NOT NULL DEFAULT 0,"
        "  raw_unusable_json TEXT"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_presets_name ON presets(name);"
        "CREATE INDEX IF NOT EXISTS idx_presets_unusable_name ON presets(is_unusable, name);"
        "CREATE TABLE IF NOT EXISTS retired_preset_ids ("
        "  id TEXT PRIMARY KEY"
        ");");

    if (getMetaValue(presetsDb_, "registry_version").empty()) {
        setMetaValue(presetsDb_, "registry_version", "1");
    }
    if (getMetaValue(presetsDb_, "notify_seq").empty()) {
        setMetaValue(presetsDb_, "notify_seq", "0");
    }
    if (prevNotifySeq > 0u) {
        setMetaValue(presetsDb_, "notify_seq", std::to_string(prevNotifySeq));
    }

    std::optional<uint64_t> migratedSeq;
    if (allowMigrate && getMetaValue(presetsDb_, "legacy_migrated") != "1") {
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
        if (editsDb_) { sqlite3_close_v2(editsDb_); editsDb_ = nullptr; }
        std::error_code ec;
        bool ready = false;
        const bool existsNow = std::filesystem::exists(editsDbPath_, ec) && !ec;
        const uintmax_t sizeNow = existsNow ? std::filesystem::file_size(editsDbPath_, ec) : 0;
        const bool ok = existsNow && !ec && sizeNow >= 100 && hasSqliteHeader100(editsDbPath_) &&
                        openAndValidateEditsDb(editsDbPath_, noCkptOnClose_, true, editsDb_, ready);
        if (!ok) {
            const bool restored = recoverCorruptDbLocked(
                editsDbPath_, editsNotifyPath_, editsDb_, StoreDomain::Edits, lastSummary_.quarantinedEditsPath);
            ensureEditsOpenLocked(!restored);
        }
        fn();
    }
}

void EditStoreSqlite::executeWithPresetsCorruptRecoveryLocked(const std::function<void()>& fn) {
    ensurePresetsOpenLocked(true);
    try {
        fn();
    } catch (const SqliteCorruptError&) {
        if (presetsDb_) { sqlite3_close_v2(presetsDb_); presetsDb_ = nullptr; }
        std::error_code ec;
        bool ready = false;
        const bool existsNow = std::filesystem::exists(presetsDbPath_, ec) && !ec;
        const uintmax_t sizeNow = existsNow ? std::filesystem::file_size(presetsDbPath_, ec) : 0;
        const bool ok = existsNow && !ec && sizeNow >= 100 && hasSqliteHeader100(presetsDbPath_) &&
                        openAndValidatePresetsDb(presetsDbPath_, noCkptOnClose_, true, presetsDb_, ready);
        if (!ok) {
            const bool restored = recoverCorruptDbLocked(
                presetsDbPath_, presetsNotifyPath_, presetsDb_, StoreDomain::Presets, lastSummary_.quarantinedPresetsPath);
            ensurePresetsOpenLocked(!restored);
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
