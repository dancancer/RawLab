#include "domain/store/edit_store_sqlite_raii.h"

#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <set>
#include <utility>
#include <vector>
#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace sony2fuji {
namespace store {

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

namespace {
std::atomic<uint64_t> g_sqliteTextBytesRead{0};
}

uint64_t sqliteTextBytesReadForTesting() noexcept {
    return g_sqliteTextBytesRead.load(std::memory_order_relaxed);
}

void resetSqliteTextBytesReadForTesting() noexcept {
    g_sqliteTextBytesRead.store(0u, std::memory_order_relaxed);
}

std::string SqliteStmt::colText(int col) const {
    const unsigned char* p = sqlite3_column_text(stmt_, col);
    const int bytes = sqlite3_column_bytes(stmt_, col);
    if (!p || bytes <= 0) return "";
    g_sqliteTextBytesRead.fetch_add(static_cast<uint64_t>(bytes), std::memory_order_relaxed);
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

namespace {

std::mutex gQuickCheckMutex;
std::set<std::pair<uint64_t, uint64_t>> gQuickCheckedFiles;
std::atomic<uint64_t> gQuickCheckRuns{0};
std::atomic<HeaderReadHookFn> gHeaderReadHook{nullptr};

bool hasProcessQuickChecked(const OpenFileIdentity& id) noexcept {
    if (!id.valid) return false;
    std::lock_guard<std::mutex> lk(gQuickCheckMutex);
    return gQuickCheckedFiles.count({id.dev, id.ino}) > 0;
}

void markProcessQuickChecked(const OpenFileIdentity& id) noexcept {
    if (!id.valid) return;
    std::lock_guard<std::mutex> lk(gQuickCheckMutex);
    gQuickCheckedFiles.insert({id.dev, id.ino});
}

enum class StoreVersionCheck {
    Valid,
    Future,
    Invalid,
};

// 两个库共用同一版本号判断：正整数且大于当前上限视为更新版本写的库，原库不动。
StoreVersionCheck checkStoreVersionString(const std::string& verStr, int maxSupported) noexcept {
    if (verStr.empty()) return StoreVersionCheck::Invalid;
    for (unsigned char c : verStr) {
        if (!std::isdigit(c)) return StoreVersionCheck::Invalid;
    }
    try {
        const unsigned long long v = std::stoull(verStr);
        if (v == 0ull) return StoreVersionCheck::Invalid;
        if (v > static_cast<unsigned long long>(maxSupported)) return StoreVersionCheck::Future;
        return StoreVersionCheck::Valid;
    } catch (...) {
        // 全是数字却溢出 uint64，必然大于当前支持版本。
        return StoreVersionCheck::Future;
    }
}

int readHeaderBytesNative(const std::filesystem::path& p, char* buf, size_t cap, bool& outIoError, std::string& outErr) {
    outIoError = false;
    if (const auto hook = gHeaderReadHook.load(std::memory_order_acquire)) {
        const int n = hook(p, buf, cap, outIoError);
        if (outIoError) outErr = "Injected header read I/O error";
        return n;
    }
#if defined(_WIN32)
    HANDLE h = ::CreateFileW(
        p.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        outIoError = true;
        outErr = "CreateFileW failed with error " + std::to_string(::GetLastError());
        return -1;
    }
    size_t total = 0;
    while (total < cap) {
        DWORD got = 0;
        if (!::ReadFile(h, buf + total, static_cast<DWORD>(cap - total), &got, nullptr)) {
            const DWORD err = ::GetLastError();
            ::CloseHandle(h);
            outIoError = true;
            outErr = "ReadFile failed with error " + std::to_string(err);
            return -1;
        }
        if (got == 0) break;
        total += got;
    }
    ::CloseHandle(h);
    return static_cast<int>(total);
#else
    const int fd = ::open(p.c_str(), O_RDONLY);
    if (fd < 0) {
        outIoError = true;
        outErr = std::strerror(errno);
        return -1;
    }
    size_t total = 0;
    while (total < cap) {
        const ssize_t n = ::read(fd, buf + total, cap - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int saved = errno;
            ::close(fd);
            outIoError = true;
            outErr = std::strerror(saved);
            return -1;
        }
        if (n == 0) break;
        total += static_cast<size_t>(n);
    }
    ::close(fd);
    return static_cast<int>(total);
#endif
}

DbOpenOutcome validateExistingStoreSchema(
    sqlite3* db,
    bool isEdits,
    const OpenFileIdentity& fileId,
    bool& outSchemaReady,
    std::string& outErr) {
    int totalTables = 0;
    {
        SqliteStmt stAll(db, "SELECT count(*) FROM sqlite_master WHERE type='table';");
        if (stAll.stepRow(db)) totalTables = stAll.colInt(0);
    }
    if (totalTables == 0) {
        return DbOpenOutcome::Ok;
    }

    // 同一文件（设备号+inode）在本进程只做一次整库 quick_check。
    if (!hasProcessQuickChecked(fileId)) {
        gQuickCheckRuns.fetch_add(1, std::memory_order_relaxed);
        SqliteStmt qc(db, "PRAGMA quick_check(1);");
        if (!qc.stepRow(db) || qc.colText(0) != "ok") {
            outErr = "SQLite quick_check failed";
            return DbOpenOutcome::Corrupt;
        }
        markProcessQuickChecked(fileId);
    }

    if (isEdits) {
        SqliteStmt stReq(db,
            "SELECT count(*) FROM sqlite_master WHERE type='table' "
            "AND name IN ('store_meta','edit_records','processing_migrations');");
        if (!stReq.stepRow(db) || stReq.colInt(0) != 3) {
            outErr = "Missing required edits tables";
            return DbOpenOutcome::Corrupt;
        }
        const std::string schemaVer = getMetaValue(db, "schema_version");
        const StoreVersionCheck vc = checkStoreVersionString(schemaVer, 2);
        if (vc == StoreVersionCheck::Future) {
            outErr = "edits.db was created by a newer version of RawLab (schema_version=" +
                     schemaVer + ", supported <= 2); please update RawLab";
            return DbOpenOutcome::UnsupportedVersion;
        }
        if (vc == StoreVersionCheck::Invalid) {
            outErr = "Unrecognized edits schema_version";
            return DbOpenOutcome::Corrupt;
        }
        SqliteStmt stSnap(db,
            "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='edit_snapshots';");
        const bool hasSnapshotsTable = stSnap.stepRow(db) && stSnap.colInt(0) == 1;
        bool hasProvenanceCols = false;
        if (schemaVer == "2" && hasSnapshotsTable) {
            SqliteStmt stCols(db, "PRAGMA table_info(edit_records);");
            bool hasKind = false, hasNote = false, hasTs = false;
            while (stCols.stepRow(db)) {
                const std::string colName = stCols.colText(1);
                if (colName == "source_kind") hasKind = true;
                else if (colName == "source_note") hasNote = true;
                else if (colName == "source_timestamp_ms") hasTs = true;
            }
            hasProvenanceCols = hasKind && hasNote && hasTs;
        }
        SqliteStmt stIdentity(db,
            "SELECT count(*) FROM sqlite_master WHERE type='table' "
            "AND name IN ('edit_fingerprints','displaced_edits');");
        const bool hasIdentityTables = stIdentity.stepRow(db) && stIdentity.colInt(0) == 2;
        outSchemaReady = (schemaVer == "2") && hasSnapshotsTable && hasProvenanceCols && hasIdentityTables;
        return DbOpenOutcome::Ok;
    }

    SqliteStmt stReq(db,
        "SELECT count(*) FROM sqlite_master WHERE type='table' "
        "AND name IN ('store_meta','presets','retired_preset_ids');");
    if (!stReq.stepRow(db) || stReq.colInt(0) != 3) {
        outErr = "Missing required presets tables";
        return DbOpenOutcome::Corrupt;
    }
    const std::string regVer = getMetaValue(db, "registry_version");
    if (!regVer.empty()) {
        const StoreVersionCheck vc = checkStoreVersionString(regVer, 1);
        if (vc == StoreVersionCheck::Future) {
            outErr = "presets.db was created by a newer version of RawLab (registry_version=" +
                     regVer + ", supported <= 1); please update RawLab";
            return DbOpenOutcome::UnsupportedVersion;
        }
        outSchemaReady = (vc == StoreVersionCheck::Valid);
    } else {
        outSchemaReady = false;
    }
    return DbOpenOutcome::Ok;
}

}  // namespace

OpenFileIdentity readFileDeviceInode(const std::filesystem::path& p) noexcept {
    OpenFileIdentity out;
#if defined(_WIN32)
    HANDLE h = ::CreateFileW(
        p.c_str(),
        0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) return out;
    BY_HANDLE_FILE_INFORMATION info{};
    if (::GetFileInformationByHandle(h, &info)) {
        out.valid = true;
        out.dev = static_cast<uint64_t>(info.dwVolumeSerialNumber);
        out.ino = (static_cast<uint64_t>(info.nFileIndexHigh) << 32) |
                  static_cast<uint64_t>(info.nFileIndexLow);
    }
    ::CloseHandle(h);
#else
    struct stat st{};
    if (::stat(p.c_str(), &st) == 0) {
        out.valid = true;
        out.dev = static_cast<uint64_t>(st.st_dev);
        out.ino = static_cast<uint64_t>(st.st_ino);
    }
#endif
    return out;
}

void clearProcessQuickChecked(const OpenFileIdentity& id) noexcept {
    if (!id.valid) return;
    std::lock_guard<std::mutex> lk(gQuickCheckMutex);
    gQuickCheckedFiles.erase({id.dev, id.ino});
}

void closeIfDiskFileReplaced(
    const std::filesystem::path& dbPath,
    sqlite3*& dbHandle,
    uint64_t& dev,
    uint64_t& ino,
    bool& idValid) {
#if !defined(_WIN32)
    if (!dbHandle || !idValid) return;
    const OpenFileIdentity cur = readFileDeviceInode(dbPath);
    if (!cur.valid || cur.dev != dev || cur.ino != ino) {
        sqlite3_close_v2(dbHandle);
        dbHandle = nullptr;
        dev = 0;
        ino = 0;
        idValid = false;
    }
#else
    (void)dbPath;
    (void)dbHandle;
    (void)dev;
    (void)ino;
    (void)idValid;
#endif
}

void quarantineCorruptDbFiles(
    const std::filesystem::path& dbPath,
    sqlite3*& dbHandle,
    std::string& outQuarantinedName) {
    if (dbHandle) {
        sqlite3_close_v2(dbHandle);
        dbHandle = nullptr;
    }
    clearProcessQuickChecked(readFileDeviceInode(dbPath));

    const std::string ts = utcTimestampCompact();
    const std::string base = platform::pathToUtf8(dbPath.filename()) + ".corrupt-" + ts;
    const std::filesystem::path parent = dbPath.parent_path();
    std::filesystem::path target = parent / platform::pathFromUtf8(base);
    int suffix = 1;
    std::error_code ec;
    auto targetSlotBusy = [&](const std::filesystem::path& cand) {
        const std::string candUtf8 = platform::pathToUtf8(cand);
        for (const char* sfx : {"", "-wal", "-shm", "-journal"}) {
            std::error_code chkEc;
            const auto st = std::filesystem::symlink_status(platform::pathFromUtf8(candUtf8 + sfx), chkEc);
            if (!chkEc && std::filesystem::exists(st)) return true;
        }
        return false;
    };
    while (targetSlotBusy(target)) {
        target = parent / platform::pathFromUtf8(base + "-" + std::to_string(suffix++));
    }

    // 先挪走 -wal/-shm/-journal，最后挪走主库；任一步失败立即回滚已挪文件，绝不留旧 WAL。
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> toMove;
    const std::string srcBaseUtf8 = platform::pathToUtf8(dbPath);
    const std::string dstBaseUtf8 = platform::pathToUtf8(target);
    for (const char* sidecar : {"-wal", "-shm", "-journal"}) {
        const auto srcSidecar = platform::pathFromUtf8(srcBaseUtf8 + sidecar);
        const auto st = std::filesystem::symlink_status(srcSidecar, ec);
        if (!ec && std::filesystem::exists(st)) {
            toMove.emplace_back(srcSidecar, platform::pathFromUtf8(dstBaseUtf8 + sidecar));
        }
    }
    {
        const auto st = std::filesystem::symlink_status(dbPath, ec);
        if (!ec && std::filesystem::exists(st)) {
            toMove.emplace_back(dbPath, target);
        }
    }

    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> moved;
    for (const auto& [src, dst] : toMove) {
        std::filesystem::rename(src, dst, ec);
        if (ec) {
            const std::string errMsg = ec.message();
            for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
                std::error_code rbEc;
                std::filesystem::rename(it->second, it->first, rbEc);
            }
            throw StoreError(6, "output_io_error", "Cannot quarantine corrupt DB: " + errMsg);
        }
        moved.emplace_back(src, dst);
    }
    outQuarantinedName = platform::pathToUtf8(target.filename());
}

uint64_t quickCheckRunCountForTesting() noexcept {
    return gQuickCheckRuns.load(std::memory_order_relaxed);
}

void resetProcessQuickCheckCacheForTesting() noexcept {
    std::lock_guard<std::mutex> lk(gQuickCheckMutex);
    gQuickCheckedFiles.clear();
    gQuickCheckRuns.store(0, std::memory_order_relaxed);
}

void setHeaderReadHookForTesting(HeaderReadHookFn hook) noexcept {
    gHeaderReadHook.store(hook, std::memory_order_release);
}

SqliteHeaderProbe probeSqliteHeader100(const std::filesystem::path& p, std::string* outReason) {
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    if (ec) {
        if (outReason) *outReason = ec.message();
        return SqliteHeaderProbe::Unreadable;
    }
    if (!std::filesystem::exists(st) || !std::filesystem::is_regular_file(st)) {
        if (outReason) *outReason = "Database path is not a readable regular file";
        return SqliteHeaderProbe::Unreadable;
    }
    const uintmax_t fileSize = std::filesystem::file_size(p, ec);
    if (ec) {
        if (outReason) *outReason = ec.message();
        return SqliteHeaderProbe::Unreadable;
    }

    char hdr[100]{};
    bool ioErr = false;
    std::string readErr;
    const int n = readHeaderBytesNative(p, hdr, sizeof(hdr), ioErr, readErr);
    if (ioErr || n < 0) {
        if (outReason) *outReason = readErr.empty() ? "I/O error while reading database header" : readErr;
        return SqliteHeaderProbe::Unreadable;
    }
    // 文件长度本身 >= 100 字节却没读满 100 字节：属于短读/I/O 错误，绝不当作损坏。
    if (fileSize >= 100 && n < 100) {
        if (outReason) *outReason = "Short read while reading database header";
        return SqliteHeaderProbe::Unreadable;
    }
    if (n < 100) {
        return SqliteHeaderProbe::Corrupt;
    }
    static constexpr char kMagic[16] = {'S','Q','L','i','t','e',' ','f','o','r','m','a','t',' ','3','\0'};
    if (std::memcmp(hdr, kMagic, 16) != 0) {
        return SqliteHeaderProbe::Corrupt;
    }
    return SqliteHeaderProbe::Valid;
}

bool hasSqliteHeader100(const std::filesystem::path& p) {
    return probeSqliteHeader100(p) == SqliteHeaderProbe::Valid;
}

void removeOrphanSidecarsOrThrow(const std::filesystem::path& dbPath) {
    std::error_code rmEc;
    for (const char* suf : {"-wal", "-shm", "-journal"}) {
        const auto sp = platform::pathFromUtf8(platform::pathToUtf8(dbPath) + suf);
        if (std::filesystem::exists(sp, rmEc) && !rmEc) {
            std::filesystem::remove(sp, rmEc);
            if (rmEc) {
                throw StoreError(6, "output_io_error", "Cannot clear stale sidecar: " + rmEc.message());
            }
        }
    }
}

DbOpenOutcome openAndValidateStoreDb(
    const std::filesystem::path& dbPath,
    bool isEdits,
    bool noCkptOnClose,
    bool existedBeforeOpen,
    sqlite3*& db,
    bool& outSchemaReady,
    std::string& outErr) {
    outSchemaReady = false;
    outErr.clear();

    auto closeNoCkpt = [&]() {
        if (db) {
            // 失败或高版本拒绝时关闭连接前禁用 checkpoint，保证原库一字节不动。
            sqlite3_db_config(db, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
            sqlite3_close_v2(db);
            db = nullptr;
        }
    };

    OpenFileIdentity fileId{};
    if (existedBeforeOpen) {
        const SqliteHeaderProbe probe = probeSqliteHeader100(dbPath, &outErr);
        if (probe == SqliteHeaderProbe::Unreadable) {
            return DbOpenOutcome::FailedIo;
        }
        if (probe == SqliteHeaderProbe::Corrupt) {
            outErr = "Invalid or truncated SQLite database header";
            return DbOpenOutcome::Corrupt;
        }
        fileId = readFileDeviceInode(dbPath);
    }

    const std::string utf8Path = platform::pathToUtf8(dbPath);
    const int rc = sqlite3_open_v2(
        utf8Path.c_str(),
        &db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (rc != SQLITE_OK || !db) {
        outErr = db ? sqlite3_errmsg(db) : ("sqlite3_open_v2 failed: " + std::to_string(rc));
        closeNoCkpt();
        return isSqliteCorruptRc(rc) ? DbOpenOutcome::Corrupt : DbOpenOutcome::FailedIo;
    }

    try {
        if (noCkptOnClose) {
            sqlite3_db_config(db, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
        }
        execSql(db, "PRAGMA busy_timeout=5000;");
        execSql(db, "PRAGMA foreign_keys=ON;");
        if (existedBeforeOpen) {
            const DbOpenOutcome schemaRes =
                validateExistingStoreSchema(db, isEdits, fileId, outSchemaReady, outErr);
            if (schemaRes != DbOpenOutcome::Ok) {
                closeNoCkpt();
                return schemaRes;
            }
        }
        bool alreadyWal = false;
        if (existedBeforeOpen) {
            SqliteStmt jm(db, "PRAGMA journal_mode;");
            if (jm.stepRow(db)) {
                std::string mode = jm.colText(0);
                for (char& ch : mode) {
                    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                }
                alreadyWal = (mode == "wal");
            }
        }
        if (!alreadyWal) {
            execSql(db, "PRAGMA journal_mode=WAL;");
        }
        execSql(db, "PRAGMA synchronous=NORMAL;");
        return DbOpenOutcome::Ok;
    } catch (const SqliteCorruptError& e) {
        outErr = e.what();
        clearProcessQuickChecked(fileId);
        closeNoCkpt();
        return DbOpenOutcome::Corrupt;
    } catch (const StoreError& e) {
        outErr = e.what();
        closeNoCkpt();
        return DbOpenOutcome::FailedIo;
    }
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

}
}
