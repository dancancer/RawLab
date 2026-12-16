#include "core/edit_store_sqlite.h"

#include "core/edit_store_internal.h"
#include "core/edit_store_sqlite_raii.h"
#include "core/sha256.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>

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

namespace {

std::string inferRenditionFromRecordJson(const std::optional<std::string>& recordJson) {
    if (!recordJson.has_value() || recordJson->empty()) {
        return "sdr";
    }
    try {
        const Json doc = Json::parse(*recordJson);
        if (!doc.is_object()) {
            return "sdr";
        }
        const Json* settingsPtr = nullptr;
        if (doc.contains("Settings") && doc.at("Settings").is_object()) {
            const Json& ws = doc.at("Settings");
            if (ws.contains("Hdr") && ws.at("Hdr").is_object()) {
                const Json& hdr = ws.at("Hdr");
                if (hdr.contains("Mode") && hdr.at("Mode").is_string() && hdr.at("Mode").get<std::string>() == "hdr") {
                    return "hdr";
                }
            }
            if (ws.contains("hdr") && ws.at("hdr").is_object()) {
                const Json& hdr = ws.at("hdr");
                if (hdr.contains("mode") && hdr.at("mode").is_string() && hdr.at("mode").get<std::string>() == "hdr") {
                    return "hdr";
                }
            }
        }
        if (doc.contains("state") && doc.at("state").is_object() &&
            doc.at("state").contains("settings") && doc.at("state").at("settings").is_object()) {
            settingsPtr = &doc.at("state").at("settings");
        } else if (doc.contains("settings") && doc.at("settings").is_object()) {
            settingsPtr = &doc.at("settings");
        }
        if (settingsPtr && settingsPtr->contains("hdr") && settingsPtr->at("hdr").is_object()) {
            const Json& hdr = settingsPtr->at("hdr");
            if (hdr.contains("mode") && hdr.at("mode").is_string() && hdr.at("mode").get<std::string>() == "hdr") {
                return "hdr";
            }
        }
    } catch (...) {
    }
    return "sdr";
}

} // namespace

// ---------------------------------------------------------------------------
// EditStoreSqlite Implementation
// ---------------------------------------------------------------------------

