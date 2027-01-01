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

// 返回当前本地日期（YYYY-MM-DD）。
std::string currentLocalDateIso();

// 校验 YYYY-MM-DD 格式与合法日历日期。
bool isValidIsoDate(const std::string& date);

// 读取 .edits.notify / .presets.notify 里的序号；不存在或无法解析时返回 0。
uint64_t readNotifyFileSequence(const std::filesystem::path& notifyPath) noexcept;

// 对单个数据库按需做当天备份：独立只读连接、先写临时文件并通过 quick_check 后改名、
// 空库或较上一份备份无改动时不备份、保留最近 10 份、任何失败只记录诊断而不抛异常。
DomainBackupResult backupSqliteDatabaseIfDue(
    const std::filesystem::path& dbPath,
    StoreDomain domain,
    const std::string& dateOverride = "") noexcept;

// 在损坏库已被隔离之后、新建空库之前，按日期从新到旧查找第一份通过 quick_check
// 且表结构合法的备份，复制到目标库路径（原备份不动），跳过旧 JSON 迁移并推进通知序号。
bool tryRestoreDatabaseFromBackup(
    const std::filesystem::path& dbPath,
    const std::filesystem::path& notifyPath,
    StoreDomain domain,
    std::string& outRestoredDate,
    uint64_t& outNewNotifySeq) noexcept;

// 将备份状态枚举转成稳定的 JSON 字符串。
const char* backupStatusToString(BackupStatus status) noexcept;

}
}
