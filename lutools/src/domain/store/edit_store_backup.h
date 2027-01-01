#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

struct sqlite3;

namespace sony2fuji {
namespace store {

enum class StoreDomain;

// 每日备份保留份数上限（每个库各自保留最近 10 份）。
inline constexpr size_t kDailyBackupKeepCount = 10;

// edits.db store_meta 中保存待消费恢复提示的键名。
inline constexpr const char* kPendingRecoveryNoticeMetaKey = "pending_recovery_notice";

enum class BackupStatus {
    Created = 0,
    AlreadyExists = 1,
    SkippedEmpty = 2,
    SkippedUnchanged = 3,
    Failed = 4,
};

struct DomainBackupResult {
    BackupStatus status = BackupStatus::SkippedEmpty;
    std::string date;        // 本地日期 YYYY-MM-DD
    std::string backupPath;  // 备份文件 UTF-8 路径（创建或已存在时非空）
    std::string diagnostic;  // 失败时的诊断说明，成功或跳过时为空
};

struct StoreBackupResult {
    DomainBackupResult edits;
    DomainBackupResult presets;
};

struct StoreRecoveryNotice {
    bool hasNotice = false;
    bool recoveredFromBackup = false;
    std::string backupDate;       // 从备份恢复时为备份日期 YYYY-MM-DD，否则为空
    std::string quarantinedFile;  // 被隔离的损坏库文件名（与原库在同一目录）
};

enum class BackupPrepareOutcome {
    Prepared = 0,        // 已从完好备份做出校验通过、元数据写好的临时文件
    NoUsableBackup = 1,  // 没有备份，或所有候选备份本身损坏/结构不合法
    FailedIo = 2,        // 存在完好备份，但写临时文件等 I/O 失败（坏库必须留在原地）
};

struct PreparedBackupRestore {
    BackupPrepareOutcome outcome = BackupPrepareOutcome::NoUsableBackup;
    std::filesystem::path stagedTmpPath;
    std::filesystem::path backupPath;
    std::string backupDate;
    uint64_t newNotifySeq = 0;
    std::string diagnostic;
};

std::string currentLocalDateIso();
bool isValidIsoDate(const std::string& date);
uint64_t readNotifyFileSequence(const std::filesystem::path& notifyPath) noexcept;

// 对单个数据库按需做当天备份：独立只读连接、检查剩余磁盘空间、先写临时文件并通过 quick_check 后改名、
// 空库或较上一份备份无改动时不备份、保留最近 10 份且不删刚建那一份、任何失败只记录诊断而不抛异常。
DomainBackupResult backupSqliteDatabaseIfDue(
    const std::filesystem::path& dbPath,
    StoreDomain domain,
    const std::string& dateOverride = "") noexcept;

// 恢复第一阶段（挪走坏库之前调用）：按日期从新到旧找到第一份完好备份并做好临时文件。
PreparedBackupRestore prepareDatabaseRestoreFromBackup(
    const std::filesystem::path& dbPath,
    const std::filesystem::path& notifyPath,
    StoreDomain domain) noexcept;

// 恢复第二阶段（坏库及其 -wal/-shm/-journal 均已挪走后调用）：将临时文件原子换上并写 .notify。
bool commitPreparedBackupRestore(
    const std::filesystem::path& stagedTmpPath,
    const std::filesystem::path& dbPath,
    const std::filesystem::path& notifyPath,
    uint64_t newNotifySeq,
    std::string& outErr) noexcept;

void cleanupPreparedBackupTemp(const std::filesystem::path& stagedTmpPath) noexcept;
void setBackupCommitFailOnceForTesting(bool failOnce) noexcept;

const char* backupStatusToString(BackupStatus status) noexcept;

}
}