std::unique_ptr<EditStoreSqlite> EditStoreSqlite::open(
    const std::filesystem::path& dataDir,
    StorePlatform platform) {
    auto store = std::unique_ptr<EditStoreSqlite>(new EditStoreSqlite(dataDir, platform));
    // Validate controlled paths & initialize/migrate both stores cleanly.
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
        quarantineDbFilesLocked(editsDbPath_, editsDb_, lastSummary_.quarantinedEditsPath);
        existedBeforeOpen = false;
    }

    bool schemaReady = false;
    auto openAndValidate = [&]() -> bool {
        schemaReady = false;
        const std::string utf8Path = platform::pathToUtf8(editsDbPath_);
        const int rc = sqlite3_open_v2(
            utf8Path.c_str(),
            &editsDb_,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
            nullptr);
        if (rc != SQLITE_OK || !editsDb_) {
            return false;
        }
        try {
            if (noCkptOnClose_) {
                sqlite3_db_config(editsDb_, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
            }
            execSql(editsDb_, "PRAGMA busy_timeout=5000;");
            execSql(editsDb_, "PRAGMA foreign_keys=ON;");
            if (existedBeforeOpen) {
                int totalTables = 0;
                {
                    SqliteStmt stAll(editsDb_, "SELECT count(*) FROM sqlite_master WHERE type='table';");
                    if (stAll.stepRow(editsDb_)) totalTables = stAll.colInt(0);
                }
                if (totalTables > 0) {
                    SqliteStmt stReq(editsDb_,
                        "SELECT count(*) FROM sqlite_master WHERE type='table' "
                        "AND name IN ('store_meta','edit_records','processing_migrations');");
                    if (!stReq.stepRow(editsDb_) || stReq.colInt(0) != 3) {
                        return false;
                    }
                    const std::string schemaVer = getMetaValue(editsDb_, "schema_version");
                    if (schemaVer != "1" && schemaVer != "2") {
                        return false;
                    }
                    SqliteStmt stSnap(editsDb_,
                        "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='edit_snapshots';");
                    const bool hasSnapshotsTable = stSnap.stepRow(editsDb_) && stSnap.colInt(0) == 1;
                    bool hasProvenanceCols = false;
                    if (schemaVer == "2" && hasSnapshotsTable) {
                        SqliteStmt stCols(editsDb_, "PRAGMA table_info(edit_records);");
                        bool hasKind = false;
                        bool hasNote = false;
                        bool hasTs = false;
                        while (stCols.stepRow(editsDb_)) {
                            const std::string colName = stCols.colText(1);
                            if (colName == "source_kind") hasKind = true;
                            else if (colName == "source_note") hasNote = true;
                            else if (colName == "source_timestamp_ms") hasTs = true;
                        }
                        hasProvenanceCols = hasKind && hasNote && hasTs;
                    }
                    schemaReady = (schemaVer == "2") && hasSnapshotsTable && hasProvenanceCols;
                }
            }
            bool alreadyWal = false;
            if (existedBeforeOpen) {
                SqliteStmt jm(editsDb_, "PRAGMA journal_mode;");
                if (jm.stepRow(editsDb_)) {
                    alreadyWal = (asciiLower(jm.colText(0)) == "wal");
                }
            }
            if (!alreadyWal) {
                execSql(editsDb_, "PRAGMA journal_mode=WAL;");
            }
            execSql(editsDb_, "PRAGMA synchronous=NORMAL;");
            return true;
        } catch (const StoreError&) {
            return false;
        }
    };

    if (!openAndValidate()) {
        quarantineDbFilesLocked(editsDbPath_, editsDb_, lastSummary_.quarantinedEditsPath);
        existedBeforeOpen = false;
        if (!openAndValidate()) {
            throw StoreError(6, "output_io_error", "Failed to initialize edits.db after quarantine");
        }
    }

    if (schemaReady && (!allowMigrate || getMetaValue(editsDb_, "legacy_migrated") == "1")) {
        return;
    }

    SqliteTx tx(editsDb_);
    execSql(editsDb_,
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

    const std::string prevSchemaVer = getMetaValue(editsDb_, "schema_version");
    const bool upgradedFromV1 = (prevSchemaVer == "1");
    bool upgradedColumns = false;
    {
        SqliteStmt stCols(editsDb_, "PRAGMA table_info(edit_records);");
        bool hasKind = false;
        bool hasNote = false;
        bool hasTs = false;
        while (stCols.stepRow(editsDb_)) {
            const std::string colName = stCols.colText(1);
            if (colName == "source_kind") hasKind = true;
            else if (colName == "source_note") hasNote = true;
            else if (colName == "source_timestamp_ms") hasTs = true;
        }
        if (!hasKind) {
            execSql(editsDb_, "ALTER TABLE edit_records ADD COLUMN source_kind TEXT NOT NULL DEFAULT 'user';");
            upgradedColumns = true;
        }
        if (!hasNote) {
            execSql(editsDb_, "ALTER TABLE edit_records ADD COLUMN source_note TEXT NOT NULL DEFAULT '';");
            upgradedColumns = true;
        }
        if (!hasTs) {
            execSql(editsDb_, "ALTER TABLE edit_records ADD COLUMN source_timestamp_ms INTEGER NOT NULL DEFAULT 0;");
            upgradedColumns = true;
        }
    }
    if (prevSchemaVer.empty() || prevSchemaVer == "1") {
        setMetaValue(editsDb_, "schema_version", "2");
    }
    if (getMetaValue(editsDb_, "notify_seq").empty()) {
        setMetaValue(editsDb_, "notify_seq", "0");
    }

    std::optional<uint64_t> migratedSeq;
    if (allowMigrate && getMetaValue(editsDb_, "legacy_migrated") != "1") {
        migrateLegacyEditsInTxLocked();
        migratedSeq = bumpNotifySeqInTxLocked(editsDb_);
    } else if (upgradedFromV1 || upgradedColumns) {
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
        quarantineDbFilesLocked(presetsDbPath_, presetsDb_, lastSummary_.quarantinedPresetsPath);
        existedBeforeOpen = false;
    }

    bool schemaReady = false;
    auto openAndValidate = [&]() -> bool {
        schemaReady = false;
        const std::string utf8Path = platform::pathToUtf8(presetsDbPath_);
        const int rc = sqlite3_open_v2(
            utf8Path.c_str(),
            &presetsDb_,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
            nullptr);
        if (rc != SQLITE_OK || !presetsDb_) {
            return false;
        }
        try {
            if (noCkptOnClose_) {
                sqlite3_db_config(presetsDb_, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
            }
            execSql(presetsDb_, "PRAGMA busy_timeout=5000;");
            execSql(presetsDb_, "PRAGMA foreign_keys=ON;");
            if (existedBeforeOpen) {
                int totalTables = 0;
                {
                    SqliteStmt stAll(presetsDb_, "SELECT count(*) FROM sqlite_master WHERE type='table';");
                    if (stAll.stepRow(presetsDb_)) totalTables = stAll.colInt(0);
                }
                if (totalTables > 0) {
                    SqliteStmt stReq(presetsDb_,
                        "SELECT count(*) FROM sqlite_master WHERE type='table' "
                        "AND name IN ('store_meta','presets','retired_preset_ids');");
                    if (!stReq.stepRow(presetsDb_) || stReq.colInt(0) != 3) {
                        return false;
                    }
                    schemaReady = (getMetaValue(presetsDb_, "registry_version") == "1");
                }
            }
            bool alreadyWal = false;
            if (existedBeforeOpen) {
                SqliteStmt jm(presetsDb_, "PRAGMA journal_mode;");
                if (jm.stepRow(presetsDb_)) {
                    alreadyWal = (asciiLower(jm.colText(0)) == "wal");
                }
            }
            if (!alreadyWal) {
                execSql(presetsDb_, "PRAGMA journal_mode=WAL;");
            }
            execSql(presetsDb_, "PRAGMA synchronous=NORMAL;");
            return true;
        } catch (const StoreError&) {
            return false;
        }
    };

    if (!openAndValidate()) {
        quarantineDbFilesLocked(presetsDbPath_, presetsDb_, lastSummary_.quarantinedPresetsPath);
        existedBeforeOpen = false;
        if (!openAndValidate()) {
            throw StoreError(6, "output_io_error", "Failed to initialize presets.db after quarantine");
        }
    }

    if (schemaReady && (!allowMigrate || getMetaValue(presetsDb_, "legacy_migrated") == "1")) {
        return;
    }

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

    std::optional<uint64_t> migratedSeq;
    if (allowMigrate && getMetaValue(presetsDb_, "legacy_migrated") != "1") {
        migrateLegacyPresetsInTxLocked();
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
        quarantineDbFilesLocked(editsDbPath_, editsDb_, lastSummary_.quarantinedEditsPath);
        ensureEditsOpenLocked(true);
        fn();
    }
}

void EditStoreSqlite::executeWithPresetsCorruptRecoveryLocked(const std::function<void()>& fn) {
    ensurePresetsOpenLocked(true);
    try {
        fn();
    } catch (const SqliteCorruptError&) {
        quarantineDbFilesLocked(presetsDbPath_, presetsDb_, lastSummary_.quarantinedPresetsPath);
        ensurePresetsOpenLocked(true);
        fn();
    }
}

void EditStoreSqlite::migrateLegacyEditsInTxLocked() {
    std::error_code ec;
    const bool hasJson = std::filesystem::exists(editsJsonPath_, ec);
    const bool hasProps = !hasJson && std::filesystem::exists(editsPropsPath_, ec);
    if (!hasJson && !hasProps) {
        setMetaValue(editsDb_, "legacy_migrated", "1");
        return;
    }

    SqliteStmt insertEditStmt(editsDb_,
        "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
        "canonical_state_json, unknown_slices_json, raw_unusable_blob, is_unusable, "
        "deleted_tombstone, updated_at_ms) "
        "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10) "
        "ON CONFLICT(photo_key) DO UPDATE SET "
        "lookup_key=excluded.lookup_key, platform_kind=excluded.platform_kind, "
        "identity_json=excluded.identity_json, canonical_state_json=excluded.canonical_state_json, "
        "unknown_slices_json=excluded.unknown_slices_json, raw_unusable_blob=excluded.raw_unusable_blob, "
        "is_unusable=excluded.is_unusable, deleted_tombstone=excluded.deleted_tombstone, "
        "updated_at_ms=excluded.updated_at_ms;");

    auto insertEditRow = [&](const std::string& photoKey,
                             const std::string& lookupKey,
                             const std::string& platformKind,
                             const std::string& identityJson,
                             const std::string& canonicalStateJson,
                             const std::string& unknownSlicesJson,
                             const std::optional<std::string>& rawUnusableBlob,
                             bool isUnusable,
                             bool deletedTombstone,
                             int64_t updatedAtMs) {
        insertEditStmt.reset();
        insertEditStmt.bindText(1, photoKey);
        insertEditStmt.bindText(2, lookupKey);
        insertEditStmt.bindText(3, platformKind);
        insertEditStmt.bindText(4, identityJson);
        insertEditStmt.bindText(5, canonicalStateJson);
        insertEditStmt.bindText(6, unknownSlicesJson);
        if (rawUnusableBlob.has_value()) insertEditStmt.bindText(7, *rawUnusableBlob);
        else insertEditStmt.bindNull(7);
        insertEditStmt.bindInt(8, isUnusable ? 1 : 0);
        insertEditStmt.bindInt(9, deletedTombstone ? 1 : 0);
        insertEditStmt.bindInt64(10, updatedAtMs);
        insertEditStmt.stepDone(editsDb_);
    };

    SqliteStmt insertMigStmt(editsDb_,
        "INSERT INTO processing_migrations(photo_key, lookup_key, migration_json) "
        "VALUES(?1, ?2, ?3) "
        "ON CONFLICT(photo_key) DO UPDATE SET lookup_key=excluded.lookup_key, migration_json=excluded.migration_json;");

    auto insertMigrationRow = [&](const std::string& photoKey, const std::string& lookupKey, const std::string& migJson) {
        insertMigStmt.reset();
        insertMigStmt.bindText(1, photoKey);
        insertMigStmt.bindText(2, lookupKey);
        insertMigStmt.bindText(3, migJson);
        insertMigStmt.stepDone(editsDb_);
    };

    if (hasJson) {
        const std::string rawBytes = platform::readFileBytes(editsJsonPath_, 6, "output_io_error");
        StrictJsonScanner scanner(rawBytes);
        const JsonNode rootNode = scanner.scanRoot();
        if (rootNode.kind != JsonNode::Kind::Object || rootNode.ownDuplicateKey) {
            throw StoreError(6, "output_io_error", "Unsupported or corrupt edits.json");
        }

        const JsonNode* winVerNode = nullptr;
        const JsonNode* winRecordsNode = nullptr;
        const JsonNode* winReceiptsNode = nullptr;
        const JsonNode* appleVerNode = nullptr;
        const JsonNode* appleRecordsNode = nullptr;
        const JsonNode* appleMigNode = nullptr;
        const JsonNode* iosDeletedNode = nullptr;
        const JsonNode* iosRevisionsNode = nullptr;
        std::map<std::string, std::string> unknownRootSlices;

        for (const auto& [k, child] : rootNode.members) {
            if (k == "Version") winVerNode = &child;
            else if (k == "Records") winRecordsNode = &child;
            else if (k == "MigrationReceipts") winReceiptsNode = &child;
            else if (k == "version") appleVerNode = &child;
            else if (k == "records") appleRecordsNode = &child;
            else if (k == "processingMigrations") appleMigNode = &child;
            else if (k == "deleted") iosDeletedNode = &child;
            else if (k == "revisions") iosRevisionsNode = &child;
            else {
                std::string slice = rawBytes.substr(child.start, child.end - child.start);
                if (!child.nestedDuplicateKey) {
                    try {
                        Json sj = Json::parse(slice);
                        normalizeNegativeZeroJson(sj);
                        slice = dumpCompactJson(sj);
                    } catch (...) {
                    }
                }
                unknownRootSlices[k] = std::move(slice);
            }
        }

        const bool isWindowsSchema = (winVerNode != nullptr || winRecordsNode != nullptr || winReceiptsNode != nullptr);
        if (isWindowsSchema) {
            if (!isVersionOneLiteral(winVerNode) || winRecordsNode == nullptr ||
                winRecordsNode->kind != JsonNode::Kind::Object || winRecordsNode->ownDuplicateKey) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt Windows edits.json");
            }
            if (!unknownRootSlices.empty()) {
                setMetaValue(editsDb_, "root_unknown_json", encodeRawMapSorted(unknownRootSlices));
            }
            std::unordered_set<std::string> seenLower;
            for (const auto& [k, child] : winRecordsNode->members) {
                const std::string lk = asciiLower(k);
                if (!seenLower.insert(lk).second) {
                    throw StoreError(6, "output_io_error", "Duplicate case-insensitive key in Windows edits.json Records");
                }
                const std::string rawSlice = rawBytes.substr(child.start, child.end - child.start);
                bool usable = false;
                Json identityJson = Json::object();
                Json canonicalState = Json::object();
                Json unknownSlices = Json::object();
                if (child.kind == JsonNode::Kind::Object && !child.nestedDuplicateKey) {
                    try {
                        Json recObj = Json::parse(rawSlice);
                        if (recObj.is_object() &&
                            (!recObj.contains("Settings") || isSupportedWindowsSettings(recObj.at("Settings")))) {
                            if (recObj.contains("Identity") && recObj.at("Identity").is_object()) {
                                identityJson = recObj.at("Identity");
                                normalizeNegativeZeroJson(identityJson);
                            }
                            auto [canon, unk] = canonicalizeWindowsRecord(recObj);
                            canonicalState = std::move(canon);
                            unknownSlices = std::move(unk);
                            unknownSlices["raw_bridge_slice"] = rawSlice;
                            usable = true;
                        }
                    } catch (const std::exception&) {
                        usable = false;
                    }
                }
                if (usable) {
                    insertEditRow(k, lk, "windows", dumpCompactJson(identityJson),
                                  dumpCompactJson(canonicalState), dumpCompactJson(unknownSlices),
                                  std::nullopt, false, false, 0);
                } else {
                    insertEditRow(k, lk, "windows", "{}", "{}", "{}", rawSlice, true, false, 0);
                }
                ++lastSummary_.migratedEditCount;
            }
            if (winReceiptsNode != nullptr && winReceiptsNode->kind != JsonNode::Kind::Null) {
                if (winReceiptsNode->kind != JsonNode::Kind::Object || winReceiptsNode->ownDuplicateKey) {
                    throw StoreError(6, "output_io_error", "Corrupt Windows MigrationReceipts");
                }
                std::unordered_set<std::string> migSeenLower;
                for (const auto& [k, child] : winReceiptsNode->members) {
                    const std::string lk = asciiLower(k);
                    if (!migSeenLower.insert(lk).second) {
                        throw StoreError(6, "output_io_error", "Duplicate case-insensitive key in MigrationReceipts");
                    }
                    const std::string rawSlice = rawBytes.substr(child.start, child.end - child.start);
                    std::string normalizedMig = rawSlice;
                    try {
                        Json mj = Json::parse(rawSlice);
                        if (mj.is_object()) {
                            if (!mj.contains("policyVersion")) mj["policyVersion"] = 1;
                            if (!mj.contains("targetVersion")) mj["targetVersion"] = 3;
                            normalizedMig = dumpCompactJson(mj);
                        }
                    } catch (...) {
                    }
                    insertMigrationRow(k, lk, normalizedMig);
                    ++lastSummary_.migratedMigrationCount;
                }
            }
            lastSummary_.editsSourceKind = "windows_json";
        } else {
            // Apple schema: macOS or iOS
            bool isIos = (iosDeletedNode != nullptr || iosRevisionsNode != nullptr || platform_ == StorePlatform::IOS);
            if (appleRecordsNode == nullptr || appleRecordsNode->kind != JsonNode::Kind::Object || appleRecordsNode->ownDuplicateKey) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt Apple edits.json");
            }
            // Inspect first valid record object to disambiguate Mac ({identity, state}) vs iOS (flat PhotoEditState)
            for (const auto& [k, child] : appleRecordsNode->members) {
                (void)k;
                if (child.kind == JsonNode::Kind::Object) {
                    bool hasState = false;
                    bool hasIdentity = false;
                    bool hasSettings = false;
                    for (const auto& [mk, mv] : child.members) {
                        (void)mv;
                        if (mk == "state") hasState = true;
                        else if (mk == "identity") hasIdentity = true;
                        else if (mk == "settings") hasSettings = true;
                    }
                    if (hasState && hasIdentity) { isIos = false; break; }
                    if (hasSettings && !hasState) { isIos = true; break; }
                }
            }
            if (!isIos && !isVersionOneLiteral(appleVerNode)) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt macOS edits.json version");
            }
            if (isIos && appleVerNode != nullptr && appleVerNode->kind != JsonNode::Kind::Null &&
                !isVersionOneLiteral(appleVerNode)) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt iOS edits.json version");
            }

            if (!unknownRootSlices.empty()) {
                setMetaValue(editsDb_, "root_unknown_json", encodeRawMapSorted(unknownRootSlices));
            }

            std::unordered_set<std::string> presentKeys;
            for (const auto& [k, child] : appleRecordsNode->members) {
                presentKeys.insert(k);
                const std::string rawSlice = rawBytes.substr(child.start, child.end - child.start);
                bool usable = false;
                Json identityJson = Json::object();
                Json canonicalState = Json::object();
                Json unknownSlices = Json::object();
                int64_t updatedAtMs = 0;

                if (child.kind == JsonNode::Kind::Object && !child.nestedDuplicateKey) {
                    try {
                        Json recObj = Json::parse(rawSlice);
                        if (!isIos) {
                            if (recObj.contains("state") && recObj.at("state").is_object()) {
                                const Json& st = recObj.at("state");
                                if (!st.contains("settings") || isSupportedMacOrIosSettings(st.at("settings"))) {
                                    if (recObj.contains("identity") && recObj.at("identity").is_object()) {
                                        identityJson = recObj.at("identity");
                                        normalizeNegativeZeroJson(identityJson);
                                    }
                                    auto [canon, unk] = canonicalizeAppleState(st, false);
                                    canonicalState = std::move(canon);
                                    unknownSlices = std::move(unk);
                                    for (const auto& rkv : recObj.items()) {
                                        if (rkv.key() != "identity" && rkv.key() != "state") {
                                            Json wVal = rkv.value();
                                            normalizeNegativeZeroJson(wVal);
                                            unknownSlices["wrapper_" + rkv.key()] = std::move(wVal);
                                        }
                                    }
                                    unknownSlices["raw_bridge_slice"] = rawSlice;
                                    updatedAtMs = parseUpdatedAtMs(st).value_or(0);
                                    usable = true;
                                }
                            }
                        } else {
                            if (!recObj.contains("settings") || isSupportedMacOrIosSettings(recObj.at("settings"))) {
                                auto [canon, unk] = canonicalizeAppleState(recObj, true);
                                canonicalState = std::move(canon);
                                unknownSlices = std::move(unk);
                                unknownSlices["raw_bridge_slice"] = rawSlice;
                                updatedAtMs = parseUpdatedAtMs(recObj).value_or(0);
                                usable = true;
                            }
                        }
                    } catch (const std::exception&) {
                        usable = false;
                    }
                }

                if (usable) {
                    insertEditRow(k, k, isIos ? "ios" : "macos", dumpCompactJson(identityJson),
                                  dumpCompactJson(canonicalState), dumpCompactJson(unknownSlices),
                                  std::nullopt, false, false, updatedAtMs);
                } else {
                    insertEditRow(k, k, isIos ? "ios" : "macos", "{}", "{}", "{}", rawSlice, true, false, 0);
                }
                ++lastSummary_.migratedEditCount;
            }

            if (isIos) {
                std::unordered_set<std::string> tombstones;
                if (iosDeletedNode != nullptr && iosDeletedNode->kind != JsonNode::Kind::Null) {
                    if (iosDeletedNode->kind != JsonNode::Kind::Array) {
                        throw StoreError(6, "output_io_error", "Corrupt iOS deleted array");
                    }
                    for (const auto& item : iosDeletedNode->items) {
                        if (item.kind != JsonNode::Kind::String || item.stringVal.empty()) {
                            throw StoreError(6, "output_io_error", "Corrupt iOS deleted tombstone entry");
                        }
                        tombstones.insert(item.stringVal);
                    }
                }
                if (iosRevisionsNode != nullptr && iosRevisionsNode->kind != JsonNode::Kind::Null) {
                    if (iosRevisionsNode->kind != JsonNode::Kind::Object || iosRevisionsNode->ownDuplicateKey) {
                        throw StoreError(6, "output_io_error", "Corrupt iOS revisions object");
                    }
                    for (const auto& [rk, rv] : iosRevisionsNode->members) {
                        if (rv.kind != JsonNode::Kind::String || rv.stringVal.empty()) {
                            throw StoreError(6, "output_io_error", "Corrupt iOS revision entry");
                        }
                        if (!presentKeys.count(rk)) {
                            tombstones.insert(rk);
                        }
                    }
                }
                for (const auto& tk : tombstones) {
                    if (!presentKeys.count(tk)) {
                        insertEditRow(tk, tk, "ios", "{}", "{}", "{}", std::nullopt, false, true, 0);
                        ++lastSummary_.migratedTombstoneCount;
                    }
                }
            }

            if (appleMigNode != nullptr && appleMigNode->kind != JsonNode::Kind::Null) {
                if (appleMigNode->kind != JsonNode::Kind::Object || appleMigNode->ownDuplicateKey) {
                    throw StoreError(6, "output_io_error", "Corrupt Apple processingMigrations");
                }
                for (const auto& [k, child] : appleMigNode->members) {
                    insertMigrationRow(k, k, rawBytes.substr(child.start, child.end - child.start));
                    ++lastSummary_.migratedMigrationCount;
                }
            }
            lastSummary_.editsSourceKind = isIos ? "ios_json" : "macos_json";
        }

        setMetaValue(editsDb_, "legacy_source_kind", lastSummary_.editsSourceKind);
        setMetaValue(editsDb_, "bridge_json_sha256", hash::sha256Bytes(rawBytes.data(), rawBytes.size()));
        uint64_t migratedJsonSize = 0;
        const std::string migratedStat = readFileStatSignature(editsJsonPath_, migratedJsonSize);
        if (!migratedStat.empty()) {
            setMetaValue(editsDb_, "bridge_json_stat", migratedStat);
        }
        writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsJsonPath_) + ".bak"));
        writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsJsonPath_) + ".migrated"));
        lastSummary_.editsMigrated = true;
    } else if (hasProps) {
        const std::string rawBytes = platform::readFileBytes(editsPropsPath_, 6, "output_io_error");
        const auto parsedProps = parseJavaPropertiesLatin1(rawBytes);

        if (auto it = parsedProps.entries.find("format.version"); it != parsedProps.entries.end()) {
            if (it->second != "1") {
                throw StoreError(6, "output_io_error", "Unsupported Android edits.properties format.version");
            }
        }

        std::map<std::string, std::unordered_map<std::string, std::string>> recordsByPhoto;
        std::unordered_set<std::string> unusablePhotoKeys;
        std::map<std::string, std::string> migrationsByPhoto;

        for (const auto& [k, v] : parsedProps.entries) {
            if (k == "format.version") {
                continue;
            }
            if (k.rfind("revision.", 0) == 0) {
                if (k.size() <= std::strlen("revision.")) {
                    throw StoreError(6, "output_io_error", "Invalid revision key in edits.properties");
                }
                continue;
            }
            if (k.rfind("migration.", 0) == 0) {
                const std::string encodedId = k.substr(std::strlen("migration."));
                if (encodedId.empty() || encodedId.find('.') != std::string::npos) {
                    throw StoreError(6, "output_io_error", "Invalid migration key in edits.properties");
                }
                std::string photoKey;
                if (!decodeBase64UrlNoPad(encodedId, photoKey) || !isValidUtf8Strict(photoKey) ||
                    photoKey.empty() || encodeBase64UrlNoPad(photoKey) != encodedId) {
                    throw StoreError(6, "output_io_error", "Invalid base64url identity in migration key");
                }
                migrationsByPhoto[photoKey] = v;
                continue;
            }
            if (k.rfind("record.", 0) == 0) {
                const std::string rest = k.substr(std::strlen("record."));
                const size_t dot = rest.find('.');
                if (dot == std::string::npos || dot == 0 || dot + 1 >= rest.size()) {
                    throw StoreError(6, "output_io_error", "Invalid record key in edits.properties");
                }
                const std::string encodedId = rest.substr(0, dot);
                const std::string suffix = rest.substr(dot + 1);
                std::string photoKey;
                if (!decodeBase64UrlNoPad(encodedId, photoKey) || !isValidUtf8Strict(photoKey) ||
                    photoKey.empty() || encodeBase64UrlNoPad(photoKey) != encodedId) {
                    throw StoreError(6, "output_io_error", "Invalid base64url identity in record key");
                }
                recordsByPhoto[photoKey][suffix] = v;
            }
        }

        for (const auto& [k, v] : parsedProps.malformedEntries) {
            if (k.rfind("record.", 0) == 0) {
                const std::string rest = k.substr(std::strlen("record."));
                const size_t dot = rest.find('.');
                if (dot != std::string::npos && dot > 0 && dot + 1 < rest.size()) {
                    const std::string encodedId = rest.substr(0, dot);
                    const std::string suffix = rest.substr(dot + 1);
                    std::string photoKey;
                    if (decodeBase64UrlNoPad(encodedId, photoKey) && isValidUtf8Strict(photoKey) &&
                        !photoKey.empty() && encodeBase64UrlNoPad(photoKey) == encodedId) {
                        unusablePhotoKeys.insert(photoKey);
                        recordsByPhoto[photoKey][suffix] = v;
                    }
                }
            }
        }

        static const std::unordered_set<std::string> kAllowedSuffixes = {
            "values", "film", "recipe", "lens", "geometry", "processing"
        };
        for (const auto& [photoKey, fields] : recordsByPhoto) {
            bool usable = (unusablePhotoKeys.count(photoKey) == 0);
            Json canonicalState;
            Json unknownSlices;
            if (usable) {
                try {
                    for (const auto& kv : fields) {
                        if (kAllowedSuffixes.find(kv.first) == kAllowedSuffixes.end()) {
                            throw StoreError(6, "output_io_error", "Unknown record suffix: " + kv.first);
                        }
                    }
                    auto [canon, unk] = canonicalizeAndroidPropertiesRecord(fields);
                    canonicalState = std::move(canon);
                    unknownSlices = std::move(unk);
                } catch (const std::exception&) {
                    usable = false;
                }
            }

            if (usable) {
                insertEditRow(photoKey, photoKey, "android", "{}",
                              dumpCompactJson(canonicalState), dumpCompactJson(unknownSlices),
                              std::nullopt, false, false, 0);
            } else {
                Json rawProps = Json::object();
                for (const auto& kv : fields) rawProps[kv.first] = kv.second;
                insertEditRow(photoKey, photoKey, "android", "{}", "{}", "{}",
                              dumpCompactJson(rawProps), true, false, 0);
            }
            ++lastSummary_.migratedEditCount;
        }

        for (const auto& [photoKey, migJson] : migrationsByPhoto) {
            insertMigrationRow(photoKey, photoKey, migJson);
            ++lastSummary_.migratedMigrationCount;
        }

        lastSummary_.editsSourceKind = "android_properties";
        setMetaValue(editsDb_, "legacy_source_kind", lastSummary_.editsSourceKind);
        writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsPropsPath_) + ".bak"));
        writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsPropsPath_) + ".migrated"));
        lastSummary_.editsMigrated = true;
    }

    setMetaValue(editsDb_, "legacy_migrated", "1");
}

