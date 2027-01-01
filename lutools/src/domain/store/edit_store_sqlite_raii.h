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
    UnsupportedVersion,
};

struct OpenFileIdentity {
    bool valid = false;
    uint64_t dev = 0;
    uint64_t ino = 0;
    bool operator==(const OpenFileIdentity& o) const noexcept {
        return valid && o.valid && dev == o.dev && ino == o.ino;
    }
};

// 读取文件设备号与 inode（Windows 使用卷序列号与文件索引）；失败时 valid == false。
OpenFileIdentity readFileDeviceInode(const std::filesystem::path& p) noexcept;

// 隔离损坏数据库及其 -wal/-shm/-journal 附属文件（先挪附属文件再挪主库，任一步失败回滚）。
void quarantineCorruptDbFiles(
    const std::filesystem::path& dbPath,
    sqlite3*& dbHandle,
    std::string& outQuarantinedName);

// 主库文件缺失、即将从备份恢复前清理遗留的 -wal/-shm/-journal 旁路文件；清理不动则抛错避免新库套上旧日志。
void removeOrphanSidecarsOrThrow(const std::filesystem::path& dbPath);

// POSIX 下持锁核对磁盘上当前文件的 (dev, ino) 与打开时是否一致，不一致则关掉旧句柄以便重开。
void closeIfDiskFileReplaced(
    const std::filesystem::path& dbPath,
    sqlite3*& dbHandle,
    uint64_t& dev,
    uint64_t& ino,
    bool& idValid);

// 清除进程级 quick_check 缓存里的单个文件记录（隔离或出错时调用）。
void clearProcessQuickChecked(const OpenFileIdentity& id) noexcept;

// 仅用于测试：读取本进程累计执行 PRAGMA quick_check(1) 的次数与清空缓存。
uint64_t quickCheckRunCountForTesting() noexcept;
void resetProcessQuickCheckCacheForTesting() noexcept;

// 仅用于测试：注入文件头读取钩子以模拟短读/I/O 出错（返回读取字节数，outIoError 置 true 表示 I/O 错误）。
using HeaderReadHookFn = int (*)(const std::filesystem::path& p, char* buf, size_t cap, bool& outIoError);
void setHeaderReadHookForTesting(HeaderReadHookFn hook) noexcept;

// 统一判定“确认损坏”、“版本更新不支持”与“临时打不开/IO 失败”：
// 只有文件可读但长度本来不足 100 字节/魔数不对、SQLITE_CORRUPT/SQLITE_NOTADB、quick_check 失败、
// 缺表或非数字版本号才返回 Corrupt；更高版本号返回 UnsupportedVersion（原库一字节不动）；
// 读到一半出错、权限、IO、忙碌等一律返回 FailedIo，原库不动。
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
