#include "domain/store/edit_store_backup.h"

#include "domain/store/edit_store_sqlite.h"
#include "domain/store/edit_store_sqlite_raii.h"
#include "platform/file_lock.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <limits>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace sony2fuji {
namespace store {

namespace {

struct ScopedSqliteDb {
    sqlite3* db = nullptr;
    ~ScopedSqliteDb() { close(); }
    int close() {
        if (!db) return SQLITE_OK;
        const int rc = sqlite3_close_v2(db);
        db = nullptr;
        return rc;
    }
};

struct ScopedTempDbCleanup {
    std::filesystem::path path;
    bool active = true;

    explicit ScopedTempDbCleanup(std::filesystem::path p) : path(std::move(p)) {}
    ~ScopedTempDbCleanup() {
        if (!active || path.empty()) return;
        removePathAndSidecars(path);
    }

    static void removeSidecars(const std::filesystem::path& basePath) noexcept {
        std::error_code ec;
        const std::string baseUtf8 = platform::pathToUtf8(basePath);
        for (const char* suffix : {"-wal", "-shm", "-journal"}) {
            std::filesystem::remove(platform::pathFromUtf8(baseUtf8 + suffix), ec);
        }
    }

    static void removePathAndSidecars(const std::filesystem::path& basePath) noexcept {
        std::error_code ec;
        std::filesystem::remove(basePath, ec);
        removeSidecars(basePath);
    }
};

const char* backupPrefixForDomain(StoreDomain domain) noexcept {
    return domain == StoreDomain::Edits ? "edits" : "presets";
}

bool isLeapYear(int year) noexcept {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

int daysInMonth(int year, int month) noexcept {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 0;
    if (month == 2 && isLeapYear(year)) return 29;
    return kDays[month - 1];
}

bool parseBackupFilename(const std::string& filename, const std::string& prefix, std::string& outDate) {
    if (filename.size() != prefix.size() + 14u) return false;
    if (filename.compare(0, prefix.size(), prefix) != 0 || filename[prefix.size()] != '-') return false;
    if (filename.compare(filename.size() - 3u, 3u, ".db") != 0) return false;
    const std::string datePart = filename.substr(prefix.size() + 1u, 10u);
    if (!isValidIsoDate(datePart)) return false;
    outDate = datePart;
    return true;
}

struct BackupFileEntry {
    std::string date;
    std::filesystem::path path;
};

std::vector<BackupFileEntry> listMatchingBackupFiles(const std::filesystem::path& backupsDir, StoreDomain domain) {
    std::vector<BackupFileEntry> entries;
    std::error_code ec;
    const auto dirSt = std::filesystem::symlink_status(backupsDir, ec);
    if (ec || !std::filesystem::exists(dirSt) || std::filesystem::is_symlink(dirSt) || !std::filesystem::is_directory(dirSt)) {
        return entries;
    }
    const std::string prefix = backupPrefixForDomain(domain);
    for (const auto& item : std::filesystem::directory_iterator(backupsDir, ec)) {
        if (ec) break;
        std::error_code itemEc;
        const auto itemSt = std::filesystem::symlink_status(item.path(), itemEc);
        if (itemEc || std::filesystem::is_symlink(itemSt) || !std::filesystem::is_regular_file(itemSt)) continue;
        std::string date;
        if (parseBackupFilename(platform::pathToUtf8(item.path().filename()), prefix, date)) {
            entries.push_back(BackupFileEntry{std::move(date), item.path()});
        }
    }
    return entries;
}

void pruneOldBackups(
    const std::filesystem::path& backupsDir,
    StoreDomain domain,
    const std::filesystem::path& protectedPath) noexcept {
    try {
        auto entries = listMatchingBackupFiles(backupsDir, domain);
        if (entries.size() <= kDailyBackupKeepCount) {
            return;
        }
        std::sort(entries.begin(), entries.end(), [](const BackupFileEntry& a, const BackupFileEntry& b) {
            return a.date < b.date;
        });
        size_t toDelete = entries.size() - kDailyBackupKeepCount;
        for (const auto& entry : entries) {
            if (toDelete == 0) break;
            // 绝不删除本次刚生成的备份文件。
            if (!protectedPath.empty() && entry.path == protectedPath) {
                continue;
            }
            std::error_code ec;
            std::filesystem::remove(entry.path, ec);
            --toDelete;
        }
    } catch (...) {
    }
}

bool hasSufficientBackupSpace(
    const std::filesystem::path& dbPath,
    const std::filesystem::path& spaceCheckDir,
    std::string& outDiag) noexcept {
    try {
        std::error_code ec;
        uint64_t totalBytes = 0;
        const uintmax_t dbSz = std::filesystem::file_size(dbPath, ec);
        if (!ec) totalBytes += static_cast<uint64_t>(dbSz);
        const auto walPath = platform::pathFromUtf8(platform::pathToUtf8(dbPath) + "-wal");
        const uintmax_t walSz = std::filesystem::file_size(walPath, ec);
        if (!ec) totalBytes += static_cast<uint64_t>(walSz);

        constexpr uint64_t kReserveBytes = 64ULL * 1024ULL * 1024ULL;
        const uint64_t requiredBytes = totalBytes * 2ULL + kReserveBytes;
        const auto sp = std::filesystem::space(spaceCheckDir, ec);
        if (ec) return true;  // 无法查询余量时不误拦，交给后续写入本身判断。
        if (sp.available < requiredBytes) {
            outDiag = "Insufficient disk space for backup (available=" +
                      std::to_string(sp.available) + ", required=" + std::to_string(requiredBytes) + ")";
            return false;
        }
        return true;
    } catch (...) {
        return true;
    }
}

bool passesQuickCheck(sqlite3* db) {
    SqliteStmt qc(db, "PRAGMA quick_check(1);");
    return qc.stepRow(db) && qc.colText(0) == "ok";
}

bool hasExpectedSchema(sqlite3* db, StoreDomain domain) {
    if (domain == StoreDomain::Edits) {
        SqliteStmt stReq(db,
            "SELECT count(*) FROM sqlite_master WHERE type='table' "
            "AND name IN ('store_meta','edit_records','processing_migrations');");
        if (!stReq.stepRow(db) || stReq.colInt(0) != 3) return false;
        const std::string schemaVer = getMetaValue(db, "schema_version");
        return schemaVer == "1" || schemaVer == "2";
    }
    SqliteStmt stReq(db,
        "SELECT count(*) FROM sqlite_master WHERE type='table' "
        "AND name IN ('store_meta','presets','retired_preset_ids');");
    return stReq.stepRow(db) && stReq.colInt(0) == 3 && getMetaValue(db, "registry_version") == "1";
}

bool hasNonEmptyRecords(sqlite3* db, StoreDomain domain) {
    if (domain == StoreDomain::Edits) {
        SqliteStmt stTbl(db, "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='edit_records';");
        if (!stTbl.stepRow(db) || stTbl.colInt(0) != 1) return false;
        {
            SqliteStmt stRec(db, "SELECT 1 FROM edit_records WHERE deleted_tombstone = 0 LIMIT 1;");
            if (stRec.stepRow(db)) return true;
        }
        SqliteStmt stSnapTbl(db, "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='edit_snapshots';");
        if (stSnapTbl.stepRow(db) && stSnapTbl.colInt(0) == 1) {
            SqliteStmt stSnap(db, "SELECT 1 FROM edit_snapshots LIMIT 1;");
            if (stSnap.stepRow(db)) return true;
        }
        return false;
    }
    SqliteStmt stTbl(db, "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='presets';");
    if (!stTbl.stepRow(db) || stTbl.colInt(0) != 1) return false;
    SqliteStmt stPreset(db, "SELECT 1 FROM presets LIMIT 1;");
    return stPreset.stepRow(db);
}

// 用独立的只读连接打开源库；若 WAL 尚未建立 -shm 导致只读打开被拒，退回到 query_only 连接且关闭时不 checkpoint。
bool openSourceDbReadOnly(const std::filesystem::path& dbPath, ScopedSqliteDb& outDb, std::string& outErr) {
    const std::string utf8Path = platform::pathToUtf8(dbPath);
    int rc = sqlite3_open_v2(utf8Path.c_str(), &outDb.db, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (rc == SQLITE_OK && outDb.db) {
        try {
            execSql(outDb.db, "PRAGMA busy_timeout=5000;");
            execSql(outDb.db, "PRAGMA query_only=ON;");
            SqliteStmt probe(outDb.db, "SELECT count(*) FROM sqlite_master;");
            (void)probe.stepRow(outDb.db);
            return true;
        } catch (const std::exception&) {
            outDb.close();
        }
    } else {
        outDb.close();
    }
    rc = sqlite3_open_v2(utf8Path.c_str(), &outDb.db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (rc != SQLITE_OK || !outDb.db) {
        outErr = outDb.db ? sqlite3_errmsg(outDb.db) : ("sqlite3_open_v2 failed: " + std::to_string(rc));
        outDb.close();
        return false;
    }
    try {
        sqlite3_db_config(outDb.db, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
        execSql(outDb.db, "PRAGMA busy_timeout=5000;");
        execSql(outDb.db, "PRAGMA query_only=ON;");
        return true;
    } catch (const std::exception& e) {
        outErr = e.what();
        outDb.close();
        return false;
    }
}

enum class PublishOutcome { Published, AlreadyExists, Failed };

PublishOutcome publishFileWithoutOverwrite(
    const std::filesystem::path& tmpPath, const std::filesystem::path& targetPath, std::string& outErr) {
#if defined(_WIN32)
    if (::MoveFileExW(tmpPath.c_str(), targetPath.c_str(), 0) != 0) return PublishOutcome::Published;
    const DWORD winErr = ::GetLastError();
    if (winErr == ERROR_ALREADY_EXISTS || winErr == ERROR_FILE_EXISTS) return PublishOutcome::AlreadyExists;
    outErr = "MoveFileExW failed with error " + std::to_string(winErr);
    return PublishOutcome::Failed;
#else
    if (::link(tmpPath.c_str(), targetPath.c_str()) == 0) {
        std::error_code ec;
        std::filesystem::remove(tmpPath, ec);
        return PublishOutcome::Published;
    }
    const int linkErr = errno;
    if (linkErr == EEXIST) return PublishOutcome::AlreadyExists;
    if (linkErr == EPERM || linkErr == ENOTSUP || linkErr == EOPNOTSUPP || linkErr == EXDEV) {
        std::error_code ec;
        const auto st = std::filesystem::symlink_status(targetPath, ec);
        if (!ec && std::filesystem::exists(st)) return PublishOutcome::AlreadyExists;
        std::filesystem::rename(tmpPath, targetPath, ec);
        if (!ec) return PublishOutcome::Published;
        outErr = "rename fallback failed: " + ec.message();
        return PublishOutcome::Failed;
    }
    outErr = std::string("link failed: ") + std::strerror(linkErr);
    return PublishOutcome::Failed;
#endif
}

bool copyFileBytesBinary(const std::filesystem::path& srcPath, const std::filesystem::path& dstPath) {
    std::ifstream in(srcPath, std::ios::binary);
    std::ofstream out(dstPath, std::ios::binary | std::ios::trunc);
    if (!in || !out) return false;
    char buf[65536];
    while (in) {
        in.read(buf, sizeof(buf));
        const std::streamsize n = in.gcount();
        if (n > 0) {
            out.write(buf, n);
            if (!out) return false;
        }
    }
    out.flush();
    return out.good();
}

bool atomicReplaceFile(const std::filesystem::path& tmpPath, const std::filesystem::path& dstPath) {
#if defined(_WIN32)
    return ::MoveFileExW(tmpPath.c_str(), dstPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    std::error_code ec;
    std::filesystem::rename(tmpPath, dstPath, ec);
    return !ec;
#endif
}

uint64_t parseUint64Safe(const std::string& text) noexcept {
    try {
        size_t pos = 0;
        const unsigned long long v = std::stoull(text, &pos, 10);
        return static_cast<uint64_t>(v);
    } catch (...) {
        return 0;
    }
}

bool runOnlineBackupToTempFile(
    ScopedSqliteDb& srcDb,
    const std::filesystem::path& tmpPath,
    StoreDomain domain,
    std::string& outErr) {
    ScopedSqliteDb dstDb;
    const std::string tmpUtf8 = platform::pathToUtf8(tmpPath);
    const int openDstRc = sqlite3_open_v2(
        tmpUtf8.c_str(),
        &dstDb.db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (openDstRc != SQLITE_OK || !dstDb.db) {
        outErr = std::string("Cannot create backup temp file: ") +
                 (dstDb.db ? sqlite3_errmsg(dstDb.db) : std::to_string(openDstRc));
        return false;
    }

    execSql(dstDb.db, "PRAGMA busy_timeout=5000;");
    execSql(dstDb.db, "PRAGMA synchronous=NORMAL;");

    sqlite3_backup* backup = sqlite3_backup_init(dstDb.db, "main", srcDb.db, "main");
    if (!backup) {
        outErr = std::string("sqlite3_backup_init failed: ") + sqlite3_errmsg(dstDb.db);
        return false;
    }

    // 在 WAL 模式下一次性拷贝全部页面，持有单次只读快照事务，既不阻塞并发写入，
    // 也不会因持续写入反复重启备份。
    int stepRc = SQLITE_OK;
    for (int attempt = 0; attempt < 200; ++attempt) {
        stepRc = sqlite3_backup_step(backup, -1);
        if (stepRc == SQLITE_DONE) break;
        if (stepRc == SQLITE_BUSY || stepRc == SQLITE_LOCKED) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        break;
    }
    const int finishRc = sqlite3_backup_finish(backup);
    // 立即释放源库只读连接，减少 WAL 读取标记停留时间。
    srcDb.close();

    if (stepRc != SQLITE_DONE || finishRc != SQLITE_OK) {
        outErr = std::string("SQLite online backup failed: ") + sqlite3_errmsg(dstDb.db);
        return false;
    }

    // 切回独立单文件日志模式，避免备份目录下残留 -wal / -shm；顺带清掉未消费的恢复提示键。
    execSql(dstDb.db, "PRAGMA journal_mode=DELETE;");
    if (domain == StoreDomain::Edits) {
        SqliteStmt delNotice(dstDb.db, "DELETE FROM store_meta WHERE key = ?1;");
        delNotice.bindText(1, kPendingRecoveryNoticeMetaKey);
        delNotice.stepDone(dstDb.db);
    }
    if (!passesQuickCheck(dstDb.db) || !hasExpectedSchema(dstDb.db, domain)) {
        outErr = "Backup integrity quick_check failed";
        return false;
    }

    const int closeRc = dstDb.close();
    if (closeRc != SQLITE_OK) {
        outErr = "Failed to close backup database cleanly: " + std::to_string(closeRc);
        return false;
    }
    ScopedTempDbCleanup::removeSidecars(tmpPath);
    return true;
}

// 比较当前库与最新一份健康备份的 notify_seq：一致则说明自上次备份以来没有改动。
bool isUnchangedSinceLatestBackup(
    sqlite3* srcDb,
    const std::filesystem::path& backupsDir,
    StoreDomain domain) noexcept {
    try {
        auto existing = listMatchingBackupFiles(backupsDir, domain);
        if (existing.empty()) return false;
        std::sort(existing.begin(), existing.end(), [](const BackupFileEntry& a, const BackupFileEntry& b) {
            return a.date > b.date;
        });

        const std::string currentSeq = getMetaValue(srcDb, "notify_seq");
        if (currentSeq.empty()) return false;

        const auto& latestPath = existing.front().path;
        std::error_code ec;
        const uintmax_t sz = std::filesystem::file_size(latestPath, ec);
        if (ec || sz < 100 || !hasSqliteHeader100(latestPath)) {
            return false;
        }

        ScopedSqliteDb latestDb;
        const std::string latestUtf8 = platform::pathToUtf8(latestPath);
        if (sqlite3_open_v2(
                latestUtf8.c_str(),
                &latestDb.db,
                SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX,
                nullptr) != SQLITE_OK || !latestDb.db) {
            return false;
        }
        execSql(latestDb.db, "PRAGMA busy_timeout=1000;");
        execSql(latestDb.db, "PRAGMA query_only=ON;");
        if (!hasExpectedSchema(latestDb.db, domain)) {
            return false;
        }
        const std::string latestSeq = getMetaValue(latestDb.db, "notify_seq");
        return !latestSeq.empty() && latestSeq == currentSeq;
    } catch (...) {
        return false;
    }
}

}  // namespace

std::string currentLocalDateIso() {
    const std::time_t now = std::time(nullptr);
    std::tm tmLocal{};
#if defined(_WIN32)
    localtime_s(&tmLocal, &now);
#else
    localtime_r(&now, &tmLocal);
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  tmLocal.tm_year + 1900,
                  tmLocal.tm_mon + 1,
                  tmLocal.tm_mday);
    return std::string(buf);
}

bool isValidIsoDate(const std::string& date) {
    if (date.size() != 10u || date[4] != '-' || date[7] != '-') return false;
    for (size_t i = 0; i < 10u; ++i) {
        if (i == 4u || i == 7u) continue;
        if (!std::isdigit(static_cast<unsigned char>(date[i]))) return false;
    }
    const int year = std::stoi(date.substr(0, 4));
    const int month = std::stoi(date.substr(5, 2));
    const int day = std::stoi(date.substr(8, 2));
    if (year < 1970 || year > 9999) return false;
    const int maxDay = daysInMonth(year, month);
    return maxDay > 0 && day >= 1 && day <= maxDay;
}

uint64_t readNotifyFileSequence(const std::filesystem::path& notifyPath) noexcept {
    try {
        std::error_code ec;
        const auto st = std::filesystem::symlink_status(notifyPath, ec);
        if (ec || !std::filesystem::exists(st) || std::filesystem::is_symlink(st) ||
            !std::filesystem::is_regular_file(st)) {
            return 0;
        }
        std::ifstream in(notifyPath, std::ios::binary);
        if (!in) return 0;
        std::string line;
        std::getline(in, line);
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) {
            line.pop_back();
        }
        if (line.empty()) return 0;
        for (unsigned char c : line) {
            if (!std::isdigit(c)) return 0;
        }
        return parseUint64Safe(line);
    } catch (...) {
        return 0;
    }
}

const char* backupStatusToString(BackupStatus status) noexcept {
    switch (status) {
        case BackupStatus::Created: return "created";
        case BackupStatus::AlreadyExists: return "already_exists";
        case BackupStatus::SkippedEmpty: return "skipped_empty";
        case BackupStatus::SkippedUnchanged: return "skipped_unchanged";
        case BackupStatus::Failed: return "failed";
    }
    return "failed";
}

DomainBackupResult backupSqliteDatabaseIfDue(
    const std::filesystem::path& dbPath,
    StoreDomain domain,
    const std::string& dateOverride) noexcept {
    DomainBackupResult res;
    try {
        res.date = dateOverride.empty() ? currentLocalDateIso() : dateOverride;
        if (!isValidIsoDate(res.date)) {
            res.status = BackupStatus::Failed;
            res.diagnostic = "Invalid backup date format: " + res.date;
            return res;
        }

        std::error_code ec;
        const auto dbSt = std::filesystem::symlink_status(dbPath, ec);
        if (ec || !std::filesystem::exists(dbSt)) {
            res.status = BackupStatus::SkippedEmpty;
            return res;
        }
        if (std::filesystem::is_symlink(dbSt) || !std::filesystem::is_regular_file(dbSt)) {
            res.status = BackupStatus::Failed;
            res.diagnostic = "Database path is not a regular file";
            return res;
        }

        const std::filesystem::path backupsDir = dbPath.parent_path() / platform::pathFromUtf8("Backups");
        const auto backupsSt = std::filesystem::symlink_status(backupsDir, ec);
        if (!ec && std::filesystem::exists(backupsSt)) {
            if (std::filesystem::is_symlink(backupsSt) || !std::filesystem::is_directory(backupsSt)) {
                res.status = BackupStatus::Failed;
                res.diagnostic = "Backups path exists and is not a directory";
                return res;
            }
        }

        const std::string targetName =
            std::string(backupPrefixForDomain(domain)) + "-" + res.date + ".db";
        const std::filesystem::path targetPath = backupsDir / platform::pathFromUtf8(targetName);
        const auto targetSt = std::filesystem::symlink_status(targetPath, ec);
        if (!ec && std::filesystem::exists(targetSt)) {
            if (std::filesystem::is_symlink(targetSt) || !std::filesystem::is_regular_file(targetSt)) {
                res.status = BackupStatus::Failed;
                res.diagnostic = "Existing backup target is not a regular file";
                return res;
            }
            res.status = BackupStatus::AlreadyExists;
            res.backupPath = platform::pathToUtf8(targetPath);
            return res;
        }

        ScopedSqliteDb srcDb;
        std::string openErr;
        if (!openSourceDbReadOnly(dbPath, srcDb, openErr)) {
            res.status = BackupStatus::Failed;
            res.diagnostic = "Cannot open source database for backup: " + openErr;
            return res;
        }
        if (!hasExpectedSchema(srcDb.db, domain) || !hasNonEmptyRecords(srcDb.db, domain)) {
            res.status = BackupStatus::SkippedEmpty;
            return res;
        }
        if (isUnchangedSinceLatestBackup(srcDb.db, backupsDir, domain)) {
            res.status = BackupStatus::SkippedUnchanged;
            return res;
        }

        std::string spaceDiag;
        const std::filesystem::path spaceDir =
            (!ec && std::filesystem::exists(backupsSt)) ? backupsDir : dbPath.parent_path();
        if (!hasSufficientBackupSpace(dbPath, spaceDir, spaceDiag)) {
            res.status = BackupStatus::Failed;
            res.diagnostic = std::move(spaceDiag);
            return res;
        }

        std::filesystem::create_directories(backupsDir, ec);
        if (ec) {
            res.status = BackupStatus::Failed;
            res.diagnostic = "Cannot create Backups directory: " + ec.message();
            return res;
        }

        const std::string tmpName =
            "." + targetName + "." + platform::generateUuidV4Lowercase() + ".tmp";
        const std::filesystem::path tmpPath = backupsDir / platform::pathFromUtf8(tmpName);
        ScopedTempDbCleanup tmpCleanup(tmpPath);

        std::string backupErr;
        if (!runOnlineBackupToTempFile(srcDb, tmpPath, domain, backupErr)) {
            res.status = BackupStatus::Failed;
            res.diagnostic = std::move(backupErr);
            return res;
        }

        std::string publishErr;
        const PublishOutcome pub = publishFileWithoutOverwrite(tmpPath, targetPath, publishErr);
        if (pub == PublishOutcome::Failed) {
            res.status = BackupStatus::Failed;
            res.diagnostic = "Cannot finalize backup file: " + publishErr;
            return res;
        }
        if (pub == PublishOutcome::AlreadyExists) {
            res.status = BackupStatus::AlreadyExists;
            res.backupPath = platform::pathToUtf8(targetPath);
            return res;
        }

        tmpCleanup.active = false;
        pruneOldBackups(backupsDir, domain, targetPath);
        res.status = BackupStatus::Created;
        res.backupPath = platform::pathToUtf8(targetPath);
        return res;
    } catch (const std::exception& e) {
        res.status = BackupStatus::Failed;
        res.diagnostic = e.what();
        return res;
    } catch (...) {
        res.status = BackupStatus::Failed;
        res.diagnostic = "Unknown backup failure";
        return res;
    }
}

namespace {

enum class CandidateInspect { Valid, Corrupt, Unreadable };

CandidateInspect inspectBackupCandidateReadOnly(const std::filesystem::path& p, StoreDomain domain, std::string& outErr) {
    const SqliteHeaderProbe probe = probeSqliteHeader100(p, &outErr);
    if (probe == SqliteHeaderProbe::Corrupt) return CandidateInspect::Corrupt;
    if (probe == SqliteHeaderProbe::Unreadable) return CandidateInspect::Unreadable;

    ScopedSqliteDb roDb;
    const std::string utf8 = platform::pathToUtf8(p);
    const int rc = sqlite3_open_v2(utf8.c_str(), &roDb.db, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (rc != SQLITE_OK || !roDb.db) {
        outErr = roDb.db ? sqlite3_errmsg(roDb.db) : ("sqlite3_open_v2 failed: " + std::to_string(rc));
        return isSqliteCorruptRc(rc) ? CandidateInspect::Corrupt : CandidateInspect::Unreadable;
    }
    try {
        execSql(roDb.db, "PRAGMA busy_timeout=1000;");
        execSql(roDb.db, "PRAGMA query_only=ON;");
        if (!passesQuickCheck(roDb.db) || !hasExpectedSchema(roDb.db, domain)) {
            return CandidateInspect::Corrupt;
        }
        return CandidateInspect::Valid;
    } catch (const SqliteCorruptError&) {
        return CandidateInspect::Corrupt;
    } catch (const std::exception& e) {
        outErr = e.what();
        return CandidateInspect::Unreadable;
    }
}

std::atomic<bool> gFailBackupCommitOnce{false};

}  // namespace

void setBackupCommitFailOnceForTesting(bool failOnce) noexcept {
    gFailBackupCommitOnce.store(failOnce, std::memory_order_release);
}

PreparedBackupRestore prepareDatabaseRestoreFromBackup(
    const std::filesystem::path& dbPath,
    const std::filesystem::path& notifyPath,
    StoreDomain domain) noexcept {
    PreparedBackupRestore out;
    try {
        const std::filesystem::path parentDir = dbPath.parent_path();
        const std::filesystem::path backupsDir = parentDir / platform::pathFromUtf8("Backups");
        auto candidates = listMatchingBackupFiles(backupsDir, domain);
        if (candidates.empty()) {
            out.outcome = BackupPrepareOutcome::NoUsableBackup;
            return out;
        }
        std::sort(candidates.begin(), candidates.end(), [](const BackupFileEntry& a, const BackupFileEntry& b) {
            return a.date > b.date;
        });

        const uint64_t prevNotifySeq = readNotifyFileSequence(notifyPath);
        const std::string dbFilename = platform::pathToUtf8(dbPath.filename());
        bool sawIoError = false;
        std::string lastIoErr;

        for (const auto& candidate : candidates) {
            std::string inspectErr;
            const CandidateInspect state = inspectBackupCandidateReadOnly(candidate.path, domain, inspectErr);
            if (state == CandidateInspect::Corrupt) continue;
            if (state == CandidateInspect::Unreadable) {
                sawIoError = true;
                lastIoErr = inspectErr;
                continue;
            }

            // 确认候选备份完好后再复制到临时文件；若写临时文件失败属于 IO/满盘错误，绝不降级建空库。
            const std::filesystem::path tmpPath = parentDir / platform::pathFromUtf8(
                "." + dbFilename + ".restore-" + platform::generateUuidV4Lowercase() + ".tmp");
            ScopedTempDbCleanup tmpCleanup(tmpPath);

            if (!copyFileBytesBinary(candidate.path, tmpPath)) {
                out.outcome = BackupPrepareOutcome::FailedIo;
                out.diagnostic = "Failed to copy backup into staging temp file";
                return out;
            }

            ScopedSqliteDb tmpDb;
            const std::string tmpUtf8 = platform::pathToUtf8(tmpPath);
            const int openRc = sqlite3_open_v2(
                tmpUtf8.c_str(), &tmpDb.db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr);
            if (openRc != SQLITE_OK || !tmpDb.db) {
                out.outcome = BackupPrepareOutcome::FailedIo;
                out.diagnostic = tmpDb.db ? sqlite3_errmsg(tmpDb.db) : "Cannot open staging restore DB";
                return out;
            }

            uint64_t newSeq = 0;
            try {
                execSql(tmpDb.db, "PRAGMA busy_timeout=5000;");
                execSql(tmpDb.db, "PRAGMA journal_mode=DELETE;");
                if (!passesQuickCheck(tmpDb.db) || !hasExpectedSchema(tmpDb.db, domain)) {
                    continue;
                }
                SqliteTx tx(tmpDb.db);
                setMetaValue(tmpDb.db, "legacy_migrated", "1");
                const uint64_t dbSeq = parseUint64Safe(getMetaValue(tmpDb.db, "notify_seq", "0"));
                newSeq = std::max(prevNotifySeq, dbSeq) + 1u;
                setMetaValue(tmpDb.db, "notify_seq", std::to_string(newSeq));
                const std::string pragmaSql =
                    "PRAGMA user_version=" + std::to_string(static_cast<int64_t>(newSeq & 0x7FFFFFFFULL)) + ";";
                execSql(tmpDb.db, pragmaSql.c_str());
                tx.commit();
            } catch (const SqliteCorruptError&) {
                continue;
            } catch (const std::exception& e) {
                out.outcome = BackupPrepareOutcome::FailedIo;
                out.diagnostic = std::string("Failed to update staging restore DB: ") + e.what();
                return out;
            }

            if (tmpDb.close() != SQLITE_OK) {
                out.outcome = BackupPrepareOutcome::FailedIo;
                out.diagnostic = "Failed to close staging restore DB cleanly";
                return out;
            }
            ScopedTempDbCleanup::removeSidecars(tmpPath);
            tmpCleanup.active = false;
            out.outcome = BackupPrepareOutcome::Prepared;
            out.stagedTmpPath = tmpPath;
            out.backupPath = candidate.path;
            out.backupDate = candidate.date;
            out.newNotifySeq = newSeq;
            return out;
        }

        if (sawIoError) {
            out.outcome = BackupPrepareOutcome::FailedIo;
            out.diagnostic = lastIoErr.empty() ? "Cannot read candidate backup" : lastIoErr;
        } else {
            out.outcome = BackupPrepareOutcome::NoUsableBackup;
        }
        return out;
    } catch (const std::exception& e) {
        out.outcome = BackupPrepareOutcome::FailedIo; out.diagnostic = e.what(); return out;
    } catch (...) {
        out.outcome = BackupPrepareOutcome::FailedIo; out.diagnostic = "Unknown error preparing backup restore"; return out;
    }
}

bool commitPreparedBackupRestore(
    const std::filesystem::path& stagedTmpPath,
    const std::filesystem::path& dbPath,
    const std::filesystem::path& notifyPath,
    uint64_t newNotifySeq,
    std::string& outErr) noexcept {
    try {
        if (gFailBackupCommitOnce.exchange(false, std::memory_order_acq_rel)) {
            outErr = "Injected backup commit failure"; return false;
        }
        if (!atomicReplaceFile(stagedTmpPath, dbPath)) {
            outErr = "Failed to rename prepared backup into place"; return false;
        }
        try { platform::atomicWriteBytesFast(notifyPath, std::to_string(newNotifySeq) + "\n"); } catch (...) {}
        return true;
    } catch (const std::exception& e) {
        outErr = e.what(); return false;
    } catch (...) {
        outErr = "Unknown error committing prepared backup restore"; return false;
    }
}

void cleanupPreparedBackupTemp(const std::filesystem::path& stagedTmpPath) noexcept {
    if (!stagedTmpPath.empty()) ScopedTempDbCleanup::removePathAndSidecars(stagedTmpPath);
}

}
}