void EditStoreSqlite::migrateLegacyPresetsInTxLocked() {
    std::error_code ec;
    if (!std::filesystem::exists(presetsJsonPath_, ec)) {
        setMetaValue(presetsDb_, "legacy_migrated", "1");
        return;
    }

    const std::string rawBytes = platform::readFileBytes(presetsJsonPath_, 6, "output_io_error");
    StrictJsonScanner scanner(rawBytes);
    const JsonNode rootNode = scanner.scanRoot();
    if (rootNode.kind != JsonNode::Kind::Object || rootNode.ownDuplicateKey) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt presets.json");
    }
    const JsonNode* rvNode = nullptr;
    const JsonNode* presetsNode = nullptr;
    const JsonNode* retiredNode = nullptr;
    for (const auto& [k, child] : rootNode.members) {
        if (k == "registry_version") rvNode = &child;
        else if (k == "presets") presetsNode = &child;
        else if (k == "retired_ids") retiredNode = &child;
        else throw StoreError(6, "output_io_error", "Corrupt presets.json root keys");
    }
    if (rvNode == nullptr || presetsNode == nullptr ||
        !isVersionOneLiteral(rvNode) || presetsNode->kind != JsonNode::Kind::Array) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt presets.json");
    }

    std::unordered_set<std::string> retiredSet;
    if (retiredNode != nullptr) {
        if (retiredNode->kind != JsonNode::Kind::Array) {
            throw StoreError(6, "output_io_error", "Corrupt presets.json retired_ids");
        }
        for (const auto& item : retiredNode->items) {
            if (item.kind != JsonNode::Kind::String || !isCanonicalUuidLower(item.stringVal)) {
                throw StoreError(6, "output_io_error", "Corrupt presets.json retired_ids");
            }
            if (!retiredSet.insert(item.stringVal).second) {
                throw StoreError(6, "output_io_error", "Duplicate entries in presets.json retired_ids");
            }
            SqliteStmt st(presetsDb_,
                "INSERT INTO retired_preset_ids(id) VALUES(?1) ON CONFLICT(id) DO NOTHING;");
            st.bindText(1, item.stringVal);
            st.stepDone(presetsDb_);
            ++lastSummary_.migratedRetiredPresetCount;
        }
    }

    std::unordered_set<std::string> seenIds;
    std::unordered_set<std::string> seenNames;
    int unusableSeq = 0;

    for (const auto& element : presetsNode->items) {
        const std::string rawSlice = rawBytes.substr(element.start, element.end - element.start);
        std::optional<std::string> entryId;
        std::optional<std::string> entryName;
        if (element.kind == JsonNode::Kind::Object) {
            for (const auto& [mk, mv] : element.members) {
                if (mk == "id" && mv.kind == JsonNode::Kind::String && !entryId.has_value()) {
                    entryId = mv.stringVal;
                } else if (mk == "name" && mv.kind == JsonNode::Kind::String && !entryName.has_value()) {
                    entryName = mv.stringVal;
                }
            }
        }
        bool parsedOk = false;
        Json parsedEntry;
        if (element.kind == JsonNode::Kind::Object && !element.nestedDuplicateKey &&
            timestampsAreIntegers(element)) {
            try {
                parsedEntry = Json::parse(rawSlice);
                parsedOk = isCanonicalPresetEntry(parsedEntry);
            } catch (const std::exception&) {
                parsedOk = false;
            }
        }
        if (parsedOk) {
            const std::string idStr = parsedEntry.at("id").get<std::string>();
            const std::string nameStr = parsedEntry.at("name").get<std::string>();
            if (!seenIds.insert(idStr).second || !seenNames.insert(nameStr).second || retiredSet.count(idStr)) {
                throw StoreError(6, "output_io_error", "Corrupt presets.json identity collision");
            }
            SqliteStmt st(presetsDb_,
                "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
                "VALUES(?1, ?2, ?3, ?4, ?5, 0, NULL);");
            st.bindText(1, idStr);
            st.bindText(2, nameStr);
            st.bindInt64(3, parsedEntry.at("created_at").get<int64_t>());
            st.bindInt64(4, parsedEntry.at("updated_at").get<int64_t>());
            st.bindText(5, dumpCompactJson(parsedEntry.at("payload")));
            st.stepDone(presetsDb_);
        } else {
            std::string rowId = (entryId.has_value() && !entryId->empty() && seenIds.insert(*entryId).second)
                ? *entryId
                : ("__unusable__:" + std::to_string(unusableSeq++));
            std::string normName;
            if (entryName.has_value()) {
                try {
                    normName = platform::normalizePresetNameUtf8(*entryName);
                } catch (const StoreError&) {
                    normName.clear();
                }
            }
            SqliteStmt st(presetsDb_,
                "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
                "VALUES(?1, ?2, 0, 0, '{}', 1, ?3);");
            st.bindText(1, rowId);
            st.bindText(2, normName);
            st.bindText(3, rawSlice);
            st.stepDone(presetsDb_);
        }
        ++lastSummary_.migratedPresetCount;
    }

    setMetaValue(presetsDb_, "legacy_migrated", "1");
    setMetaValue(presetsDb_, "bridge_json_sha256", hash::sha256Bytes(rawBytes.data(), rawBytes.size()));
    writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(presetsJsonPath_) + ".bak"));
    writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(presetsJsonPath_) + ".migrated"));
    lastSummary_.presetsMigrated = true;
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

