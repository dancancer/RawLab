#include "domain/store/edit_store_backup.h"
#include "domain/store/edit_store_sqlite.h"
#include "domain/store/edit_store_sqlite_raii.h"
#include "nlohmann/json.hpp"
#include "platform/file_lock.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_store_backup.h"
#include "sqlite3.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using Json = nlohmann::json;
using namespace sony2fuji::store;
using namespace sony2fuji::platform;

namespace {

struct TempDirGuard {
    std::filesystem::path dir;
    explicit TempDirGuard(const std::string& prefix) {
        const auto base = std::filesystem::temp_directory_path();
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        dir = base / pathFromUtf8(prefix + "-" + std::to_string(now));
        std::filesystem::create_directories(dir);
    }
    ~TempDirGuard() {
        std::error_code ec;
#if !defined(_WIN32)
        // 恢复只读目录权限以便清理。
        for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, ec)) {
            std::error_code pec;
            std::filesystem::permissions(
                entry.path(),
                std::filesystem::perms::owner_all,
                std::filesystem::perm_options::add,
                pec);
        }
#endif
        std::filesystem::remove_all(dir, ec);
    }
};

void writeRaw(const std::filesystem::path& p, const std::string& bytes) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    assert(out.good());
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.flush();
    assert(out.good());
}

std::string readRaw(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    assert(in.good());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string makeEditRecord(const std::string& path, double exposure) {
    const Json j = {
        {"identity", {{"path", path}, {"size", 2048}, {"modified", 750000000.0}, {"fileNumber", 101}}},
        {"state", {
            {"filmID", "builtin:provia"},
            {"settings", {{"settingsVersion", 2}, {"exposure", exposure}, {"contrast", 1.1}}},
        }},
    };
    return j.dump();
}

std::string makePresetRequest(const std::string& id, const std::string& name, double exposure) {
    const Json j = {
        {"id", id},
        {"name", name},
        {"payload", {
            {"payload_version", 1},
            {"scope_version", 1},
            {"source", {{"identifier", "preset:" + id}, {"is_raw", true}, {"processing_version", 3}, {"recipe", nullptr}}},
            {"values", {{"light.exposure", exposure}}},
        }},
    };
    return j.dump();
}

int countRowsInSqliteFile(const std::filesystem::path& dbPath, const char* tableName) {
    sqlite3* db = nullptr;
    assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* st = nullptr;
    const std::string sql = std::string("SELECT count(*) FROM ") + tableName + ";";
    assert(sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) == SQLITE_OK);
    assert(sqlite3_step(st) == SQLITE_ROW);
    const int count = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);

    sqlite3_stmt* qc = nullptr;
    assert(sqlite3_prepare_v2(db, "PRAGMA quick_check(1);", -1, &qc, nullptr) == SQLITE_OK);
    assert(sqlite3_step(qc) == SQLITE_ROW);
    const char* qcText = reinterpret_cast<const char*>(sqlite3_column_text(qc, 0));
    assert(qcText && std::string(qcText) == "ok");
    sqlite3_finalize(qc);

    sqlite3_close_v2(db);
    return count;
}

int countCorruptFiles(const std::filesystem::path& dir, const std::string& prefix) {
    int count = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        const std::string fn = pathToUtf8(entry.path().filename());
        if (fn.rfind(prefix + ".corrupt-", 0) == 0) {
            ++count;
        }
    }
    return count;
}

void corruptMiddlePages(const std::filesystem::path& dbPath) {
    std::error_code ec;
    const uintmax_t sz = std::filesystem::file_size(dbPath, ec);
    assert(!ec && sz >= 16384);
    std::fstream f(dbPath, std::ios::binary | std::ios::in | std::ios::out);
    assert(f.good());
    // 跳过文件头与第 1 页，把中间连续几页改写成非法字节。
    f.seekp(8192, std::ios::beg);
    std::string garbage(8192, static_cast<char>(0xA5));
    f.write(garbage.data(), static_cast<std::streamsize>(garbage.size()));
    f.flush();
    assert(f.good());
}

