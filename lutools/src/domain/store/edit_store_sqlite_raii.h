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
enum class SqliteHeaderProbe {
    Valid,
    Corrupt,
    Unreadable,
};

enum class DbOpenOutcome {
    Ok,
    Corrupt,
    FailedIo,
};

// 统一判定“确认损坏”与“临时打不开/IO 失败”：
// 只有文件可读但头/长度不对、SQLITE_CORRUPT/SQLITE_NOTADB、quick_check 失败、
// 缺表或版本号不认得才返回 Corrupt；权限、IO、忙碌等一律返回 FailedIo，原库不动。
DbOpenOutcome openAndValidateStoreDb(
    const std::filesystem::path& dbPath,
    bool isEdits,
    bool noCkptOnClose,
    bool existedBeforeOpen,
    sqlite3*& db,
    bool& outSchemaReady,
    std::string& outErr);

SqliteHeaderProbe probeSqliteHeader100(const std::filesystem::path& p, std::string* outReason = nullptr);
bool hasSqliteHeader100(const std::filesystem::path& p);
std::string readFileStatSignature(const std::filesystem::path& p, uint64_t& outSize);

}
}