void EditStoreSqlite::upsertEdit(const std::string& photoKey, const std::string& recordJson) {
    requireValidPhotoKey(photoKey);
    Json input = parseStrictJsonObject(recordJson, 2, "invalid_argument");
    normalizeNegativeZeroJson(input);

    Json identityJson = Json::object();
    Json canonicalState = Json::object();
    Json unknownSlices = Json::object();
    std::string platKind = "canonical";
    int64_t updatedAtMs = platform::currentUnixMillis();

    if (input.contains("identity") && input.at("identity").is_object()) {
        identityJson = input.at("identity");
    } else if (input.contains("Identity") && input.at("Identity").is_object()) {
        identityJson = input.at("Identity");
    }
    if (input.contains("unknown_slices") && input.at("unknown_slices").is_object()) {
        unknownSlices = input.at("unknown_slices");
    }
    if (input.contains("updated_at_ms") && input.at("updated_at_ms").is_number_integer()) {
        updatedAtMs = input.at("updated_at_ms").get<int64_t>();
    }

    auto stripEnvelopeKeysFromUnknownRecord = [](Json& unk) {
        if (unk.contains("record") && unk.at("record").is_object()) {
            Json& recUnk = unk.at("record");
            for (const char* k : {"identity", "Identity", "unknown_slices", "updated_at_ms",
                                  "source_kind", "source_note", "source_timestamp_ms", "provenance"}) {
                recUnk.erase(k);
            }
            if (recUnk.empty()) {
                unk.erase("record");
            }
        }
    };

    if (input.contains("Settings") && input.at("Settings").is_object()) {
        auto [canon, unk] = canonicalizeWindowsRecord(input);
        stripEnvelopeKeysFromUnknownRecord(unk);
        canonicalState = std::move(canon);
        stripKnownWave2UnknownSettings(unknownSlices, true);
        mergeUnknownSlices(unknownSlices, unk);
        platKind = "windows";
    } else if (input.contains("state") && input.at("state").is_object()) {
        auto [canon, unk] = canonicalizeAppleState(input.at("state"), platform_ == StorePlatform::IOS);
        canonicalState = std::move(canon);
        for (const auto& kv : input.items()) {
            if (kv.key() != "identity" && kv.key() != "state" &&
                kv.key() != "unknown_slices" && kv.key() != "updated_at_ms" &&
                kv.key() != "source_kind" && kv.key() != "source_note" &&
                kv.key() != "source_timestamp_ms" && kv.key() != "provenance") {
                unk["record_" + kv.key()] = kv.value();
            }
        }
        stripKnownWave2UnknownSettings(unknownSlices, false);
        mergeUnknownSlices(unknownSlices, unk);
        platKind = (platform_ == StorePlatform::IOS) ? "ios" : "macos";
        if (auto u = parseUpdatedAtMs(input.at("state")); u.has_value()) updatedAtMs = *u;
    } else if (input.contains("settings") && input.at("settings").is_object()) {
        auto [canon, unk] = canonicalizeAppleState(input, platform_ == StorePlatform::IOS);
        stripEnvelopeKeysFromUnknownRecord(unk);
        canonicalState = std::move(canon);
        stripKnownWave2UnknownSettings(unknownSlices, false);
        mergeUnknownSlices(unknownSlices, unk);
        if (auto u = parseUpdatedAtMs(input); u.has_value()) updatedAtMs = *u;
    } else {
        canonicalState = input;
        for (const char* k : {"identity", "Identity", "unknown_slices", "updated_at_ms",
                              "source_kind", "source_note", "source_timestamp_ms", "provenance"}) {
            canonicalState.erase(k);
        }
        stripKnownWave2UnknownSettings(unknownSlices, platform_ == StorePlatform::Windows);
    }

    const EditProvenance prov = parseAndValidateEditProvenance(
        input, EditProvenance{"user", "", updatedAtMs});
    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    const std::string idStr = dumpCompactJson(identityJson);
    const std::string stateStr = dumpCompactJson(canonicalState);
    const std::string unkStr = dumpCompactJson(unknownSlices);

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        std::string effectiveKey = photoKey;
        SqliteTx tx(editsDb_);
        if (platform_ == StorePlatform::Windows) {
            SqliteStmt findSt(editsDb_, "SELECT photo_key FROM edit_records WHERE lookup_key = ?1 LIMIT 1;");
            findSt.bindText(1, lookupKey);
            if (findSt.stepRow(editsDb_)) {
                effectiveKey = findSt.colText(0);
            }
        }
        SqliteStmt st(editsDb_,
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
        st.bindText(1, effectiveKey);
        st.bindText(2, lookupKey);
        st.bindText(3, platKind);
        st.bindText(4, idStr);
        st.bindText(5, stateStr);
        st.bindText(6, unkStr);
        st.bindInt64(7, updatedAtMs);
        st.bindText(8, prov.sourceKind);
        st.bindText(9, prov.sourceNote);
        st.bindInt64(10, prov.sourceTimestampMs);
        st.stepDone(editsDb_);
        seq = bumpNotifySeqInTxLocked(editsDb_);
        tx.commit();
    });
    writeNotifyFileLocked(editsNotifyPath_, seq);
}

bool EditStoreSqlite::getEdit(const std::string& photoKey, bool includeTombstone, EditRecordEntry& outEntry) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool found = false;
    executeWithEditsCorruptRecoveryLocked([&]() {
        const bool winMode = (platform_ == StorePlatform::Windows);
        const char* sql = winMode
            ? "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
              "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms, "
              "source_kind, source_note, source_timestamp_ms "
              "FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
            : "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
              "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms, "
              "source_kind, source_note, source_timestamp_ms "
              "FROM edit_records WHERE photo_key = ?1 LIMIT 1;";
        SqliteStmt st(editsDb_, sql);
        st.bindText(1, winMode ? asciiLower(photoKey) : photoKey);
        if (!st.stepRow(editsDb_)) {
            found = false;
            return;
        }
        const bool tombstone = st.colInt(7) != 0;
        if (tombstone && !includeTombstone) {
            found = false;
            return;
        }
        outEntry.photoKey = st.colText(0);
        outEntry.platformKind = st.colText(1);
        outEntry.identityJson = st.colText(2);
        outEntry.canonicalStateJson = st.colText(3);
        outEntry.unknownSlicesJson = st.colText(4);
        outEntry.rawUnusableBlob = st.colIsNull(5) ? "" : st.colText(5);
        outEntry.isUnusable = st.colInt(6) != 0;
        outEntry.deletedTombstone = tombstone;
        outEntry.updatedAtMs = st.colInt64(8);
        outEntry.sourceKind = st.colIsNull(9) ? "user" : st.colText(9);
        outEntry.sourceNote = st.colIsNull(10) ? "" : st.colText(10);
        outEntry.sourceTimestampMs = st.colIsNull(11) ? 0 : st.colInt64(11);
        found = true;
    });
    return found;
}

