#include "domain/store/edit_store_sqlite_raii.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#if !defined(_WIN32)
#include <sys/stat.h>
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

}
}