void seedManyEdits(const std::filesystem::path& editsDbPath, int count, int startIdx = 0) {
    sqlite3* db = nullptr;
    assert(sqlite3_open_v2(pathToUtf8(editsDbPath).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    assert(sqlite3_exec(db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_stmt* st = nullptr;
    assert(sqlite3_prepare_v2(db,
        "INSERT OR REPLACE INTO edit_records("
        "photo_key, lookup_key, platform_kind, identity_json, canonical_state_json, "
        "unknown_slices_json, is_unusable, deleted_tombstone, updated_at_ms) "
        "VALUES(?1, ?1, 'macos', '{}', ?2, '{}', 0, 0, 1000);",
        -1, &st, nullptr) == SQLITE_OK);
    const std::string payload =
        R"({"filmID":"builtin:classic_chrome","settings":{"settingsVersion":2,"exposure":0.35,"contrast":1.12,"highlights":-0.2,"shadows":0.25}})";
    for (int i = 0; i < count; ++i) {
        const std::string key = "/Bulk/Photo_" + std::to_string(startIdx + i) + ".ARW";
        sqlite3_bind_text(st, 1, key.c_str(), static_cast<int>(key.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, payload.c_str(), static_cast<int>(payload.size()), SQLITE_TRANSIENT);
        assert(sqlite3_step(st) == SQLITE_DONE);
        sqlite3_reset(st);
    }
    sqlite3_finalize(st);
    assert(sqlite3_exec(db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK);
    assert(sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close_v2(db);
}

// 1 & 2. 当天第一次调用、同一天再调用不变且文件时间不变，以及 presets.db 共用备份逻辑。
void testDailyBackupFirstAndIdempotentSameDay() {
    TempDirGuard guard("rawlab-backup-idempotent");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    store->upsertEdit("/Photos/A.ARW", makeEditRecord("/Photos/A.ARW", 0.5));
    store->upsertEdit("/Photos/B.ARW", makeEditRecord("/Photos/B.ARW", -0.25));
    (void)store->upsertPresetJson(makePresetRequest("11111111-1111-4111-8111-111111111111", "PresetOne", 0.4));

    const auto r1 = store->backupIfDue("2027-01-01");
    assert(r1.edits.status == BackupStatus::Created);
    assert(r1.presets.status == BackupStatus::Created);

    const auto editsBak = dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups") / pathFromUtf8("edits-2027-01-01.db");
    const auto presetsBak = dataDir / pathFromUtf8("Presets") / pathFromUtf8("Backups") / pathFromUtf8("presets-2027-01-01.db");
    assert(std::filesystem::exists(editsBak));
    assert(std::filesystem::exists(presetsBak));
    assert(countRowsInSqliteFile(editsBak, "edit_records") == 2);
    assert(countRowsInSqliteFile(presetsBak, "presets") == 1);

    // 同一天再写入一条并再次调用：原备份内容和修改时间都不得变化。
    const auto mtimeBefore = std::filesystem::last_write_time(editsBak);
    const std::string bytesBefore = readRaw(editsBak);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    store->upsertEdit("/Photos/C.ARW", makeEditRecord("/Photos/C.ARW", 1.0));

    const auto r2 = store->backupIfDue("2027-01-01");
    assert(r2.edits.status == BackupStatus::AlreadyExists);
    assert(r2.presets.status == BackupStatus::AlreadyExists);
    assert(std::filesystem::last_write_time(editsBak) == mtimeBefore);
    assert(readRaw(editsBak) == bytesBefore);
    assert(countRowsInSqliteFile(editsBak, "edit_records") == 2);
}

// 3. 连续 12 天、每天都有改动：只保留最近 10 份，不删非备份格式的文件。
void testRetentionTwelveDaysKeepsLatestTen() {
    TempDirGuard guard("rawlab-backup-retention");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);

    const auto backupsDir = dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups");
    writeRaw(backupsDir / pathFromUtf8("notes.txt"), "keep me");
    writeRaw(backupsDir / pathFromUtf8("edits-manual.db"), "keep me too");
    writeRaw(backupsDir / pathFromUtf8("edits-20270101.db"), "wrong date format");

    for (int day = 1; day <= 12; ++day) {
        const std::string key = "/Photos/R_" + std::to_string(day) + ".ARW";
        store->upsertEdit(key, makeEditRecord(key, 0.1 * day));
        char dateBuf[16];
        std::snprintf(dateBuf, sizeof(dateBuf), "2027-01-%02d", day);
        const auto res = store->backupIfDue(dateBuf);
        assert(res.edits.status == BackupStatus::Created);
    }

    std::set<std::string> remaining;
    for (const auto& entry : std::filesystem::directory_iterator(backupsDir)) {
        remaining.insert(pathToUtf8(entry.path().filename()));
    }
    assert(!remaining.count("edits-2027-01-01.db"));
    assert(!remaining.count("edits-2027-01-02.db"));
    for (int day = 3; day <= 12; ++day) {
        char nameBuf[32];
        std::snprintf(nameBuf, sizeof(nameBuf), "edits-2027-01-%02d.db", day);
        assert(remaining.count(nameBuf) == 1);
    }
    assert(remaining.count("notes.txt") == 1);
    assert(remaining.count("edits-manual.db") == 1);
    assert(remaining.count("edits-20270101.db") == 1);
}

// 3b. 连续几天没有改动：不做新的备份，旧的都在；之后有改动才生成新备份。
void testUnchangedDaysSkipNewBackupAndKeepOld() {
    TempDirGuard guard("rawlab-backup-unchanged");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    store->upsertEdit("/Photos/Stable.ARW", makeEditRecord("/Photos/Stable.ARW", 0.35));

    const auto backupsDir = dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups");
    const auto day1 = store->backupIfDue("2027-01-01");
    assert(day1.edits.status == BackupStatus::Created);

    // 连续 3 天没有改动，均应跳过，旧备份仍在。
    assert(store->backupIfDue("2027-01-02").edits.status == BackupStatus::SkippedUnchanged);
    assert(store->backupIfDue("2027-01-03").edits.status == BackupStatus::SkippedUnchanged);
    assert(store->backupIfDue("2027-01-04").edits.status == BackupStatus::SkippedUnchanged);
    assert(std::filesystem::exists(backupsDir / pathFromUtf8("edits-2027-01-01.db")));
    assert(!std::filesystem::exists(backupsDir / pathFromUtf8("edits-2027-01-02.db")));
    assert(!std::filesystem::exists(backupsDir / pathFromUtf8("edits-2027-01-03.db")));
    assert(!std::filesystem::exists(backupsDir / pathFromUtf8("edits-2027-01-04.db")));

    // 第 5 天有改动后再调用，应新建当天备份。
    store->upsertEdit("/Photos/Changed.ARW", makeEditRecord("/Photos/Changed.ARW", 0.6));
    assert(store->backupIfDue("2027-01-05").edits.status == BackupStatus::Created);
    assert(std::filesystem::exists(backupsDir / pathFromUtf8("edits-2027-01-05.db")));
}

// 4. 备份时另一个连接持续写入：写入不被挡住，备份本身完好。
void testConcurrentWriterNotBlockedDuringBackup() {
    TempDirGuard guard("rawlab-backup-concurrent");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    seedManyEdits(dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db"), 4000);

    std::atomic<bool> stopWriter{false};
    std::atomic<int> writesDone{0};
    std::atomic<int> writeErrors{0};
    std::atomic<double> maxWriteMs{0.0};

    std::thread writer([&]() {
        auto writerStore = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        int idx = 0;
        while (!stopWriter.load(std::memory_order_relaxed)) {
            const auto t0 = std::chrono::steady_clock::now();
            try {
                const std::string key = "/Concurrent/W_" + std::to_string(idx++) + ".ARW";
                writerStore->upsertEdit(key, makeEditRecord(key, 0.3));
                writesDone.fetch_add(1, std::memory_order_relaxed);
            } catch (...) {
                writeErrors.fetch_add(1, std::memory_order_relaxed);
            }
            const double ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();
            double prev = maxWriteMs.load(std::memory_order_relaxed);
            while (ms > prev && !maxWriteMs.compare_exchange_weak(prev, ms)) {}
        }
    });

    while (writesDone.load(std::memory_order_relaxed) < 5) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const auto res = store->backupIfDue("2027-01-05");
    stopWriter.store(true, std::memory_order_relaxed);
    writer.join();

    assert(writeErrors.load() == 0);
    assert(writesDone.load() >= 5);
    assert(res.edits.status == BackupStatus::Created);
    const auto bakPath = pathFromUtf8(res.edits.backupPath);
    assert(countRowsInSqliteFile(bakPath, "edit_records") >= 4000);
}

// 5. 空库不备份，也不顶掉旧备份。
void testEmptyStoreDoesNotBackupOrClobberOldBackup() {
    TempDirGuard guard("rawlab-backup-empty");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);

    const auto oldBak = dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups") / pathFromUtf8("edits-2026-12-31.db");
    writeRaw(oldBak, "existing-old-backup-sentinel");

    const auto res = store->backupIfDue("2027-01-01");
    assert(res.edits.status == BackupStatus::SkippedEmpty);
    assert(res.presets.status == BackupStatus::SkippedEmpty);
    assert(!std::filesystem::exists(
        dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups") / pathFromUtf8("edits-2027-01-01.db")));
    assert(readRaw(oldBak) == "existing-old-backup-sentinel");
}

// 6. Backups 不可写，或已有一个同名的普通文件：记诊断、保存和读取照常。
void testUnwritableOrFileConflictBackupsNeverBreaksStore() {
    {
        TempDirGuard guard("rawlab-backup-regular-file");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        store->upsertEdit("/Photos/One.ARW", makeEditRecord("/Photos/One.ARW", 0.5));
        writeRaw(dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups"), "i am a regular file");

        const auto res = store->backupIfDue("2027-01-01");
        assert(res.edits.status == BackupStatus::Failed);
        assert(!res.edits.diagnostic.empty());

        store->upsertEdit("/Photos/Two.ARW", makeEditRecord("/Photos/Two.ARW", 0.9));
        EditRecordEntry e;
        assert(store->getEdit("/Photos/Two.ARW", false, e));
    }

#if !defined(_WIN32)
    if (::geteuid() != 0) {
        TempDirGuard guard("rawlab-backup-readonly-dir");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        store->upsertEdit("/Photos/One.ARW", makeEditRecord("/Photos/One.ARW", 0.5));

        const auto backupsDir = dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups");
        std::filesystem::create_directories(backupsDir);
        assert(::chmod(backupsDir.c_str(), 0555) == 0);

        const auto res = store->backupIfDue("2027-01-01");
        assert(res.edits.status == BackupStatus::Failed);
        assert(!res.edits.diagnostic.empty());

        store->upsertEdit("/Photos/StillWorks.ARW", makeEditRecord("/Photos/StillWorks.ARW", 0.7));
        EditRecordEntry e;
        assert(store->getEdit("/Photos/StillWorks.ARW", false, e));
        ::chmod(backupsDir.c_str(), 0755);
    }
#endif
}

// 7. 文件头写坏、中间几页写坏、长度截断：用最新好备份恢复，通知序号递增，原备份不动，提示取一次后清空。
void testCorruptRecoveryHeaderMiddleAndTruncated() {
    enum class CorruptKind { Header, MiddlePages, Truncated };
    for (CorruptKind kind : {CorruptKind::Header, CorruptKind::MiddlePages, CorruptKind::Truncated}) {
        TempDirGuard guard("rawlab-backup-recover-modes");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
        const auto editsBak = dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups") / pathFromUtf8("edits-2027-01-03.db");
        uint64_t seqBeforeCorrupt = 0;

        {
            auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            seedManyEdits(editsDb, 200);
            store->upsertEdit("/Keep/Important.ARW", makeEditRecord("/Keep/Important.ARW", 0.65));
            const auto bakRes = store->backupIfDue("2027-01-03");
            assert(bakRes.edits.status == BackupStatus::Created);

            // 备份后再做几次写入，推进 notify_seq。
            for (int i = 0; i < 5; ++i) {
                store->upsertEdit("/AfterBackup/" + std::to_string(i) + ".ARW",
                                  makeEditRecord("/AfterBackup/" + std::to_string(i) + ".ARW", 0.1 * i));
            }
            seqBeforeCorrupt = store->notifySequence(StoreDomain::Edits);
        }

        const std::string bakBytesBefore = readRaw(editsBak);
        std::error_code ec;
        std::filesystem::remove(pathFromUtf8(pathToUtf8(editsDb) + "-wal"), ec);
        std::filesystem::remove(pathFromUtf8(pathToUtf8(editsDb) + "-shm"), ec);

        if (kind == CorruptKind::Header) {
            writeRaw(editsDb, "CORRUPTED_HEADER_BYTES");
        } else if (kind == CorruptKind::MiddlePages) {
            corruptMiddlePages(editsDb);
        } else {
            const uintmax_t sz = std::filesystem::file_size(editsDb);
            assert(sz > 4096);
            std::filesystem::resize_file(editsDb, sz / 2);
        }

        auto reopened = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        const auto notice = reopened->takeRecoveryNotice();
        assert(notice.hasNotice);
        assert(notice.recoveredFromBackup);
        assert(notice.backupDate == "2027-01-03");
        assert(notice.quarantinedFile.rfind("edits.db.corrupt-", 0) == 0);
        assert(std::filesystem::exists(dataDir / pathFromUtf8("Edits") / pathFromUtf8(notice.quarantinedFile)));

        // 第二次取提示应为空。
        const auto notice2 = reopened->takeRecoveryNotice();
        assert(!notice2.hasNotice);

        // 恢复后的记录完好，原备份文件分毫未改，notify_seq 严格递增。
        EditRecordEntry e;
        assert(reopened->getEdit("/Keep/Important.ARW", false, e));
        assert(std::abs(Json::parse(e.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.65) < 1e-9);
        assert(readRaw(editsBak) == bakBytesBefore);
        assert(reopened->notifySequence(StoreDomain::Edits) > seqBeforeCorrupt);
        assert(readNotifyFileSequence(dataDir / pathFromUtf8("Edits") / pathFromUtf8(".edits.notify")) > seqBeforeCorrupt);
    }
}

// 8 & 9. 最新备份也坏时退回再前一份；全部备份都坏时建空库并提示“没有可用的备份”。
void testCorruptLatestBackupFallbackAndAllBadFallback() {
    {
        TempDirGuard guard("rawlab-backup-fallback-prev");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        {
            auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            store->upsertEdit("/Photo/Day1.ARW", makeEditRecord("/Photo/Day1.ARW", 0.4));
            assert(store->backupIfDue("2027-01-01").edits.status == BackupStatus::Created);
            store->upsertEdit("/Photo/Day2.ARW", makeEditRecord("/Photo/Day2.ARW", 0.8));
            assert(store->backupIfDue("2027-01-02").edits.status == BackupStatus::Created);
        }
        // 把最新备份和主库都写坏。
        writeRaw(dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups") / pathFromUtf8("edits-2027-01-02.db"),
                 "BROKEN_NEWEST_BACKUP");
        writeRaw(dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db"), "BROKEN_LIVE_DB");

        auto reopened = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        const auto notice = reopened->takeRecoveryNotice();
        assert(notice.hasNotice);
        assert(notice.recoveredFromBackup);
        assert(notice.backupDate == "2027-01-01");

        EditRecordEntry e;
        assert(reopened->getEdit("/Photo/Day1.ARW", false, e));
        assert(!reopened->getEdit("/Photo/Day2.ARW", false, e));
    }

    {
        TempDirGuard guard("rawlab-backup-all-bad");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        {
            auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            store->upsertEdit("/Photo/X.ARW", makeEditRecord("/Photo/X.ARW", 0.4));
            assert(store->backupIfDue("2027-01-01").edits.status == BackupStatus::Created);
        }
        writeRaw(dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups") / pathFromUtf8("edits-2027-01-01.db"),
                 "BROKEN_BACKUP");
        writeRaw(dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db"), "BROKEN_LIVE_DB");

        auto reopened = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        const auto notice = reopened->takeRecoveryNotice();
        assert(notice.hasNotice);
        assert(!notice.recoveredFromBackup);
        assert(notice.backupDate.empty());
        assert(notice.quarantinedFile.rfind("edits.db.corrupt-", 0) == 0);

        EditRecordEntry e;
        assert(!reopened->getEdit("/Photo/X.ARW", false, e));
    }
}

// 10. 恢复后，旧版迁移残留的 edits.json 里已删除记录不得回来；备份后新写进 edits.json 的编辑能捡回且不覆盖恢复后新改、超 128 条全部保留。
void testRestoreFromBackupNeverReimportsLegacyEditsJson() {
    TempDirGuard guard("rawlab-backup-no-legacy-reimport");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    const std::string oldLegacyJson = R"({
        "version": 1,
        "records": {
            "/Legacy/Ancient.ARW": {
                "identity": {"path": "/Legacy/Ancient.ARW", "size": 100, "modified": 700000000.0, "fileNumber": 1},
                "state": {"filmID": "builtin:velvia", "settings": {"settingsVersion": 2, "exposure": 1.25}}
            }
        }
    })";

    // 先按真实升级流程从旧 edits.json 迁移，再删掉旧照片并备份，保证 edits.json 指纹与备份一致。
    writeRaw(dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.json"), oldLegacyJson);
    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        assert(store->deleteEdit("/Legacy/Ancient.ARW", false, true));
        store->upsertEdit("/Backup/Current.ARW", makeEditRecord("/Backup/Current.ARW", 0.3));
        assert(store->backupIfDue("2027-01-04").edits.status == BackupStatus::Created);
    }

    writeRaw(dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db"), "BAD_DB");

    auto reopened = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    (void)reopened->migrateLegacy();
    const auto notice = reopened->takeRecoveryNotice();
    assert(notice.hasNotice && notice.recoveredFromBackup && notice.backupDate == "2027-01-04");

    EditRecordEntry e;
    assert(reopened->getEdit("/Backup/Current.ARW", false, e));
    assert(!reopened->getEdit("/Legacy/Ancient.ARW", false, e));
}

// 11. 两个进程（Windows 上为两个并发连接线程）同时打开坏库：只恢复一次，两边都能读写。
void testTwoProcessesSimultaneousCorruptRecovery() {
    TempDirGuard guard("rawlab-backup-two-procs");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        store->upsertEdit("/Shared/Base.ARW", makeEditRecord("/Shared/Base.ARW", 0.55));
        assert(store->backupIfDue("2027-01-06").edits.status == BackupStatus::Created);
    }
    writeRaw(dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db"), "CORRUPT_FOR_TWO_PROCS");

#if !defined(_WIN32)
    int startPipe[2];
    assert(::pipe(startPipe) == 0);
    std::vector<pid_t> pids;
    for (int p = 0; p < 2; ++p) {
        const pid_t pid = ::fork();
        assert(pid >= 0);
        if (pid == 0) {
            ::close(startPipe[1]);
            char go = 0;
            (void)::read(startPipe[0], &go, 1);
            ::close(startPipe[0]);
            try {
                auto s = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
                EditRecordEntry base;
                if (!s->getEdit("/Shared/Base.ARW", false, base)) _exit(10);
                const std::string key = "/Shared/Proc_" + std::to_string(p) + ".ARW";
                s->upsertEdit(key, makeEditRecord(key, 0.2 * (p + 1)));
                EditRecordEntry written;
                if (!s->getEdit(key, false, written)) _exit(11);
                _exit(0);
            } catch (...) {
                _exit(12);
            }
        }
        pids.push_back(pid);
    }
    ::close(startPipe[0]);
    const char goBytes[2] = {'G', 'G'};
    assert(::write(startPipe[1], goBytes, 2) == 2);
    ::close(startPipe[1]);

    for (pid_t pid : pids) {
        int status = 0;
        assert(::waitpid(pid, &status, 0) == pid);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
#else
    std::mutex m;
    std::condition_variable cv;
    int ready = 0;
    bool go = false;
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    for (int p = 0; p < 2; ++p) {
        workers.emplace_back([&, p]() {
            {
                std::unique_lock<std::mutex> lk(m);
                ++ready;
                cv.notify_all();
                cv.wait(lk, [&]() { return go; });
            }
            try {
                auto s = EditStoreSqlite::open(dataDir, StorePlatform::Windows);
                EditRecordEntry base;
                if (!s->getEdit("/Shared/Base.ARW", false, base)) failures.fetch_add(1);
                const std::string key = "/Shared/Proc_" + std::to_string(p) + ".ARW";
                s->upsertEdit(key, makeEditRecord(key, 0.2 * (p + 1)));
                EditRecordEntry written;
                if (!s->getEdit(key, false, written)) failures.fetch_add(1);
            } catch (...) {
                failures.fetch_add(1);
            }
        });
    }
    {
        std::unique_lock<std::mutex> lk(m);
        cv.wait(lk, [&]() { return ready == 2; });
        go = true;
    }
    cv.notify_all();
    for (auto& w : workers) w.join();
    assert(failures.load() == 0);
#endif

    assert(countCorruptFiles(dataDir / pathFromUtf8("Edits"), "edits.db") == 1);
    auto verify = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    EditRecordEntry e;
    assert(verify->getEdit("/Shared/Base.ARW", false, e));
    assert(verify->getEdit("/Shared/Proc_0.ARW", false, e));
    assert(verify->getEdit("/Shared/Proc_1.ARW", false, e));
}

// 12. 文件夹名含中文（奇数字节/生僻字）和表情符号，以及 C API 往返与后台线程调用。
void testUnicodeEmojiPathAndCApi() {
    TempDirGuard guard("rawlab-backup-unicode");
    const auto dataDir = guard.dir / pathFromUtf8("测试目录_摄影📷_调色🎨_𠮷");
    const std::string dataDirUtf8 = pathToUtf8(dataDir);

    sony2fuji_store* store = nullptr;
    assert(sony2fuji_store_open(dataDirUtf8.c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK);
    assert(store != nullptr);

    // 正常打开时无恢复提示。
    sony2fuji_blob noticeBlob{};
    assert(sony2fuji_store_take_recovery_notice(store, &noticeBlob) == SONY2FUJI_STATUS_OK);
    assert(noticeBlob.size_bytes == 0 && noticeBlob.data == nullptr);

    const std::string rec = makeEditRecord("/相册📷/风景.ARW", 0.45);
    assert(sony2fuji_edits_upsert(store, "/相册📷/风景.ARW", rec.c_str()) == SONY2FUJI_STATUS_OK);
    const std::string presetReq = makePresetRequest("22222222-2222-4222-8222-222222222222", "胶片预设🎨", 0.2);
    sony2fuji_blob presetBlob{};
    assert(sony2fuji_presets_upsert(store, presetReq.c_str(), &presetBlob) == SONY2FUJI_STATUS_OK);
    sony2fuji_release_blob(&presetBlob);

    // 后台线程调用 C 接口备份，主线程同时写入。
    sony2fuji_blob backupBlob{};
    sony2fuji_status bgStatus = SONY2FUJI_STATUS_PROCESSING_ERROR;
    std::thread bg([&]() {
        bgStatus = sony2fuji_store_backup_if_due(store, &backupBlob);
    });
    const std::string rec2 = makeEditRecord("/相册📷/人像.ARW", 0.15);
    assert(sony2fuji_edits_upsert(store, "/相册📷/人像.ARW", rec2.c_str()) == SONY2FUJI_STATUS_OK);
    bg.join();
    assert(bgStatus == SONY2FUJI_STATUS_OK);
    assert(backupBlob.size_bytes > 0);
    const Json bakJson = Json::parse(std::string(static_cast<const char*>(backupBlob.data), backupBlob.size_bytes));
    sony2fuji_release_blob(&backupBlob);
    assert(bakJson.at("edits").at("status") == "created");
    assert(bakJson.at("presets").at("status") == "created");
    const std::string today = bakJson.at("edits").at("date").get<std::string>();
    assert(isValidIsoDate(today));

    // 允许 out_blob 为 NULL。
    assert(sony2fuji_store_backup_if_due(store, nullptr) == SONY2FUJI_STATUS_OK);
    sony2fuji_store_close(store);

    // 破坏 edits.db 后用 C 接口重开并取恢复提示。
    writeRaw(dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db"), "BROKEN_UNICODE_DB");
    sony2fuji_store* reopened = nullptr;
    assert(sony2fuji_store_open(dataDirUtf8.c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &reopened) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_store_take_recovery_notice(reopened, &noticeBlob) == SONY2FUJI_STATUS_OK);
    assert(noticeBlob.size_bytes > 0);
    const Json nj = Json::parse(std::string(static_cast<const char*>(noticeBlob.data), noticeBlob.size_bytes));
    sony2fuji_release_blob(&noticeBlob);
    assert(nj.at("recovered_from_backup") == true);
    assert(nj.at("backup_date") == today);
    assert(nj.at("quarantined_file").get<std::string>().rfind("edits.db.corrupt-", 0) == 0);

    // 第二次取为空。
    assert(sony2fuji_store_take_recovery_notice(reopened, &noticeBlob) == SONY2FUJI_STATUS_OK);
    assert(noticeBlob.size_bytes == 0 && noticeBlob.data == nullptr);

    int32_t found = 0;
    sony2fuji_blob editBlob{};
    assert(sony2fuji_edits_get(reopened, "/相册📷/风景.ARW", 0, &found, &editBlob) == SONY2FUJI_STATUS_OK);
    assert(found == 1);
    sony2fuji_release_blob(&editBlob);
    sony2fuji_store_close(reopened);
}

// 13. presets.db 损坏恢复与会话中途损坏恢复。
void testPresetsRecoveryAndMidSessionBackupRestore() {
    TempDirGuard guard("rawlab-backup-presets-midsess");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
    const auto presetsDb = dataDir / pathFromUtf8("Presets") / pathFromUtf8("presets.db");

    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        // 写入超过 SQLite 默认 2000 页（~8 MB）缓存的数据，确保后续磁盘页损坏能被会话中途命中。
        {
            sqlite3* db = nullptr;
            assert(sqlite3_open_v2(pathToUtf8(editsDb).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
            assert(sqlite3_exec(db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) == SQLITE_OK);
            sqlite3_stmt* st = nullptr;
            assert(sqlite3_prepare_v2(db,
                "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
                "canonical_state_json, unknown_slices_json, is_unusable, deleted_tombstone, updated_at_ms) "
                "VALUES(?1, ?1, 'macos', '{}', '{\"filmID\":\"builtin:provia\",\"settings\":{\"settingsVersion\":2}}', ?2, 0, 0, 1000);",
                -1, &st, nullptr) == SQLITE_OK);
            const std::string padJson = std::string("{\"pad\":\"") + std::string(60000, 'x') + "\"}";
            for (int i = 0; i < 180; ++i) {
                const std::string k = "/Mid/Pad_" + std::to_string(i) + ".ARW";
                sqlite3_bind_text(st, 1, k.c_str(), static_cast<int>(k.size()), SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, padJson.c_str(), static_cast<int>(padJson.size()), SQLITE_TRANSIENT);
                assert(sqlite3_step(st) == SQLITE_DONE);
                sqlite3_reset(st);
            }
            sqlite3_finalize(st);
            assert(sqlite3_exec(db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK);
            assert(sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr) == SQLITE_OK);
            sqlite3_close_v2(db);
        }
        store->upsertEdit("/Mid/Keep.ARW", makeEditRecord("/Mid/Keep.ARW", 0.72));
        (void)store->upsertPresetJson(makePresetRequest("33333333-3333-4333-8333-333333333333", "SavedPreset", 0.3));
        const auto bak = store->backupIfDue("2027-01-08");
        assert(bak.edits.status == BackupStatus::Created);
        assert(bak.presets.status == BackupStatus::Created);
    }

    // 写坏 presets.db，重开应自动从 presets-2027-01-08.db 恢复。
    writeRaw(presetsDb, "BROKEN_PRESETS_DB");
    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        std::string gotPreset;
        assert(store->getPresetJson("SavedPreset", true, gotPreset));
        // 仅 presets.db 损坏时，不把 edits.db 报为损坏。
        assert(!store->takeRecoveryNotice().hasNotice);

        // 会话中途写坏 edits.db 数据页，下一次读/遍历应从备份恢复并产生提示。
        {
            std::error_code ec;
            const uintmax_t sz = std::filesystem::file_size(editsDb, ec);
            assert(!ec && sz > 4096);
            std::fstream f(editsDb, std::ios::binary | std::ios::in | std::ios::out);
            assert(f.good());
            f.seekp(4096, std::ios::beg);
            std::string zeros(static_cast<size_t>(sz - 4096), '\0');
            f.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
            f.flush();
            assert(f.good());
        }
        (void)store->exportEditsSnapshotJson();
        EditRecordEntry e;
        assert(store->getEdit("/Mid/Keep.ARW", false, e));
        const auto notice = store->takeRecoveryNotice();
        assert(notice.hasNotice && notice.recoveredFromBackup && notice.backupDate == "2027-01-08");
    }
}

// 13b. 权限不足/文件被独占打不开时，绝不得把健康库当作损坏挪走或用旧备份覆盖（edits.db 与 presets.db 均测）。
void testUnreadableDbDoesNotQuarantineOrLoseData() {
    TempDirGuard guard("rawlab-backup-unreadable-no-quarantine");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    const auto editsDir = dataDir / pathFromUtf8("Edits");
    const auto presetsDir = dataDir / pathFromUtf8("Presets");
    const auto editsDb = editsDir / pathFromUtf8("edits.db");
    const auto presetsDb = presetsDir / pathFromUtf8("presets.db");

    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        for (int i = 0; i < 30; ++i) {
            const std::string key = "/Perm/IMG_" + std::to_string(i) + ".ARW";
            store->upsertEdit(key, makeEditRecord(key, 0.1 * (i % 5)));
        }
        for (int i = 0; i < 5; ++i) {
            char idBuf[64];
            std::snprintf(idBuf, sizeof(idBuf), "44444444-4444-4444-8444-%012d", i + 1);
            (void)store->upsertPresetJson(makePresetRequest(idBuf, "PermPreset_" + std::to_string(i), 0.2));
        }
        // 同时准备备份，确保“暂时打不开”既不挪走原库，也不拿旧备份覆盖。
        const auto bak = store->backupIfDue("2027-01-01");
        assert(bak.edits.status == BackupStatus::Created);
        assert(bak.presets.status == BackupStatus::Created);
        // 备份后再写一条新记录，恢复权限后必须还在。
        store->upsertEdit("/Perm/AfterBackup.ARW", makeEditRecord("/Perm/AfterBackup.ARW", 0.95));
        (void)store->upsertPresetJson(makePresetRequest("44444444-4444-4444-8444-000000000099", "AfterBackupPreset", 0.5));
    }

#if !defined(_WIN32)
    if (::geteuid() != 0) {
        // 去掉 edits.db 读权限：打开必须报错、不能出现 .corrupt- 文件。
        assert(::chmod(editsDb.c_str(), 0000) == 0);
        bool editsThrew = false;
        try {
            (void)EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        } catch (const StoreError&) {
            editsThrew = true;
        }
        assert(editsThrew);
        assert(countCorruptFiles(editsDir, "edits.db") == 0);
        assert(::chmod(editsDb.c_str(), 0644) == 0);

        // 去掉 presets.db 读权限：打开必须报错、不能出现 .corrupt- 文件。
        assert(::chmod(presetsDb.c_str(), 0000) == 0);
        bool presetsThrew = false;
        try {
            (void)EditStoreSqlite::openPresetsOnly(dataDir, StorePlatform::MacOS);
        } catch (const StoreError&) {
            presetsThrew = true;
        }
        assert(presetsThrew);
        assert(countCorruptFiles(presetsDir, "presets.db") == 0);
        assert(::chmod(presetsDb.c_str(), 0644) == 0);
    }
#else
    // Windows 无 POSIX chmod 000，用独占句柄打开文件模拟暂时不可读。
    auto verifyLockedOpenFailsWithoutQuarantine = [&](const std::filesystem::path& dbFile,
                                                      const std::filesystem::path& dir,
                                                      const std::string& prefix,
                                                      bool isEdits) {
        HANDLE h = ::CreateFileW(
            dbFile.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(h != INVALID_HANDLE_VALUE);
        bool threw = false;
        try {
            if (isEdits) (void)EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::Windows);
            else (void)EditStoreSqlite::openPresetsOnly(dataDir, StorePlatform::Windows);
        } catch (const StoreError&) {
            threw = true;
        }
        ::CloseHandle(h);
        assert(threw);
        assert(countCorruptFiles(dir, prefix) == 0);
    };
    verifyLockedOpenFailsWithoutQuarantine(editsDb, editsDir, "edits.db", true);
    verifyLockedOpenFailsWithoutQuarantine(presetsDb, presetsDir, "presets.db", false);
#endif

    // 恢复权限/释放独占后重新打开：全部 31 条编辑与 6 条预设一条不少，且没有恢复提示。
    auto reopened = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    assert(!reopened->takeRecoveryNotice().hasNotice);
    const Json listed = Json::parse(reopened->listEditsJson());
    assert(listed.at("keys").size() == 31);
    EditRecordEntry afterBak;
    assert(reopened->getEdit("/Perm/AfterBackup.ARW", false, afterBak));
    const Json presetsListed = Json::parse(reopened->listPresetsJson());
    assert(presetsListed.at("presets").size() == 6);
}

// 14. 读到一半出错（短读）与更高版本库：原文件逐字节不变，无 .corrupt-*，报错清晰。
void testShortReadAndFutureVersionNeverQuarantineOrModifyDb() {
    // 14a. 文件长度 >= 100 字节但读到一半只返回 40 字节：当作 IO 失败，不挪走原库。
    {
        TempDirGuard guard("rawlab-backup-short-read");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
        {
            auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            store->upsertEdit("/ShortRead/A.ARW", makeEditRecord("/ShortRead/A.ARW", 0.4));
            assert(store->backupIfDue("2027-01-01").edits.status == BackupStatus::Created);
        }
        const std::string bytesBefore = readRaw(editsDb);
        auto shortReadHook = [](const std::filesystem::path&, char* buf, size_t cap, bool& outIoErr) -> int {
            outIoErr = false;
            const size_t n = std::min<size_t>(cap, 40u);
            std::memset(buf, 'X', n);
            return static_cast<int>(n);
        };
        setHeaderReadHookForTesting(shortReadHook);
        bool threw = false;
        int errStatus = 0;
        try {
            (void)EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        } catch (const StoreError& e) {
            threw = true;
            errStatus = e.status;
        }
        setHeaderReadHookForTesting(nullptr);
        assert(threw && errStatus == 3);
        assert(countCorruptFiles(dataDir / pathFromUtf8("Edits"), "edits.db") == 0);
        assert(readRaw(editsDb) == bytesBefore);
    }

    // 14b. schema_version > 2 与 registry_version > 1：报不支持的更新版本，原库逐字节不变，不写 .notify。
    {
        TempDirGuard guard("rawlab-backup-future-ver");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
        const auto presetsDb = dataDir / pathFromUtf8("Presets") / pathFromUtf8("presets.db");
        const auto editsNotify = dataDir / pathFromUtf8("Edits") / pathFromUtf8(".edits.notify");
        {
            auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            store->upsertEdit("/Future/A.ARW", makeEditRecord("/Future/A.ARW", 0.25));
            (void)store->upsertPresetJson(makePresetRequest("55555555-5555-4555-8555-555555555555", "FutureP", 0.1));
            assert(store->backupIfDue("2027-01-01").edits.status == BackupStatus::Created);
        }
        auto bumpMetaVersion = [](const std::filesystem::path& p, const char* key, const char* val) {
            sqlite3* db = nullptr;
            assert(sqlite3_open_v2(pathToUtf8(p).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
            assert(sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr) == SQLITE_OK);
            sqlite3_stmt* st = nullptr;
            assert(sqlite3_prepare_v2(db, "UPDATE store_meta SET value=?1 WHERE key=?2;", -1, &st, nullptr) == SQLITE_OK);
            sqlite3_bind_text(st, 1, val, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, key, -1, SQLITE_TRANSIENT);
            assert(sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
            assert(sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr) == SQLITE_OK);
            sqlite3_close_v2(db);
        };
        bumpMetaVersion(editsDb, "schema_version", "9");
        bumpMetaVersion(presetsDb, "registry_version", "9");

        const std::string editsBytesBefore = readRaw(editsDb);
        const std::string presetsBytesBefore = readRaw(presetsDb);
        const uint64_t notifyBefore = readNotifyFileSequence(editsNotify);

        bool editsUnsupported = false;
        try {
            (void)EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        } catch (const StoreError& e) {
            editsUnsupported = (e.status == 4 && std::string(e.what()).find("schema_version=9") != std::string::npos);
        }
        assert(editsUnsupported);
        assert(countCorruptFiles(dataDir / pathFromUtf8("Edits"), "edits.db") == 0);
        assert(readRaw(editsDb) == editsBytesBefore);
        assert(readNotifyFileSequence(editsNotify) == notifyBefore);

        bool presetsUnsupported = false;
        try {
            (void)EditStoreSqlite::openPresetsOnly(dataDir, StorePlatform::MacOS);
        } catch (const StoreError& e) {
            presetsUnsupported = (e.status == 4 && std::string(e.what()).find("registry_version=9") != std::string::npos);
        }
        assert(presetsUnsupported);
        assert(countCorruptFiles(dataDir / pathFromUtf8("Presets"), "presets.db") == 0);
        assert(readRaw(presetsDb) == presetsBytesBefore);
    }
}

// 15. Edits/ 可写但备份文件不可读（读备份/准备阶段 IO 失败）：绝不提前挪走坏库也不建空库；恢复可读后再开能恢复。
void testStagingFailurePreservesCorruptDbAndRecoversLater() {
#if !defined(_WIN32)
    if (::geteuid() == 0) return;
    TempDirGuard guard("rawlab-backup-stage-fail");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    const auto editsDir = dataDir / pathFromUtf8("Edits");
    const auto editsDb = editsDir / pathFromUtf8("edits.db");
    std::filesystem::path bakPath;
    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        store->upsertEdit("/Stage/Keep.ARW", makeEditRecord("/Stage/Keep.ARW", 0.55));
        const auto res = store->backupIfDue("2027-01-02");
        assert(res.edits.status == BackupStatus::Created);
        bakPath = pathFromUtf8(res.edits.backupPath);
    }
    const std::string badBytes = "CORRUPT_WITH_UNREADABLE_BACKUP";
    writeRaw(editsDb, badBytes);
    // 保持 Edits/ 可写（旧代码会先隔离坏库再建空库），只让备份文件本身不可读（000）。
    assert(::chmod(bakPath.c_str(), 0000) == 0);
    bool threw = false;
    try {
        (void)EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    } catch (const StoreError&) {
        threw = true;
    }
    assert(threw);
    assert(countCorruptFiles(editsDir, "edits.db") == 0);
    assert(readRaw(editsDb) == badBytes);

    // 恢复备份文件可读后再次打开：自动从 2027-01-02 备份恢复。
    assert(::chmod(bakPath.c_str(), 0644) == 0);
    auto recovered = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    EditRecordEntry e;
    assert(recovered->getEdit("/Stage/Keep.ARW", false, e));
    const auto notice = recovered->takeRecoveryNotice();
    assert(notice.hasNotice && notice.recoveredFromBackup && notice.backupDate == "2027-01-02");
#endif
}

// 16. 恢复后按修改时间决定是否并入 edits.json/presets.json，并保留超 128 条；坏 JSON 不影响恢复。
void testBackupRestoreReconcilesJsonAndPreservesOver128Records() {
    TempDirGuard guard("rawlab-backup-reconcile-json");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
    const auto editsJson = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.json");
    std::filesystem::path editsBakPath;
    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        seedManyEdits(editsDb, 150);
        store->upsertEdit("/Over128/Anchor.ARW", makeEditRecord("/Over128/Anchor.ARW", 0.3));
        const auto res = store->backupIfDue("2027-01-04");
        assert(res.edits.status == BackupStatus::Created);
        editsBakPath = pathFromUtf8(res.edits.backupPath);

        // 1) edits.json 比备份新：备份后写进文件的编辑捡回来，同时覆盖同路径旧值，并保留超 128 条。
        const std::string postBackupJson = R"({
            "version": 1,
            "records": {
                "/PostBackup/FromJson.ARW": {
                    "identity": {"path": "/PostBackup/FromJson.ARW", "size": 512, "modified": 760000000.0, "fileNumber": 77},
                    "state": {"filmID": "builtin:astia", "settings": {"settingsVersion": 2, "exposure": 0.85}}
                },
                "/Over128/Anchor.ARW": {
                    "identity": {"path": "/Over128/Anchor.ARW", "size": 512, "modified": 760000000.0, "fileNumber": 78},
                    "state": {"filmID": "builtin:provia", "settings": {"settingsVersion": 2, "exposure": 0.65}}
                }
            }
        })";
        writeRaw(editsJson, postBackupJson);
        std::filesystem::last_write_time(
            editsJson, std::filesystem::last_write_time(editsBakPath) + std::chrono::seconds(5));
    }

    writeRaw(editsDb, "CORRUPT_FOR_RECONCILE");
    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        EditRecordEntry pickedUp;
        assert(store->getEdit("/PostBackup/FromJson.ARW", false, pickedUp));
        assert(std::abs(Json::parse(pickedUp.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.85) < 1e-9);
        EditRecordEntry updatedAnchor;
        assert(store->getEdit("/Over128/Anchor.ARW", false, updatedAnchor));
        assert(std::abs(Json::parse(updatedAnchor.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.65) < 1e-9);

        // 恢复后再修改一张照片，并调用 bridge 同步另一张照片：刚改的值不被旧 JSON 盖掉，且超 128 条记录全部保留。
        store->upsertEdit("/PostBackup/FromJson.ARW", makeEditRecord("/PostBackup/FromJson.ARW", 1.4));
        store->syncEditWithJsonBridge(false, "/PostBackup/BridgePeer.ARW",
            [](const EditStoreSqlite::EditSyncBridgeContext&) {
                EditStoreSqlite::EditSyncBridgeUpdate upd;
                upd.identityJson = R"({"path":"/PostBackup/BridgePeer.ARW","size":1024})";
                upd.canonicalStateJson = R"({"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.2}})";
                upd.rawRecordSlice = R"({"identity":{"path":"/PostBackup/BridgePeer.ARW","size":1024},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.2}}})";
                upd.updatedAtMs = 1700000002000LL;
                return upd;
            });

        EditRecordEntry afterSync;
        assert(store->getEdit("/PostBackup/FromJson.ARW", false, afterSync));
        assert(std::abs(Json::parse(afterSync.canonicalStateJson).at("settings").at("exposure").get<double>() - 1.4) < 1e-9);
        const Json listed = Json::parse(store->listEditsJson());
        assert(listed.at("keys").size() >= 153);
    }

    // 2) edits.json 比备份旧：恢复出来的内容绝不被旧文件盖掉，且指纹同步后后续 bridge 同步也不会拿旧文件覆盖。
    const std::string staleOldJson = R"({
        "version": 1,
        "records": {
            "/Over128/Anchor.ARW": {
                "identity": {"path": "/Over128/Anchor.ARW", "size": 512, "modified": 700000000.0, "fileNumber": 1},
                "state": {"filmID": "builtin:provia", "settings": {"settingsVersion": 2, "exposure": -1.9}}
            },
            "/StaleOnly/ShouldSkip.ARW": {
                "identity": {"path": "/StaleOnly/ShouldSkip.ARW", "size": 512, "modified": 700000000.0, "fileNumber": 2},
                "state": {"filmID": "builtin:provia", "settings": {"settingsVersion": 2, "exposure": -1.5}}
            }
        }
    })";
    writeRaw(editsJson, staleOldJson);
    std::filesystem::last_write_time(
        editsJson, std::filesystem::last_write_time(editsBakPath) - std::chrono::seconds(10));
    writeRaw(editsDb, "CORRUPT_FOR_OLD_JSON");
    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        EditRecordEntry anchor;
        assert(store->getEdit("/Over128/Anchor.ARW", false, anchor));
        assert(std::abs(Json::parse(anchor.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.3) < 1e-9);
        EditRecordEntry stale;
        assert(!store->getEdit("/StaleOnly/ShouldSkip.ARW", false, stale));
        store->syncEditWithJsonBridge(false, "/AfterOldJson/New.ARW",
            [](const EditStoreSqlite::EditSyncBridgeContext&) {
                EditStoreSqlite::EditSyncBridgeUpdate upd;
                upd.identityJson = R"({"path":"/AfterOldJson/New.ARW","size":256})";
                upd.canonicalStateJson = R"({"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.4}})";
                upd.rawRecordSlice = R"({"identity":{"path":"/AfterOldJson/New.ARW","size":256},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.4}}})";
                upd.updatedAtMs = 1700000002500LL;
                return upd;
            });
        assert(store->getEdit("/Over128/Anchor.ARW", false, anchor));
        assert(std::abs(Json::parse(anchor.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.3) < 1e-9);
    }

    // 3) 坏 edits.json（即使比备份新）也不影响备份恢复，且指纹记下后后续 bridge 同步不被绊倒。
    writeRaw(editsJson, "{NOT_VALID_JSON");
    std::filesystem::last_write_time(
        editsJson, std::filesystem::last_write_time(editsBakPath) + std::chrono::seconds(10));
    writeRaw(editsDb, "CORRUPT_AGAIN");
    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        EditRecordEntry anchor;
        assert(store->getEdit("/Over128/Anchor.ARW", false, anchor));
        store->syncEditWithJsonBridge(false, "/AfterBadJson/New.ARW",
            [](const EditStoreSqlite::EditSyncBridgeContext&) {
                EditStoreSqlite::EditSyncBridgeUpdate upd;
                upd.identityJson = R"({"path":"/AfterBadJson/New.ARW","size":256})";
                upd.canonicalStateJson = R"({"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.5}})";
                upd.rawRecordSlice = R"({"identity":{"path":"/AfterBadJson/New.ARW","size":256},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.5}}})";
                upd.updatedAtMs = 1700000003000LL;
                return upd;
            });
        EditRecordEntry added;
        assert(store->getEdit("/AfterBadJson/New.ARW", false, added));
    }
}