bool EditStoreSqlite::deleteEdit(const std::string& photoKey, bool writeTombstone, bool clearMigration) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    bool existed = false;
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        existed = false;
        seq = 0;
        std::string effectiveKey = photoKey;
        SqliteTx tx(editsDb_);
        {
            SqliteStmt findSt(editsDb_,
                platform_ == StorePlatform::Windows
                    ? "SELECT photo_key FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
                    : "SELECT photo_key FROM edit_records WHERE photo_key = ?1 LIMIT 1;");
            findSt.bindText(1, lookupKey);
            existed = findSt.stepRow(editsDb_);
            if (existed) {
                effectiveKey = findSt.colText(0);
            }
        }
        if (writeTombstone) {
            SqliteStmt st(editsDb_,
                "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
                "canonical_state_json, unknown_slices_json, raw_unusable_blob, is_unusable, "
                "deleted_tombstone, updated_at_ms, source_kind, source_note, source_timestamp_ms) "
                "VALUES(?1, ?2, ?3, '{}', '{}', '{}', NULL, 0, 1, ?4, 'user', '', 0) "
                "ON CONFLICT(photo_key) DO UPDATE SET "
                "lookup_key=excluded.lookup_key, deleted_tombstone=1, is_unusable=0, "
                "raw_unusable_blob=NULL, updated_at_ms=excluded.updated_at_ms, "
                "source_kind='user', source_note='', source_timestamp_ms=0;");
            st.bindText(1, effectiveKey);
            st.bindText(2, lookupKey);
            st.bindText(3, platform_ == StorePlatform::IOS ? "ios" : (platform_ == StorePlatform::Windows ? "windows" : "canonical"));
            st.bindInt64(4, platform::currentUnixMillis());
            st.stepDone(editsDb_);
        } else if (existed) {
            SqliteStmt delSt(editsDb_,
                platform_ == StorePlatform::Windows
                    ? "DELETE FROM edit_records WHERE lookup_key = ?1;"
                    : "DELETE FROM edit_records WHERE photo_key = ?1;");
            delSt.bindText(1, lookupKey);
            delSt.stepDone(editsDb_);
        }
        if (clearMigration) {
            SqliteStmt migDel(editsDb_,
                platform_ == StorePlatform::Windows
                    ? "DELETE FROM processing_migrations WHERE lookup_key = ?1;"
                    : "DELETE FROM processing_migrations WHERE photo_key = ?1;");
            migDel.bindText(1, lookupKey);
            migDel.stepDone(editsDb_);
        }
        if (existed || writeTombstone || clearMigration) {
            seq = bumpNotifySeqInTxLocked(editsDb_);
        }
        tx.commit();
    });
    if (seq > 0) {
        writeNotifyFileLocked(editsNotifyPath_, seq);
    }
    return existed;
}

std::string EditStoreSqlite::listEditsJson() {
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::string out;
    executeWithEditsCorruptRecoveryLocked([&]() {
        Json keys = Json::array();
        Json deleted = Json::array();
        Json unusable = Json::array();

        SqliteStmt st(editsDb_,
            "SELECT photo_key, is_unusable, deleted_tombstone FROM edit_records ORDER BY photo_key ASC;");
        while (st.stepRow(editsDb_)) {
            const std::string pk = st.colText(0);
            if (st.colInt(2) != 0) deleted.push_back(pk);
            else if (st.colInt(1) != 0) unusable.push_back(pk);
            else keys.push_back(pk);
        }
        out = dumpCompactJson(Json{
            {"keys", std::move(keys)},
            {"deleted", std::move(deleted)},
            {"unusable", std::move(unusable)},
        });
    });
    return out;
}

std::string EditStoreSqlite::exportEditsSnapshotJson() {
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::string out;
    executeWithEditsCorruptRecoveryLocked([&]() {
        Json records = Json::object();
        Json deleted = Json::array();
        Json unusable = Json::object();
        Json migrations = Json::object();

        {
            SqliteStmt st(editsDb_,
                "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
                "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms, "
                "source_kind, source_note, source_timestamp_ms "
                "FROM edit_records ORDER BY photo_key ASC;");
            while (st.stepRow(editsDb_)) {
                const std::string pk = st.colText(0);
                if (st.colInt(7) != 0) {
                    deleted.push_back(pk);
                } else if (st.colInt(6) != 0) {
                    unusable[pk] = st.colText(5);
                } else {
                    records[pk] = {
                        {"platform_kind", st.colText(1)},
                        {"identity", Json::parse(st.colText(2))},
                        {"state", Json::parse(st.colText(3))},
                        {"unknown_slices", Json::parse(st.colText(4))},
                        {"updated_at_ms", st.colInt64(8)},
                        {"source_kind", st.colIsNull(9) ? "user" : st.colText(9)},
                        {"source_note", st.colIsNull(10) ? "" : st.colText(10)},
                        {"source_timestamp_ms", st.colIsNull(11) ? 0 : st.colInt64(11)},
                    };
                }
            }
        }
        {
            SqliteStmt st(editsDb_, "SELECT photo_key, migration_json FROM processing_migrations ORDER BY photo_key ASC;");
            while (st.stepRow(editsDb_)) {
                migrations[st.colText(0)] = Json::parse(st.colText(1));
            }
        }

        Json rootUnknown = Json::object();
        const std::string unkStr = getMetaValue(editsDb_, "root_unknown_json");
        if (!unkStr.empty()) {
            try {
                rootUnknown = Json::parse(unkStr);
                normalizeNegativeZeroJson(rootUnknown);
            } catch (...) {}
        }

        int64_t snapshotCount = 0;
        {
            SqliteStmt stSnap(editsDb_, "SELECT count(*) FROM edit_snapshots;");
            if (stSnap.stepRow(editsDb_)) {
                snapshotCount = stSnap.colInt64(0);
            }
        }

        out = dumpCompactJson(Json{
            {"schema_version", 1},
            {"notify_seq", std::stoull(getMetaValue(editsDb_, "notify_seq", "0"))},
            {"snapshot_count", snapshotCount},
            {"records", std::move(records)},
            {"deleted", std::move(deleted)},
            {"unusable", std::move(unusable)},
            {"processing_migrations", std::move(migrations)},
            {"root_unknown", std::move(rootUnknown)},
        });
    });
    return out;
}

void EditStoreSqlite::upsertProcessingMigration(const std::string& photoKey, const std::string& migrationJson) {
    requireValidPhotoKey(photoKey);
    (void)parseStrictJsonObject(migrationJson, 2, "invalid_argument");

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        seq = 0;
        std::string effectiveKey = photoKey;
        SqliteTx tx(editsDb_);
        if (platform_ == StorePlatform::Windows) {
            SqliteStmt findSt(editsDb_, "SELECT photo_key FROM processing_migrations WHERE lookup_key = ?1 LIMIT 1;");
            findSt.bindText(1, lookupKey);
            if (findSt.stepRow(editsDb_)) {
                effectiveKey = findSt.colText(0);
            }
        }
        SqliteStmt st(editsDb_,
            "INSERT INTO processing_migrations(photo_key, lookup_key, migration_json) VALUES(?1, ?2, ?3) "
            "ON CONFLICT(photo_key) DO UPDATE SET lookup_key=excluded.lookup_key, migration_json=excluded.migration_json;");
        st.bindText(1, effectiveKey);
        st.bindText(2, lookupKey);
        st.bindText(3, migrationJson);
        st.stepDone(editsDb_);
        seq = bumpNotifySeqInTxLocked(editsDb_);
        tx.commit();
    });
    writeNotifyFileLocked(editsNotifyPath_, seq);
}

bool EditStoreSqlite::getProcessingMigration(const std::string& photoKey, std::string& outMigrationJson) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool found = false;
    executeWithEditsCorruptRecoveryLocked([&]() {
        const bool winMode = (platform_ == StorePlatform::Windows);
        SqliteStmt st(editsDb_,
            winMode
                ? "SELECT migration_json FROM processing_migrations WHERE lookup_key = ?1 LIMIT 1;"
                : "SELECT migration_json FROM processing_migrations WHERE photo_key = ?1 LIMIT 1;");
        st.bindText(1, winMode ? asciiLower(photoKey) : photoKey);
        if (!st.stepRow(editsDb_)) {
            found = false;
            return;
        }
        outMigrationJson = st.colText(0);
        found = true;
    });
    return found;
}

