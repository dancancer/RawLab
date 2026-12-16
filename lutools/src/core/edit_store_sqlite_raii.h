#pragma once

#include "platform/file_lock.h"
#include "sqlite3.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace sony2fuji {
namespace store {

constexpr uint64_t kAlwaysHashBridgeThresholdBytes = 64u * 1024u;
constexpr int kJsonBridgeMirrorMaxRecords = 128;

struct SqliteCorruptError : public platform::StoreError {
    explicit SqliteCorruptError(const std::string& msg)
        : platform::StoreError(6, "output_io_error", msg) {}
};

bool isSqliteCorruptRc(int rc);
[[noreturn]] void throwSqliteError(int rc, const std::string& msg);

class SqliteStmt {
public:
    SqliteStmt(sqlite3* db, const char* sql);
    ~SqliteStmt();
    SqliteStmt(const SqliteStmt&) = delete;
    SqliteStmt& operator=(const SqliteStmt&) = delete;

    sqlite3_stmt* get() const noexcept { return stmt_; }

    void reset();
    void bindText(int idx, const std::string& val);
    void bindNull(int idx);
    void bindInt64(int idx, int64_t val);
    void bindInt(int idx, int val);
    bool stepRow(sqlite3* db);
    void stepDone(sqlite3* db);
    std::string colText(int col) const;
    bool colIsNull(int col) const;
    int64_t colInt64(int col) const;
    int colInt(int col) const;

private:
    sqlite3_stmt* stmt_ = nullptr;
};

void execSql(sqlite3* db, const char* sql);

class SqliteTx {
public:
    explicit SqliteTx(sqlite3* db);
    ~SqliteTx();
    SqliteTx(const SqliteTx&) = delete;
    SqliteTx& operator=(const SqliteTx&) = delete;

    void commit();

private:
    sqlite3* db_ = nullptr;
    bool active_ = false;
};

std::string getMetaValue(sqlite3* db, const char* key, const std::string& fallback = "");
void setMetaValue(sqlite3* db, const char* key, const std::string& value);
std::string utcTimestampCompact();
bool isSymlinkCheck(const std::filesystem::path& p);
void writeBackupBytesOnce(const std::string& rawBytes, const std::filesystem::path& backupFile);
bool hasSqliteHeader100(const std::filesystem::path& p);
std::string readFileStatSignature(const std::filesystem::path& p, uint64_t& outSize);

} // namespace store
} // namespace sony2fuji