// 17. 旧连接持有的原文件保持完好，但磁盘上的 edits.db 已被替换成新文件（新 inode）：旧连接下次保存必须自动重开写进新库，绝不写入旧文件。
void testSecondOpenHandleReopensAfterRecoveryAndWritesToNewDb() {
#if !defined(_WIN32)
    TempDirGuard guard("rawlab-backup-inode-reopen");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    const auto editsDir = dataDir / pathFromUtf8("Edits");
    const auto editsDb = editsDir / pathFromUtf8("edits.db");
    std::filesystem::path bakPath;
    {
        auto initStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        initStore->upsertEdit("/Inode/Base.ARW", makeEditRecord("/Inode/Base.ARW", 0.3));
        const auto res = initStore->backupIfDue("2027-01-07");
        assert(res.edits.status == BackupStatus::Created);
        bakPath = pathFromUtf8(res.edits.backupPath);
    }

    // storeB 打开原 edits.db（旧 inode），并先读一次确保句柄已打开。
    auto storeB = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    EditRecordEntry preCheck;
    assert(storeB->getEdit("/Inode/Base.ARW", false, preCheck));

    // 将完好的原 edits.db 挪到 edits.db.old-valid（storeB 的 fd 仍指向这份完好文件），再把备份拷到 edits.db（新 inode）。
    const auto oldValidDb = editsDir / pathFromUtf8("edits.db.old-valid");
    std::filesystem::rename(editsDb, oldValidDb);
    std::error_code ec;
    std::filesystem::remove(editsDir / pathFromUtf8("edits.db-wal"), ec);
    std::filesystem::remove(editsDir / pathFromUtf8("edits.db-shm"), ec);
    std::filesystem::copy_file(bakPath, editsDb);

    // storeB 写入必须先发现 (dev, ino) 变化并自动重开新库，不能静默写进 oldValidDb。
    storeB->upsertEdit("/Inode/FromStoreB.ARW", makeEditRecord("/Inode/FromStoreB.ARW", 0.88));
    storeB.reset();

    auto verify = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    EditRecordEntry eBase, eFromB;
    assert(verify->getEdit("/Inode/Base.ARW", false, eBase));
    assert(verify->getEdit("/Inode/FromStoreB.ARW", false, eFromB));
    assert(std::abs(Json::parse(eFromB.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.88) < 1e-9);

    // 验证被挪开的旧文件里绝没有 FromStoreB。
    sqlite3* oldDb = nullptr;
    assert(sqlite3_open_v2(pathToUtf8(oldValidDb).c_str(), &oldDb, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* st = nullptr;
    assert(sqlite3_prepare_v2(oldDb, "SELECT count(*) FROM edit_records WHERE photo_key = '/Inode/FromStoreB.ARW';", -1, &st, nullptr) == SQLITE_OK);
    assert(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == 0);
    sqlite3_finalize(st);
    sqlite3_close(oldDb);
#endif
}

// 18. 恢复提示持久化在 store_meta：不取提示的连接先触发恢复并关闭，后续界面连接仍能取到且只取一次。
void testRecoveryNoticePersistsAcrossConnectionsAndIsOneShot() {
    TempDirGuard guard("rawlab-backup-persist-notice");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        store->upsertEdit("/Notice/A.ARW", makeEditRecord("/Notice/A.ARW", 0.5));
        assert(store->backupIfDue("2027-01-09").edits.status == BackupStatus::Created);
    }
    writeRaw(dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db"), "CORRUPT_PERSIST_NOTICE");

    // 连接 1（例如后台/CLI/预设端）打开并完成恢复，不调用 takeRecoveryNotice 就关闭。
    {
        auto headless = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        EditRecordEntry e;
        assert(headless->getEdit("/Notice/A.ARW", false, e));
    }

    // 连接 2（界面端）稍后打开，应取到同一条恢复提示；再取一次或换连接 3 均为空。
    auto uiStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    const auto n1 = uiStore->takeRecoveryNotice();
    assert(n1.hasNotice && n1.recoveredFromBackup && n1.backupDate == "2027-01-09");
    assert(n1.quarantinedFile.rfind("edits.db.corrupt-", 0) == 0);
    assert(!uiStore->takeRecoveryNotice().hasNotice);

    auto thirdStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    assert(!thirdStore->takeRecoveryNotice().hasNotice);
}

// 19. 同进程反复打开同一库只执行一次整库 quick_check；清理旧备份时不删刚建那一份。
void testSingleQuickCheckPerProcessAndPruneProtectsJustCreatedBackup() {
    TempDirGuard guard("rawlab-backup-qc-and-prune");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    {
        auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        store->upsertEdit("/QC/A.ARW", makeEditRecord("/QC/A.ARW", 0.3));
    }

    resetProcessQuickCheckCacheForTesting();
    for (int i = 0; i < 5; ++i) {
        auto s = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        EditRecordEntry e;
        assert(s->getEdit("/QC/A.ARW", false, e));
    }
    assert(quickCheckRunCountForTesting() == 1);

    // 目录里已有 10 份未来日期备份，此时生成更早日期的当次备份时，刚建的那一份绝不能被清理删掉。
    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    for (int d = 1; d <= 10; ++d) {
        store->upsertEdit("/QC/F_" + std::to_string(d) + ".ARW", makeEditRecord("/QC/F_" + std::to_string(d) + ".ARW", 0.1 * d));
        char dateBuf[16];
        std::snprintf(dateBuf, sizeof(dateBuf), "2028-01-%02d", d);
        assert(store->backupIfDue(dateBuf).edits.status == BackupStatus::Created);
    }
    store->upsertEdit("/QC/JustCreated.ARW", makeEditRecord("/QC/JustCreated.ARW", 0.9));
    const auto backdated = store->backupIfDue("2027-01-01");
    assert(backdated.edits.status == BackupStatus::Created);
    const auto backupsDir = dataDir / pathFromUtf8("Edits") / pathFromUtf8("Backups");
    assert(std::filesystem::exists(backupsDir / pathFromUtf8("edits-2027-01-01.db")));
    assert(!std::filesystem::exists(backupsDir / pathFromUtf8("edits-2028-01-01.db")));
}

// 20. 外部改 edits.json 合并规则：200 条/20 条、无 synced_at 键、Windows 忽略大小写均以库里较新修改为准。
void testBridgeMergeEditsRespectsNewerDbAndCaseInsensitive() {
    auto readMetaInt64 = [](const std::filesystem::path& dbPath, const char* key) -> int64_t {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
        sqlite3_stmt* st = nullptr;
        assert(sqlite3_prepare_v2(db, "SELECT value FROM store_meta WHERE key = ?1;", -1, &st, nullptr) == SQLITE_OK);
        sqlite3_bind_text(st, 1, key, -1, SQLITE_TRANSIENT);
        int64_t out = 0;
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0)) {
            out = std::stoll(reinterpret_cast<const char*>(sqlite3_column_text(st, 0)));
        }
        sqlite3_finalize(st);
        sqlite3_close(db);
        return out;
    };

    // (a) 200 条库 + 128 条 edits.json：第 5 张应用新改、第 10 张外部改文件、第 199 张命令行同步。
    {
        TempDirGuard guard("rawlab-merge-200");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
        const auto editsJson = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.json");
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        for (int i = 1; i <= 128; ++i) {
            const std::string pk = "/Merge200/P_" + std::to_string(i) + ".ARW";
            if (i < 128) {
                store->upsertEdit(pk, Json{
                    {"identity", {{"path", pk}, {"size", 1024}}},
                    {"state", {{"filmID", "builtin:provia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.01 * i}}}}},
                    {"updated_at_ms", 1000LL + i},
                }.dump());
            } else {
                store->syncEditWithJsonBridge(false, pk, [&](const EditStoreSqlite::EditSyncBridgeContext&) {
                    EditStoreSqlite::EditSyncBridgeUpdate u;
                    u.identityJson = Json{{"path", pk}, {"size", 1024}}.dump();
                    u.canonicalStateJson = Json{{"filmID", "builtin:provia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 1.28}}}}.dump();
                    u.rawRecordSlice = Json{{"identity", Json::parse(u.identityJson)}, {"state", Json::parse(u.canonicalStateJson)}}.dump();
                    u.updatedAtMs = 1000LL + i;
                    return u;
                });
            }
        }
        const int64_t syncedAt = readMetaInt64(editsDb, "bridge_json_synced_at_ms");
        assert(syncedAt > 0);
        // 补足到 200 条（此时 edits.json 停留在 128 条）。
        for (int i = 129; i <= 200; ++i) {
            const std::string pk = "/Merge200/P_" + std::to_string(i) + ".ARW";
            store->upsertEdit(pk, Json{
                {"identity", {{"path", pk}, {"size", 1024}}},
                {"state", {{"filmID", "builtin:provia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.005 * i}}}}},
                {"updated_at_ms", syncedAt + 100 + i},
            }.dump());
        }
        // 第 5 张后来在应用里改过（时间明确晚于写文件时刻）。
        store->upsertEdit("/Merge200/P_5.ARW", Json{
            {"identity", {{"path", "/Merge200/P_5.ARW"}, {"size", 1024}}},
            {"state", {{"filmID", "builtin:velvia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 1.75}}}}},
            {"updated_at_ms", syncedAt + 5000},
        }.dump());
        // 外部修改 edits.json 里的第 10 张（文件里的第 5 张仍是旧值 0.05）。
        Json diskDoc = Json::parse(readRaw(editsJson));
        assert(diskDoc.at("records").size() == 128);
        diskDoc["records"]["/Merge200/P_10.ARW"]["state"]["settings"]["exposure"] = -0.85;
        writeRaw(editsJson, diskDoc.dump());

        // 从命令行同步第 199 张。
        store->syncEditWithJsonBridge(false, "/Merge200/P_199.ARW", [&](const EditStoreSqlite::EditSyncBridgeContext&) {
            EditStoreSqlite::EditSyncBridgeUpdate u;
            u.identityJson = R"({"path":"/Merge200/P_199.ARW","size":1024})";
            u.canonicalStateJson = R"({"filmID":"builtin:astia","settings":{"settingsVersion":2,"exposure":0.99}})";
            u.rawRecordSlice = R"({"identity":{"path":"/Merge200/P_199.ARW","size":1024},"state":{"filmID":"builtin:astia","settings":{"settingsVersion":2,"exposure":0.99}}})";
            u.updatedAtMs = syncedAt + 6000;
            return u;
        });

        assert(Json::parse(store->listEditsJson()).at("keys").size() == 200);
        EditRecordEntry e5, e10, e199;
        assert(store->getEdit("/Merge200/P_5.ARW", false, e5));
        assert(store->getEdit("/Merge200/P_10.ARW", false, e10));
        assert(store->getEdit("/Merge200/P_199.ARW", false, e199));
        assert(std::abs(Json::parse(e5.canonicalStateJson).at("settings").at("exposure").get<double>() - 1.75) < 1e-9);
        assert(std::abs(Json::parse(e10.canonicalStateJson).at("settings").at("exposure").get<double>() - (-0.85)) < 1e-9);
        assert(std::abs(Json::parse(e199.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.99) < 1e-9);
    }

    // (b) 20 条库（<=128）：同步后不仅库里第 5 张保住新值，写出的 edits.json 里第 5 张也更新成应用新值。
    {
        TempDirGuard guard("rawlab-merge-20");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
        const auto editsJson = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.json");
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        for (int i = 1; i <= 20; ++i) {
            const std::string pk = "/Merge20/P_" + std::to_string(i) + ".ARW";
            if (i < 20) {
                store->upsertEdit(pk, Json{
                    {"identity", {{"path", pk}, {"size", 1024}}},
                    {"state", {{"filmID", "builtin:provia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.01 * i}}}}},
                    {"updated_at_ms", 1000LL + i},
                }.dump());
            } else {
                store->syncEditWithJsonBridge(false, pk, [&](const EditStoreSqlite::EditSyncBridgeContext&) {
                    EditStoreSqlite::EditSyncBridgeUpdate u;
                    u.identityJson = Json{{"path", pk}, {"size", 1024}}.dump();
                    u.canonicalStateJson = Json{{"filmID", "builtin:provia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.2}}}}.dump();
                    u.rawRecordSlice = Json{{"identity", Json::parse(u.identityJson)}, {"state", Json::parse(u.canonicalStateJson)}}.dump();
                    u.updatedAtMs = 1020LL;
                    return u;
                });
            }
        }
        const int64_t syncedAt = readMetaInt64(editsDb, "bridge_json_synced_at_ms");
        store->upsertEdit("/Merge20/P_5.ARW", Json{
            {"identity", {{"path", "/Merge20/P_5.ARW"}, {"size", 1024}}},
            {"state", {{"filmID", "builtin:velvia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 1.65}}}}},
            {"updated_at_ms", syncedAt + 5000},
        }.dump());
        Json diskDoc = Json::parse(readRaw(editsJson));
        diskDoc["records"]["/Merge20/P_10.ARW"]["state"]["settings"]["exposure"] = -0.65;
        writeRaw(editsJson, diskDoc.dump());

        store->syncEditWithJsonBridge(false, "/Merge20/P_19.ARW", [&](const EditStoreSqlite::EditSyncBridgeContext&) {
            EditStoreSqlite::EditSyncBridgeUpdate u;
            u.identityJson = R"({"path":"/Merge20/P_19.ARW","size":1024})";
            u.canonicalStateJson = R"({"filmID":"builtin:astia","settings":{"settingsVersion":2,"exposure":0.77}})";
            u.rawRecordSlice = R"({"identity":{"path":"/Merge20/P_19.ARW","size":1024},"state":{"filmID":"builtin:astia","settings":{"settingsVersion":2,"exposure":0.77}}})";
            u.updatedAtMs = syncedAt + 6000;
            return u;
        });

        const Json afterDisk = Json::parse(readRaw(editsJson));
        assert(afterDisk.at("records").size() == 20);
        assert(std::abs(afterDisk.at("records").at("/Merge20/P_5.ARW").at("state").at("settings").at("exposure").get<double>() - 1.65) < 1e-9);
        assert(std::abs(afterDisk.at("records").at("/Merge20/P_10.ARW").at("state").at("settings").at("exposure").get<double>() - (-0.65)) < 1e-9);
        assert(std::abs(afterDisk.at("records").at("/Merge20/P_19.ARW").at("state").at("settings").at("exposure").get<double>() - 0.77) < 1e-9);
    }

    // (c) 模拟从 0.20 升级（无 bridge_json_synced_at_ms 键）：应用存过的不被盖掉，从文件导入后未动过的按文件更新。
    {
        TempDirGuard guard("rawlab-merge-no-key");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsJson = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.json");
        writeRaw(editsJson, R"({
            "version": 1,
            "records": {
                "/Up/Imported.ARW": {"identity":{"path":"/Up/Imported.ARW","size":1},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.1}}},
                "/Up/AppEdited.ARW": {"identity":{"path":"/Up/AppEdited.ARW","size":1},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.2}}}
            }
        })");
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        // 应用里修改 AppEdited（updated_at_ms > 0），Imported 保持导入时的 0。
        store->upsertEdit("/Up/AppEdited.ARW", makeEditRecord("/Up/AppEdited.ARW", 1.25));
        writeRaw(editsJson, R"({
            "version": 1,
            "records": {
                "/Up/Imported.ARW": {"identity":{"path":"/Up/Imported.ARW","size":1},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.9}}},
                "/Up/AppEdited.ARW": {"identity":{"path":"/Up/AppEdited.ARW","size":1},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":-0.5}}}
            }
        })");
        store->syncEditWithJsonBridge(false, "/Up/Peer.ARW", [](const EditStoreSqlite::EditSyncBridgeContext&) {
            EditStoreSqlite::EditSyncBridgeUpdate u;
            u.identityJson = R"({"path":"/Up/Peer.ARW","size":1})";
            u.canonicalStateJson = R"({"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.3}})";
            u.rawRecordSlice = R"({"identity":{"path":"/Up/Peer.ARW","size":1},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.3}}})";
            u.updatedAtMs = 1700000005000LL;
            return u;
        });
        EditRecordEntry eImp, eApp;
        assert(store->getEdit("/Up/Imported.ARW", false, eImp));
        assert(store->getEdit("/Up/AppEdited.ARW", false, eApp));
        assert(std::abs(Json::parse(eImp.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.9) < 1e-9);
        assert(std::abs(Json::parse(eApp.canonicalStateJson).at("settings").at("exposure").get<double>() - 1.25) < 1e-9);
    }

    // (d) Windows 路径仅大小写不同时同样以库里较新修改为准，不删除也不产生重复行。
    {
        auto makeWinRec = [](const std::string& p, double ev) {
            return Json{
                {"Identity", {{"Path", p}, {"Size", 100}}},
                {"Settings", {{"SettingsVersion", 1}, {"Values", Json::array({100, ev, 6500, 0, 20, -30, 40, 10, 15, 50})}}},
            };
        };
        auto readWinEv = [](const EditRecordEntry& rec) -> double {
            const Json st = Json::parse(rec.canonicalStateJson).at("settings");
            return st.contains("exposure") ? st.at("exposure").get<double>() : st.at("Values").at(1).get<double>();
        };
        TempDirGuard guard("rawlab-merge-win-case");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
        const auto editsJson = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.json");
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::Windows);
        Json init5 = makeWinRec(R"(C:\Photos\IMG_005.ARW)", 0.1);
        init5["updated_at_ms"] = 1000LL;
        store->upsertEdit(R"(C:\Photos\IMG_005.ARW)", init5.dump());
        store->syncEditWithJsonBridge(true, R"(C:\Photos\IMG_010.ARW)", [&](const EditStoreSqlite::EditSyncBridgeContext&) {
            EditStoreSqlite::EditSyncBridgeUpdate u;
            u.identityJson = R"({"Path":"C:\\Photos\\IMG_010.ARW","Size":100})";
            u.canonicalStateJson = R"({"settings":{"exposure":0.2}})";
            u.rawRecordSlice = makeWinRec(R"(C:\Photos\IMG_010.ARW)", 0.2).dump();
            u.updatedAtMs = 1001LL;
            return u;
        });
        const int64_t syncedAt = readMetaInt64(editsDb, "bridge_json_synced_at_ms");
        Json upd5 = makeWinRec(R"(C:\Photos\IMG_005.ARW)", 1.55);
        upd5["updated_at_ms"] = syncedAt + 5000;
        store->upsertEdit(R"(C:\Photos\IMG_005.ARW)", upd5.dump());
        writeRaw(editsJson, Json{
            {"Version", 1},
            {"Records", {
                {R"(c:\photos\img_005.arw)", makeWinRec(R"(c:\photos\img_005.arw)", -0.3)},
                {R"(c:\photos\img_010.arw)", makeWinRec(R"(c:\photos\img_010.arw)", -0.7)},
            }},
        }.dump());
        store->syncEditWithJsonBridge(true, R"(C:\Photos\IMG_011.ARW)", [&](const EditStoreSqlite::EditSyncBridgeContext&) {
            EditStoreSqlite::EditSyncBridgeUpdate u;
            u.identityJson = R"({"Path":"C:\\Photos\\IMG_011.ARW","Size":100})";
            u.canonicalStateJson = R"({"settings":{"exposure":0.4}})";
            u.rawRecordSlice = makeWinRec(R"(C:\Photos\IMG_011.ARW)", 0.4).dump();
            u.updatedAtMs = syncedAt + 6000;
            return u;
        });
        assert(Json::parse(store->listEditsJson()).at("keys").size() == 3);
        EditRecordEntry w5, w10;
        assert(store->getEdit(R"(c:\photos\img_005.arw)", false, w5));
        assert(store->getEdit(R"(C:\Photos\IMG_010.ARW)", false, w10));
        assert(w5.photoKey == R"(C:\Photos\IMG_005.ARW)");
        assert(std::abs(readWinEv(w5) - 1.55) < 1e-9);
        assert(std::abs(readWinEv(w10) - (-0.7)) < 1e-9);
    }
}

// 21. presets.json 外部合并与备份恢复：保留应用新存预设、按 updated_at 合并、尊重 retired_ids、同名冲突跳过不报错、is_unusable 不重复。
void testPresetsExternalMergeRetireAndBackupMtime() {
    auto makePresetEntry = [](const std::string& id, const std::string& name, int64_t created, int64_t updated, double exp) {
        return Json{
            {"id", id},
            {"name", name},
            {"created_at", created},
            {"updated_at", updated},
            {"payload", {
                {"payload_version", 1},
                {"scope_version", 1},
                {"source", {{"identifier", "preset:" + id}, {"is_raw", true}, {"processing_version", 3}, {"recipe", nullptr}}},
                {"values", {{"light.exposure", exp}}},
            }},
        };
    };

    TempDirGuard guard("rawlab-presets-merge");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    const auto presetsDb = dataDir / pathFromUtf8("Presets") / pathFromUtf8("presets.db");
    const auto presetsJson = dataDir / pathFromUtf8("Presets") / pathFromUtf8("presets.json");

    const std::string idKeep = "11111111-1111-4111-8111-111111111111";
    const std::string idRetire = "22222222-2222-4222-8222-222222222222";
    const std::string idDbRetired = "33333333-3333-4333-8333-333333333333";
    const std::string idConflict = "44444444-4444-4444-8444-444444444444";
    const std::string idExtNew = "55555555-5555-4555-8555-555555555555";
    const std::string idApp1 = "66666666-6666-4666-8666-666666666666";
    const std::string idApp2 = "77777777-7777-4777-8777-777777777777";
    const std::string idApp3 = "88888888-8888-4888-8888-888888888888";
    const Json unusableEntry = {{"id", "99999999-9999-4999-8999-999999999999"}, {"name", "FutureV9"}, {"future_only", true}};

    writeRaw(presetsJson, Json{
        {"registry_version", 1},
        {"presets", Json::array({
            makePresetEntry(idKeep, "KeepPreset", 1000, 1000, 0.1),
            makePresetEntry(idRetire, "RetireMe", 1000, 1000, 0.2),
            unusableEntry,
        })},
        {"retired_ids", Json::array()},
    }.dump());

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    // 应用里新存 3 个预设、把 KeepPreset 更新到更晚的 updated_at=5000，并退役 idDbRetired。
    PresetCallbacks appCbs;
    appCbs.clockMillis = []() { return 2000LL; };
    const std::string actualApp1Id = Json::parse(
        store->upsertPresetJson(makePresetEntry(idApp1, "AppPreset1", 2000, 2000, 1.1).dump(), appCbs)).at("id").get<std::string>();
    (void)store->upsertPresetJson(makePresetEntry(idApp2, "AppPreset2", 2000, 2000, 1.2).dump(), appCbs);
    (void)store->upsertPresetJson(makePresetEntry(idApp3, "AppPreset3", 2000, 2000, 1.3).dump(), appCbs);
    PresetCallbacks updCbs;
    updCbs.clockMillis = []() { return 5000LL; };
    Json keepUpd = makePresetEntry(idKeep, "KeepPreset", 1000, 5000, 0.95);
    keepUpd["overwrite"] = true;
    (void)store->upsertPresetJson(keepUpd.dump(), updCbs);
    store->retirePresetId(idDbRetired);

    // 外部改写 presets.json：KeepPreset 较旧(2000)、idRetire 进 retired_ids、试图复活 idDbRetired、同名不同 id 冲突、新增 ExternalNew。
    writeRaw(presetsJson, Json{
        {"registry_version", 1},
        {"presets", Json::array({
            makePresetEntry(idKeep, "KeepPreset", 1000, 2000, -0.5),
            makePresetEntry(idDbRetired, "ResurrectAttempt", 1000, 9000, 0.4),
            makePresetEntry(idConflict, "AppPreset1", 3000, 9000, -0.9),
            makePresetEntry(idExtNew, "ExternalNew", 3000, 3000, 0.6),
            unusableEntry,
        })},
        {"retired_ids", Json::array({idRetire})},
    }.dump());

    PresetCallbacks cbs;
    const auto saved = store->savePresetWithJsonBridge(
        "CliSaved", false, false, std::nullopt, true, 3, nullptr, Json{{"light.exposure", 0.35}}, cbs);
    assert(saved.action == "created");

    std::string outJson;
    assert(store->getPresetJson("AppPreset1", true, outJson));
    assert(Json::parse(outJson).at("id") == actualApp1Id);
    assert(std::abs(Json::parse(outJson).at("payload").at("values").at("light.exposure").get<double>() - 1.1) < 1e-9);
    assert(store->getPresetJson("AppPreset2", true, outJson));
    assert(store->getPresetJson("AppPreset3", true, outJson));
    assert(store->getPresetJson(idKeep, false, outJson));
    assert(std::abs(Json::parse(outJson).at("payload").at("values").at("light.exposure").get<double>() - 0.95) < 1e-9);
    assert(!store->getPresetJson(idRetire, false, outJson));
    assert(!store->getPresetJson(idDbRetired, false, outJson));
    assert(!store->getPresetJson(idConflict, false, outJson));
    assert(store->getPresetJson(idExtNew, false, outJson));
    assert(store->getPresetJson("CliSaved", true, outJson));

    // 验证 is_unusable 条目没有重复。
    sqlite3* db = nullptr;
    assert(sqlite3_open_v2(pathToUtf8(presetsDb).c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* st = nullptr;
    assert(sqlite3_prepare_v2(db, "SELECT count(*) FROM presets WHERE is_unusable = 1;", -1, &st, nullptr) == SQLITE_OK);
    assert(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == 1);
    sqlite3_finalize(st);
    sqlite3_close(db);

    // 备份恢复时按 presets.json 修改时间判断：比备份旧时不导入，比备份新时合并进来。
    const auto bakRes = store->backupIfDue("2027-01-11");
    assert(bakRes.presets.status == BackupStatus::Created);
    const auto presetsBakPath = pathFromUtf8(bakRes.presets.backupPath);
    const std::string idPostBak = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
    const std::string idStaleBak = "bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb";

    writeRaw(presetsJson, Json{
        {"registry_version", 1},
        {"presets", Json::array({makePresetEntry(idStaleBak, "StalePreset", 1000, 1000, 0.2)})},
        {"retired_ids", Json::array()},
    }.dump());
    std::filesystem::last_write_time(
        presetsJson, std::filesystem::last_write_time(presetsBakPath) - std::chrono::seconds(10));
    store.reset();
    writeRaw(presetsDb, "CORRUPT_PRESETS_OLD_JSON");
    {
        auto rec = EditStoreSqlite::openPresetsOnly(dataDir, StorePlatform::MacOS);
        assert(!rec->getPresetJson(idStaleBak, false, outJson));
        assert(rec->getPresetJson("AppPreset1", true, outJson));
    }

    writeRaw(presetsJson, Json{
        {"registry_version", 1},
        {"presets", Json::array({makePresetEntry(idPostBak, "PostBakPreset", 4000, 4000, 0.8)})},
        {"retired_ids", Json::array()},
    }.dump());
    std::filesystem::last_write_time(
        presetsJson, std::filesystem::last_write_time(presetsBakPath) + std::chrono::seconds(10));
    writeRaw(presetsDb, "CORRUPT_PRESETS_NEW_JSON");
    {
        auto rec = EditStoreSqlite::openPresetsOnly(dataDir, StorePlatform::MacOS);
        assert(rec->getPresetJson(idPostBak, false, outJson));
        assert(rec->getPresetJson("AppPreset1", true, outJson));
    }
}

// 22. 库文件缺失但备份完好：换库失败一次后下次打开、或直接删库后打开，均从备份恢复不建空库；无备份全新目录正常建库无提示。
void testMissingDbRestoresFromBackupAndFreshDirCreatesEmpty() {
    // (a) 换库那一步注入失败 -> 报错；下次打开从备份恢复，50 条一条不少，且提示 quarantinedFile 为空。
    {
        TempDirGuard guard("rawlab-missing-commit-fail");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
        {
            auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
            seedManyEdits(editsDb, 50);
            assert(store->backupIfDue("2027-01-03").edits.status == BackupStatus::Created);
        }
        writeRaw(editsDb, "CORRUPT_FOR_COMMIT_FAIL");
        setBackupCommitFailOnceForTesting(true);
        bool commitThrew = false;
        try {
            (void)EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        } catch (const StoreError&) {
            commitThrew = true;
        }
        setBackupCommitFailOnceForTesting(false);
        assert(commitThrew);
        assert(!std::filesystem::exists(editsDb));

        auto recovered = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        assert(Json::parse(recovered->listEditsJson()).at("keys").size() == 50u);
        const auto notice = recovered->takeRecoveryNotice();
        assert(notice.hasNotice && notice.recoveredFromBackup && notice.backupDate == "2027-01-03");
        assert(notice.quarantinedFile.empty());
    }

    // (b) 直接删掉 edits.db 和 presets.db（留遗留 -wal），下次打开均从备份恢复并合并较新的 edits.json。
    {
        TempDirGuard guard("rawlab-missing-direct-del");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsDir = dataDir / pathFromUtf8("Edits");
        const auto editsDb = editsDir / pathFromUtf8("edits.db");
        const auto editsJson = editsDir / pathFromUtf8("edits.json");
        const auto presetsDb = dataDir / pathFromUtf8("Presets") / pathFromUtf8("presets.db");
        std::filesystem::path editsBakPath;
        {
            auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            seedManyEdits(editsDb, 25);
            (void)store->upsertPresetJson(makePresetRequest("12345678-1234-4123-8123-1234567890ab", "SavedBeforeDel", 0.4));
            const auto res = store->backupIfDue("2027-01-05");
            assert(res.edits.status == BackupStatus::Created);
            assert(res.presets.status == BackupStatus::Created);
            editsBakPath = pathFromUtf8(res.edits.backupPath);
        }
        writeRaw(editsJson, R"({
            "version": 1,
            "records": {
                "/Missing/FromNewerJson.ARW": {
                    "identity": {"path": "/Missing/FromNewerJson.ARW", "size": 100},
                    "state": {"filmID": "builtin:provia", "settings": {"settingsVersion": 2, "exposure": 0.9}}
                }
            }
        })");
        std::filesystem::last_write_time(
            editsJson, std::filesystem::last_write_time(editsBakPath) + std::chrono::seconds(5));

        std::error_code ec;
        std::filesystem::remove(editsDb, ec);
        writeRaw(editsDir / pathFromUtf8("edits.db-wal"), "STALE_ORPHAN_WAL_GARBAGE");
        std::filesystem::remove(presetsDb, ec);

        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        assert(Json::parse(store->listEditsJson()).at("keys").size() == 26u);
        EditRecordEntry fromJson;
        assert(store->getEdit("/Missing/FromNewerJson.ARW", false, fromJson));
        const auto notice = store->takeRecoveryNotice();
        assert(notice.hasNotice && notice.recoveredFromBackup && notice.backupDate == "2027-01-05" && notice.quarantinedFile.empty());
        std::string pOut;
        assert(store->getPresetJson("SavedBeforeDel", true, pOut));
    }

    // (c) 全新目录没有任何备份：正常建空库，不产生恢复提示。
    {
        TempDirGuard guard("rawlab-fresh-no-backup");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        assert(Json::parse(store->listEditsJson()).at("keys").empty());
        assert(!store->takeRecoveryNotice().hasNotice);
    }
}

// 23. 写 edits.json 失败一次后，库里不应提前记“已同步”；恢复可写后再同步别的照片，刚存的和之前应用改的都还在。
void testFailedJsonWriteDoesNotRecordSyncedMetaOrClobberEdits() {
#if !defined(_WIN32)
    if (::geteuid() == 0) return;
    TempDirGuard guard("rawlab-json-write-fail");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    const auto editsDir = dataDir / pathFromUtf8("Edits");
    const auto editsDb = editsDir / pathFromUtf8("edits.db");
    const auto editsJson = editsDir / pathFromUtf8("edits.json");
    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    store->upsertEdit("/WF/P1.ARW", Json{
        {"identity", {{"path", "/WF/P1.ARW"}, {"size", 100}}},
        {"state", {{"filmID", "builtin:provia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.1}}}}},
        {"updated_at_ms", 1000LL},
    }.dump());
    store->syncEditWithJsonBridge(false, "/WF/P2.ARW", [](const EditStoreSqlite::EditSyncBridgeContext&) {
        EditStoreSqlite::EditSyncBridgeUpdate u;
        u.identityJson = R"({"path":"/WF/P2.ARW","size":100})";
        u.canonicalStateJson = R"({"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.2}})";
        u.rawRecordSlice = R"({"identity":{"path":"/WF/P2.ARW","size":100},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.2}}})";
        u.updatedAtMs = 1001LL;
        return u;
    });

    sqlite3* roDb = nullptr;
    assert(sqlite3_open_v2(pathToUtf8(editsDb).c_str(), &roDb, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* st = nullptr;
    assert(sqlite3_prepare_v2(roDb, "SELECT value FROM store_meta WHERE key='bridge_json_synced_at_ms';", -1, &st, nullptr) == SQLITE_OK);
    assert(sqlite3_step(st) == SQLITE_ROW);
    const int64_t syncedAt = std::stoll(reinterpret_cast<const char*>(sqlite3_column_text(st, 0)));
    sqlite3_finalize(st);
    sqlite3_close(roDb);

    // 应用里把 P1 改成 1.5（晚于写文件时刻）。
    store->upsertEdit("/WF/P1.ARW", Json{
        {"identity", {{"path", "/WF/P1.ARW"}, {"size", 100}}},
        {"state", {{"filmID", "builtin:velvia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 1.5}}}}},
        {"updated_at_ms", syncedAt + 2000},
    }.dump());

    // 让 Edits/ 只读：已打开的 edits.db/WAL 可提交，但 atomicWriteBytes(edits.json) 创建临时文件必败。
    assert(::chmod(editsDir.c_str(), 0555) == 0);
    bool writeThrew = false;
    try {
        store->syncEditWithJsonBridge(false, "/WF/P2.ARW", [&](const EditStoreSqlite::EditSyncBridgeContext&) {
            EditStoreSqlite::EditSyncBridgeUpdate u;
            u.identityJson = R"({"path":"/WF/P2.ARW","size":100})";
            u.canonicalStateJson = R"({"filmID":"builtin:astia","settings":{"settingsVersion":2,"exposure":0.8}})";
            u.rawRecordSlice = R"({"identity":{"path":"/WF/P2.ARW","size":100},"state":{"filmID":"builtin:astia","settings":{"settingsVersion":2,"exposure":0.8}}})";
            u.updatedAtMs = syncedAt + 3000;
            return u;
        });
    } catch (const StoreError&) {
        writeThrew = true;
    }
    assert(::chmod(editsDir.c_str(), 0755) == 0);
    assert(writeThrew);

    // 恢复可写后再同步 P3：P1 的应用修改 (1.5) 和 P2 刚才存进库里的修改 (0.8) 均不得被旧 edits.json 盖掉。
    store->syncEditWithJsonBridge(false, "/WF/P3.ARW", [&](const EditStoreSqlite::EditSyncBridgeContext&) {
        EditStoreSqlite::EditSyncBridgeUpdate u;
        u.identityJson = R"({"path":"/WF/P3.ARW","size":100})";
        u.canonicalStateJson = R"({"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.9}})";
        u.rawRecordSlice = R"({"identity":{"path":"/WF/P3.ARW","size":100},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.9}}})";
        u.updatedAtMs = syncedAt + 4000;
        return u;
    });

    EditRecordEntry e1, e2, e3;
    assert(store->getEdit("/WF/P1.ARW", false, e1));
    assert(store->getEdit("/WF/P2.ARW", false, e2));
    assert(store->getEdit("/WF/P3.ARW", false, e3));
    assert(std::abs(Json::parse(e1.canonicalStateJson).at("settings").at("exposure").get<double>() - 1.5) < 1e-9);
    assert(std::abs(Json::parse(e2.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.8) < 1e-9);
    assert(std::abs(Json::parse(e3.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.9) < 1e-9);
    const Json diskDoc = Json::parse(readRaw(editsJson));
    assert(std::abs(diskDoc.at("records").at("/WF/P1.ARW").at("state").at("settings").at("exposure").get<double>() - 1.5) < 1e-9);
    assert(std::abs(diskDoc.at("records").at("/WF/P2.ARW").at("state").at("settings").at("exposure").get<double>() - 0.8) < 1e-9);
#endif
}

// 24. 用到一半发现损坏也会合并较新的 edits.json；旧 -wal 随坏库一起挪走不留在新库旁。
void testMidSessionCorruptMergesNewerJsonAndQuarantinesWal() {
    // (a) 运行中途损坏触发恢复：同样合并比备份更新的 edits.json。
    {
        TempDirGuard guard("rawlab-midsess-merge-json");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
        const auto editsJson = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.json");
        std::filesystem::path bakPath;
        {
            auto initStore = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
            sqlite3* db = nullptr;
            assert(sqlite3_open_v2(pathToUtf8(editsDb).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
            assert(sqlite3_exec(db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) == SQLITE_OK);
            sqlite3_stmt* st = nullptr;
            assert(sqlite3_prepare_v2(db,
                "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
                "canonical_state_json, unknown_slices_json, is_unusable, deleted_tombstone, updated_at_ms) "
                "VALUES(?1, ?1, 'macos', '{}', '{\"filmID\":\"builtin:provia\",\"settings\":{\"settingsVersion\":2}}', ?2, 0, 0, 1000);",
                -1, &st, nullptr) == SQLITE_OK);
            const std::string padJson = std::string("{\"pad\":\"") + std::string(60000, 'm') + "\"}";
            for (int i = 0; i < 180; ++i) {
                const std::string k = "/MidJson/Pad_" + std::to_string(i) + ".ARW";
                sqlite3_bind_text(st, 1, k.c_str(), static_cast<int>(k.size()), SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, padJson.c_str(), static_cast<int>(padJson.size()), SQLITE_TRANSIENT);
                assert(sqlite3_step(st) == SQLITE_DONE);
                sqlite3_reset(st);
            }
            sqlite3_finalize(st);
            assert(sqlite3_exec(db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK);
            assert(sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr) == SQLITE_OK);
            sqlite3_close_v2(db);

            initStore->upsertEdit("/MidJson/Keep.ARW", makeEditRecord("/MidJson/Keep.ARW", 0.35));
            const auto res = initStore->backupIfDue("2027-01-08");
            assert(res.edits.status == BackupStatus::Created);
            bakPath = pathFromUtf8(res.edits.backupPath);
        }

        writeRaw(editsJson, R"({
            "version": 1,
            "records": {
                "/MidJson/FromNewerJson.ARW": {
                    "identity": {"path": "/MidJson/FromNewerJson.ARW", "size": 512},
                    "state": {"filmID": "builtin:astia", "settings": {"settingsVersion": 2, "exposure": 1.15}}
                }
            }
        })");
        std::filesystem::last_write_time(
            editsJson, std::filesystem::last_write_time(bakPath) + std::chrono::seconds(5));

        auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        {
            const uintmax_t sz = std::filesystem::file_size(editsDb);
            std::fstream f(editsDb, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(4096, std::ios::beg);
            std::string zeros(static_cast<size_t>(sz - 4096), '\0');
            f.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
            f.flush();
        }
        (void)store->exportEditsSnapshotJson();
        EditRecordEntry picked;
        assert(store->getEdit("/MidJson/FromNewerJson.ARW", false, picked));
        assert(std::abs(Json::parse(picked.canonicalStateJson).at("settings").at("exposure").get<double>() - 1.15) < 1e-9);
    }

    // (b) 坏库旁边有活跃未合并的 -wal 时，旧 -wal 必须跟着坏库一起挪成 .corrupt-*-wal，绝不留在新库旁。
    {
        TempDirGuard guard("rawlab-wal-quarantine");
        const auto dataDir = guard.dir / pathFromUtf8("data");
        const auto editsDir = dataDir / pathFromUtf8("Edits");
        const auto editsDb = editsDir / pathFromUtf8("edits.db");
        const auto editsWal = editsDir / pathFromUtf8("edits.db-wal");
        {
            auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
            store->upsertEdit("/WalQ/Good.ARW", makeEditRecord("/WalQ/Good.ARW", 0.45));
            assert(store->backupIfDue("2027-01-08").edits.status == BackupStatus::Created);

            // 挂一个只读事务锁住 checkpoint，确保新写入留在 -wal 里不落主库。
            sqlite3* reader = nullptr;
            assert(sqlite3_open_v2(pathToUtf8(editsDb).c_str(), &reader, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
            assert(sqlite3_exec(reader, "BEGIN; SELECT count(*) FROM edit_records;", nullptr, nullptr, nullptr) == SQLITE_OK);
            store->upsertEdit("/WalQ/OnlyInWal.ARW", makeEditRecord("/WalQ/OnlyInWal.ARW", -1.2));
            store.reset();
            assert(std::filesystem::exists(editsWal) && std::filesystem::file_size(editsWal) > 0);
            sqlite3_close_v2(reader);
        }
        // 不删 -wal，直接破坏主库头，触发隔离恢复。
        writeRaw(editsDb, "CORRUPT_HEADER_WITH_LIVE_WAL");
        assert(std::filesystem::exists(editsWal));

        auto recovered = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        const auto notice = recovered->takeRecoveryNotice();
        assert(notice.hasNotice && notice.recoveredFromBackup && !notice.quarantinedFile.empty());
        assert(std::filesystem::exists(editsDir / pathFromUtf8(notice.quarantinedFile)));
        assert(std::filesystem::exists(editsDir / pathFromUtf8(notice.quarantinedFile + "-wal")));
        EditRecordEntry goodRec, walOnlyRec;
        assert(recovered->getEdit("/WalQ/Good.ARW", false, goodRec));
        assert(!recovered->getEdit("/WalQ/OnlyInWal.ARW", false, walOnlyRec));
    }
}

// 25. 5 万条记录大库备份用时基准。
void testLargeStore50kBackupTiming() {
    TempDirGuard guard("rawlab-backup-50k");
    const auto dataDir = guard.dir / pathFromUtf8("data");
    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    const auto editsDb = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
    seedManyEdits(editsDb, 50000);

    const auto t0 = std::chrono::steady_clock::now();
    const auto res = store->backupIfDue("2027-01-10");
    const auto t1 = std::chrono::steady_clock::now();
    const double elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    assert(res.edits.status == BackupStatus::Created);
    const auto bakPath = pathFromUtf8(res.edits.backupPath);
    assert(countRowsInSqliteFile(bakPath, "edit_records") == 50000);
    std::cout << "[BENCH 50k backup] elapsed_ms=" << elapsedMs
              << " bytes=" << std::filesystem::file_size(bakPath) << "\n";
}

}  // namespace

int main() {
    testDailyBackupFirstAndIdempotentSameDay();
    testRetentionTwelveDaysKeepsLatestTen();
    testUnchangedDaysSkipNewBackupAndKeepOld();
    testConcurrentWriterNotBlockedDuringBackup();
    testEmptyStoreDoesNotBackupOrClobberOldBackup();
    testUnwritableOrFileConflictBackupsNeverBreaksStore();
    testCorruptRecoveryHeaderMiddleAndTruncated();
    testCorruptLatestBackupFallbackAndAllBadFallback();
    testRestoreFromBackupNeverReimportsLegacyEditsJson();
    testTwoProcessesSimultaneousCorruptRecovery();
    testUnicodeEmojiPathAndCApi();
    testPresetsRecoveryAndMidSessionBackupRestore();
    testUnreadableDbDoesNotQuarantineOrLoseData();
    testShortReadAndFutureVersionNeverQuarantineOrModifyDb();
    testStagingFailurePreservesCorruptDbAndRecoversLater();
    testBackupRestoreReconcilesJsonAndPreservesOver128Records();
    testSecondOpenHandleReopensAfterRecoveryAndWritesToNewDb();
    testRecoveryNoticePersistsAcrossConnectionsAndIsOneShot();
    testSingleQuickCheckPerProcessAndPruneProtectsJustCreatedBackup();
    testBridgeMergeEditsRespectsNewerDbAndCaseInsensitive();
    testPresetsExternalMergeRetireAndBackupMtime();
    testMissingDbRestoresFromBackupAndFreshDirCreatesEmpty();
    testFailedJsonWriteDoesNotRecordSyncedMetaOrClobberEdits();
    testMidSessionCorruptMergesNewerJsonAndQuarantinesWal();
    testLargeStore50kBackupTiming();
    std::cout << "edit_store_backup_tests passed\n";
    return 0;
}