std::string EditStoreSqlite::createEditSnapshotJson(const std::string& requestJson, const PresetCallbacks& callbacks) {
    const Json req = parseStrictJsonObject(requestJson, 2, "invalid_argument");

    if (!req.contains("photo_key") || !req.at("photo_key").is_string()) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires nonempty string 'photo_key'");
    }
    const std::string photoKey = req.at("photo_key").get<std::string>();
    requireValidPhotoKey(photoKey);

    if (!req.contains("rendition") || !req.at("rendition").is_string()) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires string 'rendition' ('sdr' or 'hdr')");
    }
    const std::string rendition = req.at("rendition").get<std::string>();
    if (rendition != "sdr" && rendition != "hdr") {
        throw StoreError(2, "invalid_argument", "Snapshot rendition must be 'sdr' or 'hdr'");
    }

    if (!req.contains("name") || !req.at("name").is_string()) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires string 'name'");
    }
    const std::string rawName = req.at("name").get<std::string>();
    const std::string normalizedName = platform::normalizePresetNameUtf8(rawName);
    if (normalizedName.empty() || hasControlChars(normalizedName)) {
        throw StoreError(2, "invalid_argument", "Snapshot name cannot be empty or contain control characters");
    }

    Json rawPayload;
    const bool hasPayloadObj = req.contains("payload");
    const bool hasPayloadStr = req.contains("payload_json");
    if (hasPayloadObj == hasPayloadStr) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires exactly one of 'payload' object or 'payload_json' string");
    }
    if (hasPayloadObj) {
        if (!req.at("payload").is_object()) {
            throw StoreError(2, "invalid_argument", "Snapshot 'payload' must be a JSON object");
        }
        rawPayload = req.at("payload");
    } else {
        if (!req.at("payload_json").is_string()) {
            throw StoreError(2, "invalid_argument", "Snapshot 'payload_json' must be a JSON string");
        }
        rawPayload = parseStrictJsonObject(req.at("payload_json").get<std::string>(), 2, "invalid_argument");
    }

    Json canonicalPayload = canonicalizeAndValidateSnapshotPayload(rawPayload, rendition, platform_ == StorePlatform::IOS);

    int64_t schemaVersion = 0;
    if (req.contains("schema_version") && !req.at("schema_version").is_null()) {
        if (!isStrictIntJson(req.at("schema_version"), schemaVersion) || schemaVersion < 1 || schemaVersion > 25) {
            throw StoreError(2, "invalid_argument", "Snapshot schema_version must be an integer in 1..25");
        }
    } else if (canonicalPayload.at("settings").contains("schemaVersion")) {
        schemaVersion = canonicalPayload.at("settings").at("schemaVersion").get<int64_t>();
    } else {
        schemaVersion = 25;
    }

    std::optional<std::string> requestedId;
    if (req.contains("snapshot_id") && !req.at("snapshot_id").is_null()) {
        if (!req.at("snapshot_id").is_string() || !isCanonicalUuidLower(req.at("snapshot_id").get<std::string>())) {
            throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
        }
        requestedId = req.at("snapshot_id").get<std::string>();
    }

    const int64_t defaultNowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
    int64_t createdAt = defaultNowMs;
    if (req.contains("created_at") && !req.at("created_at").is_null()) {
        if (!isStrictIntJson(req.at("created_at"), createdAt) || createdAt < 0) {
            throw StoreError(2, "invalid_argument", "created_at must be a non-negative integer");
        }
    } else if (req.contains("created_at_ms") && !req.at("created_at_ms").is_null()) {
        if (!isStrictIntJson(req.at("created_at_ms"), createdAt) || createdAt < 0) {
            throw StoreError(2, "invalid_argument", "created_at_ms must be a non-negative integer");
        }
    }
    int64_t updatedAt = createdAt;
    if (req.contains("updated_at") && !req.at("updated_at").is_null()) {
        if (!isStrictIntJson(req.at("updated_at"), updatedAt) || updatedAt < createdAt) {
            throw StoreError(2, "invalid_argument", "updated_at must be >= created_at");
        }
    } else if (req.contains("updated_at_ms") && !req.at("updated_at_ms").is_null()) {
        if (!isStrictIntJson(req.at("updated_at_ms"), updatedAt) || updatedAt < createdAt) {
            throw StoreError(2, "invalid_argument", "updated_at_ms must be >= created_at");
        }
    }
    if (createdAt < 0) {
        throw StoreError(2, "invalid_argument", "created_at must be non-negative");
    }

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    const std::string payloadStr = dumpCompactJson(canonicalPayload);

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    uint64_t seq = 0;
    std::string outJson;
    executeWithEditsCorruptRecoveryLocked([&]() {
        // Enforce unique healthy name within (lookup_key, rendition)
        {
            SqliteStmt dupSt(editsDb_,
                "SELECT 1 FROM edit_snapshots "
                "WHERE lookup_key = ?1 AND rendition = ?2 AND name = ?3 AND is_unusable = 0 LIMIT 1;");
            dupSt.bindText(1, lookupKey);
            dupSt.bindText(2, rendition);
            dupSt.bindText(3, normalizedName);
            if (dupSt.stepRow(editsDb_)) {
                throw StoreError(2, "invalid_argument",
                    "Snapshot '" + normalizedName + "' already exists for this photo and rendition");
            }
        }

        auto idExists = [&](const std::string& cand) -> bool {
            SqliteStmt idSt(editsDb_, "SELECT 1 FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
            idSt.bindText(1, cand);
            return idSt.stepRow(editsDb_);
        };

        std::string sid;
        if (requestedId.has_value()) {
            if (idExists(*requestedId)) {
                throw StoreError(2, "invalid_argument", "Snapshot id already exists: " + *requestedId);
            }
            sid = *requestedId;
        } else {
            for (int attempt = 0; attempt < 16; ++attempt) {
                const std::string cand = callbacks.generateUuid ? callbacks.generateUuid() : platform::generateUuidV4Lowercase();
                if (isCanonicalUuidLower(cand) && !idExists(cand)) {
                    sid = cand;
                    break;
                }
            }
            if (sid.empty()) {
                throw StoreError(6, "output_io_error", "Failed to allocate unique snapshot UUID");
            }
        }

        {
            SqliteTx tx(editsDb_);
            SqliteStmt insSt(editsDb_,
                "INSERT INTO edit_snapshots("
                "  snapshot_id, photo_key, lookup_key, rendition, name, schema_version, "
                "  payload_json, created_at, updated_at, is_unusable, raw_unusable_blob"
                ") VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, 0, NULL);");
            insSt.bindText(1, sid);
            insSt.bindText(2, photoKey);
            insSt.bindText(3, lookupKey);
            insSt.bindText(4, rendition);
            insSt.bindText(5, normalizedName);
            insSt.bindInt64(6, schemaVersion);
            insSt.bindText(7, payloadStr);
            insSt.bindInt64(8, createdAt);
            insSt.bindInt64(9, updatedAt);
            insSt.stepDone(editsDb_);
            seq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }

        outJson = dumpCompactJson(snapshotEntryToJson(
            sid, photoKey, rendition, normalizedName, schemaVersion, canonicalPayload, createdAt, updatedAt));
    });

    writeNotifyFileLocked(editsNotifyPath_, seq);
    return outJson;
}

std::string EditStoreSqlite::ensureAutoSnapshotInTxLocked(
    const std::string& photoKey,
    const std::string& lookupKey,
    const std::optional<std::string>& preEditRecordJson,
    const AutoSnapshotOptions& options,
    bool& outCreated,
    const PresetCallbacks& callbacks) {
    outCreated = false;
    if (!options.enabled) {
        return "";
    }

    std::string rendition = options.rendition.empty()
        ? inferRenditionFromRecordJson(preEditRecordJson)
        : options.rendition;
    if (rendition != "sdr" && rendition != "hdr") {
        throw StoreError(2, "invalid_argument", "Snapshot rendition must be 'sdr' or 'hdr'");
    }

    std::string sessionMetaKey;
    if (!options.sessionId.empty()) {
        if (options.sessionId.size() > 256 ||
            options.sessionId.find('\0') != std::string::npos ||
            !isValidUtf8Strict(options.sessionId) ||
            hasControlChars(options.sessionId)) {
            throw StoreError(2, "invalid_argument", "snapshot_session_id must be valid UTF-8 <= 256 bytes without control characters");
        }
        sessionMetaKey = "auto_snap_session:" + options.sessionId + ":" + rendition + ":" + lookupKey;
        const std::string existingSid = getMetaValue(editsDb_, sessionMetaKey.c_str());
        if (!existingSid.empty()) {
            SqliteStmt chkSt(editsDb_,
                "SELECT 1 FROM edit_snapshots "
                "WHERE snapshot_id = ?1 AND lookup_key = ?2 AND rendition = ?3 AND is_unusable = 0 LIMIT 1;");
            chkSt.bindText(1, existingSid);
            chkSt.bindText(2, lookupKey);
            chkSt.bindText(3, rendition);
            if (chkSt.stepRow(editsDb_)) {
                if (options.outSnapshotId) {
                    *options.outSnapshotId = existingSid;
                }
                return existingSid;
            }
        }
    }

    Json rawPayload;
    if (preEditRecordJson.has_value() && !preEditRecordJson->empty()) {
        rawPayload = Json::parse(*preEditRecordJson);
    } else if (rendition == "hdr") {
        rawPayload = Json{{"settings", Json{{"schemaVersion", 25}, {"hdr", Json{{"mode", "hdr"}, {"hdr_processing_version", 1}}}}}};
    } else {
        rawPayload = Json{{"settings", Json{{"schemaVersion", 25}}}};
    }

    const Json canonicalPayload = canonicalizeAndValidateSnapshotPayload(
        rawPayload, rendition, options.isIos || (platform_ == StorePlatform::IOS));

    int64_t schemaVersion = 25;
    if (canonicalPayload.at("settings").contains("schemaVersion")) {
        schemaVersion = canonicalPayload.at("settings").at("schemaVersion").get<int64_t>();
    }

    auto nameExists = [&](const std::string& candName) -> bool {
        SqliteStmt dupSt(editsDb_,
            "SELECT 1 FROM edit_snapshots "
            "WHERE lookup_key = ?1 AND rendition = ?2 AND name = ?3 AND is_unusable = 0 LIMIT 1;");
        dupSt.bindText(1, lookupKey);
        dupSt.bindText(2, rendition);
        dupSt.bindText(3, candName);
        return dupSt.stepRow(editsDb_);
    };

    std::string chosenName;
    if (!options.snapshotName.empty()) {
        chosenName = platform::normalizePresetNameUtf8(options.snapshotName);
        if (chosenName.empty() || hasControlChars(chosenName)) {
            throw StoreError(2, "invalid_argument", "Snapshot name cannot be empty or contain control characters");
        }
        if (nameExists(chosenName)) {
            throw StoreError(2, "invalid_argument",
                "Snapshot '" + chosenName + "' already exists for this photo and rendition");
        }
    } else {
        const std::string baseName = "Before agent edit";
        chosenName = baseName;
        int suffix = 2;
        while (nameExists(chosenName)) {
            chosenName = baseName + " (" + std::to_string(suffix++) + ")";
        }
    }

    auto idExists = [&](const std::string& cand) -> bool {
        SqliteStmt idSt(editsDb_, "SELECT 1 FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
        idSt.bindText(1, cand);
        return idSt.stepRow(editsDb_);
    };
    std::string sid;
    for (int attempt = 0; attempt < 16; ++attempt) {
        const std::string cand = callbacks.generateUuid ? callbacks.generateUuid() : platform::generateUuidV4Lowercase();
        if (isCanonicalUuidLower(cand) && !idExists(cand)) {
            sid = cand;
            break;
        }
    }
    if (sid.empty()) {
        throw StoreError(6, "output_io_error", "Failed to allocate unique snapshot UUID");
    }

    const int64_t createdAt = (options.createdAtMs > 0)
        ? options.createdAtMs
        : (callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis());
    const std::string payloadStr = dumpCompactJson(canonicalPayload);

    SqliteStmt insSt(editsDb_,
        "INSERT INTO edit_snapshots("
        "  snapshot_id, photo_key, lookup_key, rendition, name, schema_version, "
        "  payload_json, created_at, updated_at, is_unusable, raw_unusable_blob"
        ") VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, 0, NULL);");
    insSt.bindText(1, sid);
    insSt.bindText(2, photoKey);
    insSt.bindText(3, lookupKey);
    insSt.bindText(4, rendition);
    insSt.bindText(5, chosenName);
    insSt.bindInt64(6, schemaVersion);
    insSt.bindText(7, payloadStr);
    insSt.bindInt64(8, createdAt);
    insSt.bindInt64(9, createdAt);
    insSt.stepDone(editsDb_);

    if (!sessionMetaKey.empty()) {
        setMetaValue(editsDb_, sessionMetaKey.c_str(), sid);
    }
    outCreated = true;
    if (options.outSnapshotId) {
        *options.outSnapshotId = sid;
    }
    return sid;
}

std::string EditStoreSqlite::ensurePreAgentAutoSnapshot(
    const std::string& photoKey,
    const AutoSnapshotOptions& options,
    const PresetCallbacks& callbacks) {
    requireValidPhotoKey(photoKey);
    if (!options.enabled) {
        return "";
    }

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::string sid;
    uint64_t seq = 0;
    bool created = false;
    executeWithEditsCorruptRecoveryLocked([&]() {
        created = false;
        seq = 0;
        std::string effectivePhotoKey = photoKey;
        std::optional<std::string> preEditRecordJson;
        {
            SqliteStmt rdSt(editsDb_,
                platform_ == StorePlatform::Windows
                    ? "SELECT photo_key, unknown_slices_json, canonical_state_json, identity_json, is_unusable, deleted_tombstone "
                      "FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
                    : "SELECT photo_key, unknown_slices_json, canonical_state_json, identity_json, is_unusable, deleted_tombstone "
                      "FROM edit_records WHERE photo_key = ?1 LIMIT 1;");
            rdSt.bindText(1, lookupKey);
            if (rdSt.stepRow(editsDb_)) {
                effectivePhotoKey = rdSt.colText(0);
                const bool tombstone = rdSt.colInt(5) != 0;
                if (!tombstone) {
                    if (rdSt.colInt(4) != 0) {
                        throw StoreError(6, "output_io_error", "Corrupt or unsupported record for " + photoKey + " in edits store");
                    }
                    std::string rawSlice;
                    try {
                        const Json unk = Json::parse(rdSt.colText(1));
                        if (unk.is_object() && unk.contains("raw_bridge_slice") && unk.at("raw_bridge_slice").is_string()) {
                            rawSlice = unk.at("raw_bridge_slice").get<std::string>();
                        }
                    } catch (...) {
                    }
                    if (!rawSlice.empty()) {
                        preEditRecordJson = std::move(rawSlice);
                    } else {
                        const Json stJ = Json::parse(rdSt.colText(2));
                        if (platform_ == StorePlatform::Windows) {
                            const Json idJ = Json::parse(rdSt.colText(3));
                            preEditRecordJson = dumpCompactJson(buildWindowsFallbackRecordFromCanonical(idJ, stJ));
                        } else {
                            preEditRecordJson = dumpCompactJson(Json{{"state", stJ}});
                        }
                    }
                }
            }
        }

        SqliteTx tx(editsDb_);
        sid = ensureAutoSnapshotInTxLocked(effectivePhotoKey, lookupKey, preEditRecordJson, options, created, callbacks);
        if (created) {
            seq = bumpNotifySeqInTxLocked(editsDb_);
        }
        tx.commit();
    });
    if (created && seq > 0) {
        writeNotifyFileLocked(editsNotifyPath_, seq);
    }
    return sid;
}

std::string EditStoreSqlite::listEditSnapshotsJson(const std::string& photoKey, const std::string& rendition) {
    requireValidPhotoKey(photoKey);
    if (!rendition.empty() && rendition != "sdr" && rendition != "hdr") {
        throw StoreError(2, "invalid_argument", "Snapshot rendition filter must be 'sdr', 'hdr', or empty");
    }

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::optional<uint64_t> quarantineSeq;
    std::string outJson;
    executeWithEditsCorruptRecoveryLocked([&]() {
        quarantineSeq.reset();
        Json healthy = Json::array();
        Json quarantined = Json::array();

        struct PendingQuarantine {
            int64_t rowid = 0;
            std::string rawBlob;
        };
        std::vector<PendingQuarantine> toQuarantine;

        const char* sql = rendition.empty()
            ? "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
              "created_at, updated_at, is_unusable, raw_unusable_blob "
              "FROM edit_snapshots WHERE lookup_key = ?1 ORDER BY created_at ASC, snapshot_id ASC;"
            : "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
              "created_at, updated_at, is_unusable, raw_unusable_blob "
              "FROM edit_snapshots WHERE lookup_key = ?1 AND rendition = ?2 ORDER BY created_at ASC, snapshot_id ASC;";

        {
            SqliteStmt st(editsDb_, sql);
            st.bindText(1, lookupKey);
            if (!rendition.empty()) {
                st.bindText(2, rendition);
            }
            while (st.stepRow(editsDb_)) {
                const int64_t rowid = st.colInt64(0);
                const std::string sid = st.colText(1);
                const std::string pKey = st.colText(2);
                const std::string lKey = st.colText(3);
                const std::string rend = st.colText(4);
                const std::string name = st.colText(5);
                const int64_t schemaVer = st.colInt64(6);
                const std::string payloadRaw = st.colText(7);
                const int64_t createdAt = st.colInt64(8);
                const int64_t updatedAt = st.colInt64(9);
                const bool isUnusable = st.colInt(10) != 0;
                const bool hasRawBlob = !st.colIsNull(11);
                const std::string existingRawBlob = hasRawBlob ? st.colText(11) : "";
                const std::string expectedLookup = pKey.empty() ? std::string() : makeLookupKey(pKey, platform_);

                Json parsedPayload;
                std::string reason;
                if (validateSnapshotRow(sid, pKey, lKey, expectedLookup, rend, name, schemaVer, payloadRaw,
                                        createdAt, updatedAt, isUnusable, parsedPayload, reason)) {
                    healthy.push_back(snapshotEntryToJson(
                        sid, pKey, rend, name, schemaVer, parsedPayload, createdAt, updatedAt));
                } else {
                    const std::string fallbackBlob = (reason == "corrupt_payload_json")
                        ? payloadRaw
                        : dumpSafeJson(Json{
                            {"reason", reason},
                            {"snapshot_id", sanitizeUtf8StringField(sid)},
                            {"photo_key", sanitizeUtf8StringField(pKey)},
                            {"lookup_key", sanitizeUtf8StringField(lKey)},
                            {"name", sanitizeUtf8StringField(name)},
                            {"schema_version", schemaVer},
                            {"created_at", createdAt},
                            {"updated_at", updatedAt},
                            {"payload_json", safeRawUnusableBlobForJson(payloadRaw)},
                        });
                    const std::string effectiveRawBlob = hasRawBlob ? existingRawBlob : fallbackBlob;
                    if (!isUnusable) {
                        toQuarantine.push_back(PendingQuarantine{rowid, fallbackBlob});
                    }
                    quarantined.push_back(Json{
                        {"snapshot_id", sanitizeUtf8StringField(sid)},
                        {"photo_key", sanitizeUtf8StringField(pKey)},
                        {"rendition", sanitizeUtf8StringField(rend)},
                        {"name", sanitizeUtf8StringField(name)},
                        {"reason", reason},
                        {"raw_unusable_blob", safeRawUnusableBlobForJson(effectiveRawBlob)},
                    });
                }
            }
        }

        if (!toQuarantine.empty()) {
            SqliteTx tx(editsDb_);
            SqliteStmt upSt(editsDb_,
                "UPDATE edit_snapshots "
                "SET is_unusable = 1, raw_unusable_blob = COALESCE(raw_unusable_blob, ?2) "
                "WHERE rowid = ?1;");
            for (const auto& item : toQuarantine) {
                upSt.reset();
                upSt.bindInt64(1, item.rowid);
                upSt.bindText(2, item.rawBlob);
                upSt.stepDone(editsDb_);
            }
            quarantineSeq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }

        outJson = dumpSafeJson(Json{
            {"schema_version", 2},
            {"photo_key", photoKey},
            {"rendition", rendition.empty() ? Json(nullptr) : Json(rendition)},
            {"snapshots", std::move(healthy)},
            {"quarantined", std::move(quarantined)},
        });
    });

    if (quarantineSeq.has_value()) {
        writeNotifyFileLocked(editsNotifyPath_, *quarantineSeq);
    }
    return outJson;
}

bool EditStoreSqlite::getEditSnapshotJson(const std::string& snapshotId, std::string& outSnapshotJson) {
    if (snapshotId.empty()) {
        throw StoreError(2, "invalid_argument", "snapshot_id cannot be empty");
    }
    requireValidUtf8(snapshotId, "snapshot_id");

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool foundHealthy = false;
    bool foundCorrupt = false;
    std::optional<uint64_t> quarantineSeq;

    executeWithEditsCorruptRecoveryLocked([&]() {
        foundHealthy = false;
        foundCorrupt = false;
        quarantineSeq.reset();

        SqliteStmt st(editsDb_,
            "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
            "created_at, updated_at, is_unusable "
            "FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
        st.bindText(1, snapshotId);
        if (!st.stepRow(editsDb_)) {
            if (!isCanonicalUuidLower(snapshotId)) {
                throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
            }
            return;
        }

        const int64_t rowid = st.colInt64(0);
        const std::string sid = st.colText(1);
        const std::string pKey = st.colText(2);
        const std::string lKey = st.colText(3);
        const std::string rend = st.colText(4);
        const std::string name = st.colText(5);
        const int64_t schemaVer = st.colInt64(6);
        const std::string payloadRaw = st.colText(7);
        const int64_t createdAt = st.colInt64(8);
        const int64_t updatedAt = st.colInt64(9);
        const bool isUnusable = st.colInt(10) != 0;
        const std::string expectedLookup = pKey.empty() ? std::string() : makeLookupKey(pKey, platform_);

        Json parsedPayload;
        std::string reason;
        if (validateSnapshotRow(sid, pKey, lKey, expectedLookup, rend, name, schemaVer, payloadRaw,
                                createdAt, updatedAt, isUnusable, parsedPayload, reason)) {
            outSnapshotJson = dumpCompactJson(snapshotEntryToJson(
                sid, pKey, rend, name, schemaVer, parsedPayload, createdAt, updatedAt));
            foundHealthy = true;
            return;
        }

        if (!isUnusable) {
            const std::string fallbackBlob = (reason == "corrupt_payload_json")
                ? payloadRaw
                : dumpSafeJson(Json{
                    {"reason", reason},
                    {"snapshot_id", sanitizeUtf8StringField(sid)},
                    {"photo_key", sanitizeUtf8StringField(pKey)},
                    {"lookup_key", sanitizeUtf8StringField(lKey)},
                    {"name", sanitizeUtf8StringField(name)},
                    {"schema_version", schemaVer},
                    {"created_at", createdAt},
                    {"updated_at", updatedAt},
                    {"payload_json", safeRawUnusableBlobForJson(payloadRaw)},
                });
            SqliteTx tx(editsDb_);
            SqliteStmt upSt(editsDb_,
                "UPDATE edit_snapshots "
                "SET is_unusable = 1, raw_unusable_blob = COALESCE(raw_unusable_blob, ?2) "
                "WHERE rowid = ?1;");
            upSt.bindInt64(1, rowid);
            upSt.bindText(2, fallbackBlob);
            upSt.stepDone(editsDb_);
            quarantineSeq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }
        foundCorrupt = true;
    });

    if (quarantineSeq.has_value()) {
        writeNotifyFileLocked(editsNotifyPath_, *quarantineSeq);
    }
    if (foundCorrupt) {
        throw StoreError(3, "io_error", "Snapshot is corrupt and quarantined");
    }
    return foundHealthy;
}

std::string EditStoreSqlite::renameEditSnapshotJson(
    const std::string& snapshotId,
    const std::string& newName,
    const PresetCallbacks& callbacks) {
    if (snapshotId.empty()) {
        throw StoreError(2, "invalid_argument", "snapshot_id cannot be empty");
    }
    requireValidUtf8(snapshotId, "snapshot_id");
    const std::string normalizedName = platform::normalizePresetNameUtf8(newName);
    if (normalizedName.empty() || hasControlChars(normalizedName)) {
        throw StoreError(2, "invalid_argument", "Snapshot name cannot be empty or contain control characters");
    }

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::optional<uint64_t> quarantineSeq;
    bool foundCorrupt = false;
    uint64_t writeSeq = 0;
    std::string outJson;

    executeWithEditsCorruptRecoveryLocked([&]() {
        quarantineSeq.reset();
        foundCorrupt = false;
        writeSeq = 0;

        SqliteStmt st(editsDb_,
            "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
            "created_at, updated_at, is_unusable "
            "FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
        st.bindText(1, snapshotId);
        if (!st.stepRow(editsDb_)) {
            if (!isCanonicalUuidLower(snapshotId)) {
                throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
            }
            throw StoreError(2, "invalid_argument", "Snapshot not found: " + snapshotId);
        }

        const int64_t rowid = st.colInt64(0);
        const std::string sid = st.colText(1);
        const std::string pKey = st.colText(2);
        const std::string lKey = st.colText(3);
        const std::string rend = st.colText(4);
        const std::string oldName = st.colText(5);
        const int64_t schemaVer = st.colInt64(6);
        const std::string payloadRaw = st.colText(7);
        const int64_t createdAt = st.colInt64(8);
        const int64_t oldUpdatedAt = st.colInt64(9);
        const bool isUnusable = st.colInt(10) != 0;

        const std::string expectedLookup = pKey.empty() ? std::string() : makeLookupKey(pKey, platform_);
        Json parsedPayload;
        std::string reason;
        if (!validateSnapshotRow(sid, pKey, lKey, expectedLookup, rend, oldName, schemaVer, payloadRaw,
                                 createdAt, oldUpdatedAt, isUnusable, parsedPayload, reason)) {
            if (!isUnusable) {
                const std::string fallbackBlob = (reason == "corrupt_payload_json")
                    ? payloadRaw
                    : dumpSafeJson(Json{
                        {"reason", reason},
                        {"snapshot_id", sanitizeUtf8StringField(sid)},
                        {"photo_key", sanitizeUtf8StringField(pKey)},
                        {"lookup_key", sanitizeUtf8StringField(lKey)},
                        {"name", sanitizeUtf8StringField(oldName)},
                        {"schema_version", schemaVer},
                        {"created_at", createdAt},
                        {"updated_at", oldUpdatedAt},
                        {"payload_json", safeRawUnusableBlobForJson(payloadRaw)},
                    });
                SqliteTx tx(editsDb_);
                SqliteStmt upSt(editsDb_,
                    "UPDATE edit_snapshots "
                    "SET is_unusable = 1, raw_unusable_blob = COALESCE(raw_unusable_blob, ?2) "
                    "WHERE rowid = ?1;");
                upSt.bindInt64(1, rowid);
                upSt.bindText(2, fallbackBlob);
                upSt.stepDone(editsDb_);
                quarantineSeq = bumpNotifySeqInTxLocked(editsDb_);
                tx.commit();
            }
            foundCorrupt = true;
            return;
        }

        {
            SqliteStmt dupSt(editsDb_,
                "SELECT 1 FROM edit_snapshots "
                "WHERE lookup_key = ?1 AND rendition = ?2 AND name = ?3 AND is_unusable = 0 AND snapshot_id != ?4 LIMIT 1;");
            dupSt.bindText(1, lKey);
            dupSt.bindText(2, rend);
            dupSt.bindText(3, normalizedName);
            dupSt.bindText(4, sid);
            if (dupSt.stepRow(editsDb_)) {
                throw StoreError(2, "invalid_argument",
                    "Snapshot '" + normalizedName + "' already exists for this photo and rendition");
            }
        }

        const int64_t nowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
        const int64_t newUpdatedAt = std::max<int64_t>(nowMs, oldUpdatedAt + 1);
        {
            SqliteTx tx(editsDb_);
            SqliteStmt updSt(editsDb_,
                "UPDATE edit_snapshots SET name = ?1, updated_at = ?2 WHERE snapshot_id = ?3;");
            updSt.bindText(1, normalizedName);
            updSt.bindInt64(2, newUpdatedAt);
            updSt.bindText(3, sid);
            updSt.stepDone(editsDb_);
            writeSeq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }

        outJson = dumpCompactJson(snapshotEntryToJson(
            sid, pKey, rend, normalizedName, schemaVer, parsedPayload, createdAt, newUpdatedAt));
    });

    if (quarantineSeq.has_value()) {
        writeNotifyFileLocked(editsNotifyPath_, *quarantineSeq);
    }
    if (foundCorrupt) {
        throw StoreError(3, "io_error", "Snapshot is corrupt and quarantined");
    }
    if (writeSeq > 0) {
        writeNotifyFileLocked(editsNotifyPath_, writeSeq);
    }
    return outJson;
}

bool EditStoreSqlite::deleteEditSnapshot(const std::string& snapshotId) {
    if (snapshotId.empty()) {
        throw StoreError(2, "invalid_argument", "snapshot_id cannot be empty");
    }
    requireValidUtf8(snapshotId, "snapshot_id");

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool deleted = false;
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        deleted = false;
        seq = 0;
        {
            SqliteStmt findSt(editsDb_, "SELECT 1 FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
            findSt.bindText(1, snapshotId);
            deleted = findSt.stepRow(editsDb_);
        }
        if (!deleted) {
            if (!isCanonicalUuidLower(snapshotId)) {
                throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
            }
            return;
        }
        SqliteTx tx(editsDb_);
        SqliteStmt delSt(editsDb_, "DELETE FROM edit_snapshots WHERE snapshot_id = ?1;");
        delSt.bindText(1, snapshotId);
        delSt.stepDone(editsDb_);
        seq = bumpNotifySeqInTxLocked(editsDb_);
        tx.commit();
    });
    if (seq > 0) {
        writeNotifyFileLocked(editsNotifyPath_, seq);
    }
    return deleted;
}

std::string EditStoreSqlite::upsertPresetJson(const std::string& presetJson, const PresetCallbacks& callbacks) {
    const Json req = parseStrictJsonObject(presetJson, 2, "invalid_argument");
    if (!req.contains("name") || !req.at("name").is_string()) {
        throw StoreError(2, "invalid_argument", "Preset upsert requires string 'name'");
    }
    if (!req.contains("payload") || !req.at("payload").is_object()) {
        throw StoreError(2, "invalid_argument", "Preset upsert requires object 'payload'");
    }
    const std::string normalizedName = platform::normalizePresetNameUtf8(req.at("name").get<std::string>());
    if (normalizedName.empty()) {
        throw StoreError(2, "invalid_argument", "Preset name cannot be empty");
    }
    const bool overwrite = req.value("overwrite", false);
    std::optional<std::string> requestedId;
    if (req.contains("id") && !req.at("id").is_null()) {
        if (!req.at("id").is_string() || !isCanonicalUuidLower(req.at("id").get<std::string>())) {
            throw StoreError(2, "invalid_argument", "Preset id must be lowercase UUIDv4");
        }
        requestedId = req.at("id").get<std::string>();
    }

    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    uint64_t seq = 0;
    std::string outJson;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        // Check normalized name collision against unusable entries (presets.name is NFC-normalized at migration)
        {
            SqliteStmt st(presetsDb_, "SELECT 1 FROM presets WHERE is_unusable = 1 AND name = ?1 LIMIT 1;");
            st.bindText(1, normalizedName);
            if (st.stepRow(presetsDb_)) {
                throw StoreError(2, "invalid_argument",
                    "Preset name conflicts with an unreadable future entry: " + normalizedName);
            }
        }

        // Check existing readable entry by normalized name
        std::optional<std::string> existingId;
        int64_t existingCreatedAt = 0;
        int64_t existingUpdatedAt = 0;
        {
            SqliteStmt st(presetsDb_,
                "SELECT id, created_at, updated_at FROM presets WHERE is_unusable = 0 AND name = ?1 LIMIT 1;");
            st.bindText(1, normalizedName);
            if (st.stepRow(presetsDb_)) {
                existingId = st.colText(0);
                existingCreatedAt = st.colInt64(1);
                existingUpdatedAt = st.colInt64(2);
            }
        }

        const int64_t nowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
        std::string pid;
        std::string action;
        int64_t createdAt = nowMs;
        int64_t updatedAt = nowMs;

        if (existingId.has_value()) {
            if (!overwrite) {
                throw StoreError(2, "invalid_argument",
                    "Preset '" + normalizedName + "' already exists; pass overwrite=true to update");
            }
            pid = *existingId;
            createdAt = existingCreatedAt;
            updatedAt = std::max<int64_t>(nowMs, existingUpdatedAt + 1);
            action = "updated";
        } else {
            auto isIdForbidden = [&](const std::string& cand) -> bool {
                {
                    SqliteStmt rSt(presetsDb_, "SELECT 1 FROM retired_preset_ids WHERE id = ?1 LIMIT 1;");
                    rSt.bindText(1, cand);
                    if (rSt.stepRow(presetsDb_)) return true;
                }
                {
                    SqliteStmt pSt(presetsDb_, "SELECT 1 FROM presets WHERE id = ?1 LIMIT 1;");
                    pSt.bindText(1, cand);
                    if (pSt.stepRow(presetsDb_)) return true;
                }
                return false;
            };
            if (requestedId.has_value()) {
                if (isIdForbidden(*requestedId)) {
                    throw StoreError(2, "invalid_argument", "Preset id is retired or already in use");
                }
                pid = *requestedId;
            } else {
                for (int attempt = 0; attempt < 16; ++attempt) {
                    const std::string cand = callbacks.generateUuid ? callbacks.generateUuid() : platform::generateUuidV4Lowercase();
                    if (isCanonicalUuidLower(cand) && !isIdForbidden(cand)) {
                        pid = cand;
                        break;
                    }
                }
                if (pid.empty()) {
                    throw StoreError(6, "output_io_error", "Failed to allocate unique preset UUID");
                }
            }
            if (req.contains("created_at")) {
                if (!isStrictIntJson(req.at("created_at"), createdAt) || createdAt < 0) {
                    throw StoreError(2, "invalid_argument", "created_at must be a non-negative integer");
                }
            }
            if (req.contains("updated_at")) {
                if (!isStrictIntJson(req.at("updated_at"), updatedAt) || updatedAt < createdAt) {
                    throw StoreError(2, "invalid_argument", "updated_at must be >= created_at");
                }
            }
            action = "created";
        }

        Json fullEntry = {
            {"id", pid},
            {"name", normalizedName},
            {"created_at", createdAt},
            {"updated_at", updatedAt},
            {"payload", req.at("payload")},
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
            st.bindText(1, pid);
            st.bindText(2, normalizedName);
            st.bindInt64(3, createdAt);
            st.bindInt64(4, updatedAt);
            st.bindText(5, dumpCompactJson(fullEntry.at("payload")));
            st.stepDone(presetsDb_);
            seq = bumpNotifySeqInTxLocked(presetsDb_);
            tx.commit();
        }

        outJson = dumpCompactJson(Json{
            {"action", action},
            {"id", pid},
            {"name", normalizedName},
            {"created_at", createdAt},
            {"updated_at", updatedAt},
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


} // namespace store
} // namespace sony2fuji
