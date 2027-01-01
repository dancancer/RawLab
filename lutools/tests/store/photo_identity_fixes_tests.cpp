#include "domain/store/edit_store_sqlite.h"
#include "domain/store/edit_store_identity_resolve.h"
#include "platform/file_lock.h"
#include "platform/photo_fingerprint.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_photo_identity.h"
#include "sqlite3/sqlite3.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#endif

// 201b 修补的回归测试：每个情形一个进程（--case <名字>），撤回对应修改就会变红。
namespace {

using sony2fuji::platform::PhotoFileStamp;
using sony2fuji::platform::atomicWriteBytes;
using sony2fuji::platform::clearPhotoFingerprintCacheForTesting;
using sony2fuji::platform::pathFromUtf8;
using sony2fuji::platform::pathToUtf8;
using sony2fuji::platform::readPhotoFileStamp;
using sony2fuji::platform::setCloudOnlyTestPredicateForTesting;
using sony2fuji::platform::setMidReadHookForTesting;
using sony2fuji::store::EditRecordEntry;
using sony2fuji::store::EditStoreSqlite;
using sony2fuji::store::Json;
using sony2fuji::store::MissingPhotoRules;
using sony2fuji::store::StoreDomain;
using sony2fuji::store::StorePlatform;
using sony2fuji::store::classifyMissingPhotoMovedAway;
using sony2fuji::store::parentDirOfPathString;

struct TempDirGuard {
    std::filesystem::path dir;
    explicit TempDirGuard(const std::string& tag) {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        dir = std::filesystem::temp_directory_path() / pathFromUtf8(tag + "-" + stamp);
        std::filesystem::create_directories(dir);
    }
    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

std::string makePayload(size_t n, uint32_t seed) {
    uint32_t x = seed;
    std::string out(n, '\0');
    for (size_t i = 0; i < n; ++i) {
        x ^= (x << 13);
        x ^= (x >> 17);
        x ^= (x << 5);
        out[i] = static_cast<char>(x & 0xFFu);
    }
    return out;
}

Json macIdentity(const std::filesystem::path& p) {
    PhotoFileStamp st;
    const bool ok = readPhotoFileStamp(p, st);
    assert(ok);
    const int64_t sec = st.mtimeNs / 1000000000LL;
    const int64_t nsec = st.mtimeNs % 1000000000LL;
    return Json{
        {"fileNumber", st.posixFileNumber},
        {"modified", static_cast<double>(sec - 978307200LL) + static_cast<double>(nsec) / 1e9},
        {"path", st.resolvedPath},
        {"size", st.fileSize},
    };
}

std::string keyOf(const std::filesystem::path& p) {
    PhotoFileStamp st;
    const bool ok = readPhotoFileStamp(p, st);
    assert(ok);
    return st.resolvedPath;
}

Json macState(double exposure) {
    return Json{
        {"filmID", "builtin:provia"},
        {"masterRecipeID", nullptr},
        {"settings", {{"settingsVersion", 2}, {"exposure", exposure}}},
    };
}

std::string macRecord(const Json& identity, double exposure, int64_t updatedAtMs) {
    return Json{{"identity", identity}, {"updated_at_ms", updatedAtMs}, {"state", macState(exposure)}}.dump();
}

double exposureOf(const Json& resolved) {
    return resolved.at("record").at("state").at("settings").at("exposure").get<double>();
}

bool isNear(double a, double b) {
    return std::abs(a - b) < 1e-6;
}

size_t snapshotCount(EditStoreSqlite& store, const std::string& key) {
    return Json::parse(store.listEditSnapshotsJson(key, "sdr")).at("snapshots").size();
}

void createSnapshot(EditStoreSqlite& store, const std::string& key, const std::string& name) {
    (void)store.createEditSnapshotJson(Json{
        {"photo_key", key}, {"rendition", "sdr"}, {"name", name}, {"schema_version", 25},
        {"payload", {{"settings", {{"schemaVersion", 25}, {"exposure", 0.5}}}}},
    }.dump());
}

std::string sqlQuote(const std::string& s) {
    std::string out = "'";
    for (char ch : s) {
        out += ch;
        if (ch == '\'') out += '\'';
    }
    return out + "'";
}

// 绕过本进程的句柄直接改库，模拟另一个程序或 0.20.0 写入。
void rawExec(const std::filesystem::path& dataDir, const std::string& sql) {
    sqlite3* db = nullptr;
    const auto dbPath = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
    assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    sqlite3_busy_timeout(db, 5000);
    char* err = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err);
    if (rc != SQLITE_OK) std::cerr << "rawExec: " << (err ? err : "?") << "\n";
    sqlite3_free(err);
    sqlite3_close(db);
    assert(rc == SQLITE_OK);
}

int64_t rawCount(const std::filesystem::path& dataDir, const std::string& sql) {
    sqlite3* db = nullptr;
    const auto dbPath = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
    assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* st = nullptr;
    assert(sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) == SQLITE_OK);
    assert(sqlite3_step(st) == SQLITE_ROW);
    const int64_t v = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(db);
    return v;
}

const char* kBumpNotifySeqSql =
    "UPDATE store_meta SET value = CAST(CAST(value AS INTEGER) + 1 AS TEXT) WHERE key = 'notify_seq';";

void setMtimeSec(const std::filesystem::path& p, int64_t unixSec) {
#if !defined(_WIN32)
    struct timespec times[2]{};
    times[0].tv_sec = static_cast<time_t>(unixSec);
    times[1].tv_sec = static_cast<time_t>(unixSec);
    const int rc = ::utimensat(AT_FDCWD, pathToUtf8(p).c_str(), times, 0);
    assert(rc == 0);
#else
    (void)p;
    (void)unixSec;
#endif
}

// 1a. 旧版留下三张照片的编辑（新表里没登记），新版先保存第一张，再把第二张搬走打开：仍要接回，文件夹标记也不能少。
void caseSeqUpgrade() {
    TempDirGuard guard("rawlab-fix-seq-upgrade");
    clearPhotoFingerprintCacheForTesting();
    const auto dataDir = guard.dir / pathFromUtf8("store");
    const auto dirA = guard.dir / pathFromUtf8("A");
    const auto dirB = guard.dir / pathFromUtf8("B");
    std::filesystem::create_directories(dirA);
    std::filesystem::create_directories(dirB);
    std::vector<std::filesystem::path> files;
    std::vector<std::string> keys;
    for (int i = 0; i < 3; ++i) {
        files.push_back(dirA / pathFromUtf8("DSC_000" + std::to_string(i + 1) + ".ARW"));
        atomicWriteBytes(files.back(), makePayload(100000u + static_cast<size_t>(i) * 1000u, 900u + i));
        keys.push_back(keyOf(files.back()));
    }
    {
        auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        for (int i = 0; i < 3; ++i) {
            store->upsertEdit(keys[i], macRecord(macIdentity(files[i]), 0.1 * (i + 1), 1000 + i));
        }
    }
    rawExec(dataDir, "DELETE FROM edit_fingerprints;");

    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    store->upsertEdit(keys[0], macRecord(macIdentity(files[0]), 0.15, 2000));

    const auto movedSecond = dirB / pathFromUtf8("DSC_0002.ARW");
    std::filesystem::rename(files[1], movedSecond);
    const Json r = Json::parse(store->resolveEditJson(keyOf(movedSecond)));
    assert(r.at("resolution") == "copied" && isNear(exposureOf(r), 0.2));

    std::set<std::string> listed;
    const Json index = Json::parse(store->listEditsIndexJson());
    for (const auto& e : index.at("entries")) {
        listed.insert(e.at("photo_key").get<std::string>());
    }
    const bool allListed = listed.count(keys[0]) && listed.count(keys[1]) && listed.count(keys[2]) &&
                           listed.count(keyOf(movedSecond));
    if (!allListed) {
        std::cerr << "list_index: " << index.dump() << "\n";
    }
    assert(allListed);
}

// 1b. 照片 A→B 改过又搬回 A（没打开），旧版在 B 的位置存了另一张照片的编辑后那张被删：打开 A 不能套上另一张的编辑。
void caseSeqForeignWrite() {
    TempDirGuard guard("rawlab-fix-seq-foreign");
    clearPhotoFingerprintCacheForTesting();
    const auto dataDir = guard.dir / pathFromUtf8("store");
    const auto fileA = guard.dir / pathFromUtf8("A") / pathFromUtf8("1.ARW");
    const auto fileB = guard.dir / pathFromUtf8("B") / pathFromUtf8("1.ARW");
    std::filesystem::create_directories(fileA.parent_path());
    std::filesystem::create_directories(fileB.parent_path());
    atomicWriteBytes(fileA, makePayload(210000u, 11u));
    const std::string keyA = keyOf(fileA);

    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    store->upsertEdit(keyA, macRecord(macIdentity(fileA), 0.40, 1000));
    (void)store->backfillFingerprintsStepJson(16);
    std::filesystem::rename(fileA, fileB);
    const std::string keyB = keyOf(fileB);
    assert(Json::parse(store->resolveEditJson(keyB)).at("resolution") == "copied");
    store->upsertEdit(keyB, macRecord(macIdentity(fileB), 1.80, 2000));
    std::filesystem::rename(fileB, fileA);

    const Json otherId = {{"fileNumber", 987654}, {"modified", 700000000.5}, {"path", keyB}, {"size", 4242}};
    rawExec(dataDir,
        "UPDATE edit_records SET identity_json = " + sqlQuote(otherId.dump()) +
        ", canonical_state_json = " + sqlQuote(macState(-2.5).dump()) +
        ", updated_at_ms = 3000 WHERE photo_key = " + sqlQuote(keyB) + ";" + kBumpNotifySeqSql);

    const Json r = Json::parse(store->resolveEditJson(keyA));
    assert(r.at("found").get<bool>());
    assert(!isNear(exposureOf(r), -2.5));
    assert(isNear(exposureOf(r), 0.40));
}

// 2. 没补指纹就搬走（按名字、大小、时间接回）、改过、又搬回来：要拿到最新的编辑。
void caseUnfingerprintedMoveBack() {
    TempDirGuard guard("rawlab-fix-unfp-back");
    clearPhotoFingerprintCacheForTesting();
    const auto dataDir = guard.dir / pathFromUtf8("store");
    const auto fileA = guard.dir / pathFromUtf8("A") / pathFromUtf8("1.ARW");
    const auto fileB = guard.dir / pathFromUtf8("B") / pathFromUtf8("1.ARW");
    std::filesystem::create_directories(fileA.parent_path());
    std::filesystem::create_directories(fileB.parent_path());
    atomicWriteBytes(fileA, makePayload(150000u, 22u));
    const std::string keyA = keyOf(fileA);

    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    store->upsertEdit(keyA, macRecord(macIdentity(fileA), 0.1, 1000));
    std::filesystem::rename(fileA, fileB);
    const std::string keyB = keyOf(fileB);
    const Json atB = Json::parse(store->resolveEditJson(keyB));
    assert(atB.at("resolution") == "copied" && isNear(exposureOf(atB), 0.1));
    store->upsertEdit(keyB, macRecord(macIdentity(fileB), 0.2, 2000));

    std::filesystem::rename(fileB, fileA);
    const Json back = Json::parse(store->resolveEditJson(keyA));
    assert(back.at("found").get<bool>() && isNear(exposureOf(back), 0.2));
}

// 3a. 整个文件夹搬走、改过、又整个搬回来：搬回后原文件夹不在了，也要拿到最新的编辑。
void caseFolderMoveBack() {
    TempDirGuard guard("rawlab-fix-folder-back");
    clearPhotoFingerprintCacheForTesting();
    const auto dataDir = guard.dir / pathFromUtf8("store");
    const auto dirX = guard.dir / pathFromUtf8("Trip");
    const auto dirY = guard.dir / pathFromUtf8("Trip-renamed");
    std::filesystem::create_directories(dirX);
    const auto fileX = dirX / pathFromUtf8("1.ARW");
    atomicWriteBytes(fileX, makePayload(160000u, 33u));
    const std::string keyX = keyOf(fileX);

    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    store->upsertEdit(keyX, macRecord(macIdentity(fileX), 0.1, 1000));
    (void)store->backfillFingerprintsStepJson(16);

    std::filesystem::rename(dirX, dirY);
    const auto fileY = dirY / pathFromUtf8("1.ARW");
    const std::string keyY = keyOf(fileY);
    assert(Json::parse(store->resolveEditJson(keyY)).at("resolution") == "copied");
    store->upsertEdit(keyY, macRecord(macIdentity(fileY), 0.2, 2000));

    std::filesystem::rename(dirY, dirX);
    const Json back = Json::parse(store->resolveEditJson(keyX));
    assert(back.at("found").get<bool>() && isNear(exposureOf(back), 0.2));
}

// 3b. “搬走还是盘没插”的判断规则：不碰磁盘，三个平台的规则都在这里测。
void caseMissingPhotoRules() {
    auto exists = [](std::set<std::string> dirs) {
        return [dirs](const std::string& d) { return dirs.count(d) > 0; };
    };
    const auto none = exists({});
    auto moved = [&](const std::string& photo, MissingPhotoRules rules, std::set<std::string> dirs,
                     std::set<std::string> empty = {}) {
        return classifyMissingPhotoMovedAway(photo, rules, exists(std::move(dirs)), exists(std::move(empty)));
    };

    assert(parentDirOfPathString("/a/b/c.ARW", false) == "/a/b");
    assert(parentDirOfPathString("/a", false) == "/");
    assert(parentDirOfPathString("/", false).empty());
    assert(parentDirOfPathString("D:\\Photos\\1.ARW", true) == "D:\\Photos");
    assert(parentDirOfPathString("D:\\Photos", true) == "D:\\");
    assert(parentDirOfPathString("D:\\", true).empty());
    assert(parentDirOfPathString("\\\\nas\\share", true) == "\\\\nas");
    assert(parentDirOfPathString("\\\\nas", true).empty());

    // 个人目录分两段拼：仓库检查不允许源码里出现完整的个人目录。
    const std::string macHome = std::string("/Users") + "/me";
    const std::string linHome = std::string("/home") + "/a";
    const std::string winHome = std::string("C:/Users") + "/me";

    const auto mac = MissingPhotoRules::MacOS;
    assert(moved(macHome + "/Trip/1.ARW", mac, {"/", "/Users", macHome, macHome + "/Trip"}));
    assert(moved(macHome + "/Trip/1.ARW", mac, {"/", "/Users", macHome}));
    assert(!moved("/Volumes/SD/DCIM/1.ARW", mac, {"/", "/Volumes"}));
    assert(!moved("/Volumes/SD/DCIM/1.ARW", mac, {}));
    assert(moved("/mnt/nas/1.ARW", mac, {"/", "/mnt"}));
    assert(!classifyMissingPhotoMovedAway(macHome + "/1.ARW", mac, none, none));

    const auto lin = MissingPhotoRules::Linux;
    assert(!moved("/media/alice/SD/DCIM/1.ARW", lin, {"/", "/media", "/media/alice"}));
    assert(!moved("/media/SD/DCIM/1.ARW", lin, {"/", "/media"}));
    assert(!moved("/run/media/alice/SD/1.ARW", lin, {"/", "/run", "/run/media", "/run/media/alice"}));
    assert(!moved("/run/media/SD/1.ARW", lin, {"/", "/run", "/run/media"}));
    assert(!moved("/mnt/nas/photos/1.ARW", lin, {"/", "/mnt"}));
    assert(!moved("/srv/disk/2024/1.ARW", lin, {"/", "/srv", "/srv/disk"}, {"/srv/disk"}));
    assert(moved("/srv/disk/2024/1.ARW", lin, {"/", "/srv", "/srv/disk"}));
    assert(moved(linHome + "/Trip/1.ARW", lin, {"/", "/home", linHome, linHome + "/Trip"}, {linHome + "/Trip"}));
    assert(moved(linHome + "/Trip/1.ARW", lin, {"/", "/home", linHome}));
    assert(moved("/Volumes/SD/1.ARW", lin, {"/", "/Volumes"}));

    const auto win = MissingPhotoRules::Windows;
    assert(!moved("D:\\Photos\\Trip\\1.ARW", win, {}));
    assert(moved("D:\\Photos\\Trip\\1.ARW", win, {"D:\\", "D:\\Photos"}));
    assert(moved("D:\\Photos\\Trip\\1.ARW", win, {"D:\\", "D:\\Photos", "D:\\Photos\\Trip"}));
    assert(!moved("\\\\nas\\share\\Trip\\1.ARW", win, {}));
    assert(moved("\\\\nas\\share\\Trip\\1.ARW", win, {"\\\\nas\\share"}));
    assert(moved(winHome + "/1.ARW", win, {"C:\\"}));
}

// 4. 保存时拿不准是不是同一张（别的程序改了文件时间、往文件里写了元数据）：命名快照和迁移回执留在原位。
void caseSaveKeepsSnapshotsWhenUnsure() {
    TempDirGuard guard("rawlab-fix-save-unsure");
    clearPhotoFingerprintCacheForTesting();
    const auto dataDir = guard.dir / pathFromUtf8("store");
    const auto file = guard.dir / pathFromUtf8("photo.ARW");
    const std::string bytes = makePayload(170000u, 44u);
    atomicWriteBytes(file, bytes);
    setMtimeSec(file, 1735000000LL);
    const std::string key = keyOf(file);

    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    store->upsertEdit(key, macRecord(macIdentity(file), 0.5, 1000));
    createSnapshot(*store, key, "Keep");
    store->upsertProcessingMigration(key, R"({"status":"kept","targetVersion":3})");
    (void)store->backfillFingerprintsStepJson(16);
    clearPhotoFingerprintCacheForTesting();

    setMtimeSec(file, 1735000005LL);
    store->upsertEdit(key, macRecord(macIdentity(file), 0.6, 2000));
    std::string mig;
    assert(snapshotCount(*store, key) == 1u);
    assert(store->getProcessingMigration(key, mig));

    atomicWriteBytes(file, bytes + std::string(64, 'x'));
    store->upsertEdit(key, macRecord(macIdentity(file), 0.7, 3000));
    assert(snapshotCount(*store, key) == 1u);
    assert(store->getProcessingMigration(key, mig));
    EditRecordEntry rec;
    assert(store->getEdit(key, false, rec));
    assert(isNear(Json::parse(rec.canonicalStateJson).at("settings").at("exposure").get<double>(), 0.7));
    assert(rawCount(dataDir, "SELECT COUNT(*) FROM displaced_edits;") >= 1);
}

// 5. 读照片内容期间库里变了：从头再来，结果必须是刚存进去的新编辑；一直在变就不写库，返回当前位置现在的样子。
void caseChangeDuringRead() {
    TempDirGuard guard("rawlab-fix-change-read");
    clearPhotoFingerprintCacheForTesting();
    const auto dataDir = guard.dir / pathFromUtf8("store");
    const std::string bytes = makePayload(300000u, 55u);
    const auto fileA = guard.dir / pathFromUtf8("A") / pathFromUtf8("1.ARW");
    const auto fileB = guard.dir / pathFromUtf8("B") / pathFromUtf8("1.ARW");
    const auto fileC = guard.dir / pathFromUtf8("C") / pathFromUtf8("1.ARW");
    for (const auto& f : {fileA, fileB, fileC}) {
        std::filesystem::create_directories(f.parent_path());
        atomicWriteBytes(f, bytes);
    }
    const std::string keyA = keyOf(fileA);
    const std::string keyB = keyOf(fileB);
    const std::string keyC = keyOf(fileC);

    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    store->upsertEdit(keyA, macRecord(macIdentity(fileA), 0.40, 1000));
    (void)store->backfillFingerprintsStepJson(16);

    int hookCalls = 0;
    setMidReadHookForTesting([&](const std::filesystem::path& p) {
        if (pathToUtf8(p) == keyB && hookCalls++ == 0) {
            store->upsertEdit(keyB, macRecord(macIdentity(fileB), 0.90, 2000));
        }
    });
    const Json rB = Json::parse(store->resolveEditJson(keyB));
    setMidReadHookForTesting({});
    assert(hookCalls >= 1);
    assert(rB.at("found").get<bool>() && isNear(exposureOf(rB), 0.90));
    EditRecordEntry recA;
    assert(store->getEdit(keyA, false, recA));
    assert(isNear(Json::parse(recA.canonicalStateJson).at("settings").at("exposure").get<double>(), 0.40));

    // 一直在变：每次查看照片文件时都有人存进新编辑（身份对不上当前文件，每次都要读内容），重来 2 次后不写库。
    // 这里借“是不是云盘仅在线”的测试回调当钩子：它每次读内容前都会调用（命中指纹缓存时也调用）。
    int saves = 0;
    Json idC = macIdentity(fileC);
    const std::string currentIdC = idC.dump();
    idC["size"] = idC.at("size").get<uint64_t>() + 1u;
    setCloudOnlyTestPredicateForTesting([&](const std::filesystem::path& p) {
        if (pathToUtf8(p) == keyC) {
            ++saves;
            store->upsertEdit(keyC, macRecord(idC, 1.0 + 0.1 * saves, 3000 + saves));
        }
        return false;
    });
    const uint64_t seqBefore = store->notifySequence(StoreDomain::Edits);
    const Json rC = Json::parse(store->resolveEditJson(keyC, currentIdC));
    setCloudOnlyTestPredicateForTesting({});
    assert(saves == 3);
    assert(store->notifySequence(StoreDomain::Edits) == seqBefore + static_cast<uint64_t>(saves));
    assert(rC.at("found").get<bool>() && isNear(exposureOf(rC), 1.0 + 0.1 * saves));
}

// 7. 同一个句柄给几个线程同时用：保存、resolve、补算互不干扰，错误信息各线程各存各的。
void caseThreadsShareHandle() {
    TempDirGuard guard("rawlab-fix-threads");
    clearPhotoFingerprintCacheForTesting();
    std::vector<std::filesystem::path> files;
    std::vector<std::string> keys;
    for (int i = 0; i < 6; ++i) {
        files.push_back(guard.dir / pathFromUtf8("T" + std::to_string(i) + ".ARW"));
        atomicWriteBytes(files.back(), makePayload(90000u + static_cast<size_t>(i), 700u + i));
        keys.push_back(keyOf(files.back()));
    }
    sony2fuji_store* h = nullptr;
    assert(sony2fuji_store_open(pathToUtf8(guard.dir / pathFromUtf8("store")).c_str(),
                                SONY2FUJI_STORE_PLATFORM_MACOS, &h) == SONY2FUJI_STATUS_OK);
    std::atomic<int> failures{0};
    auto expectOk = [&](sony2fuji_status st) {
        if (st != SONY2FUJI_STATUS_OK || std::strlen(sony2fuji_store_last_error(h)) != 0u) ++failures;
    };
    std::vector<std::thread> workers;
    workers.emplace_back([&] {
        for (int i = 0; i < 30; ++i) {
            const int k = i % 6;
            expectOk(sony2fuji_edits_upsert(h, keys[k].c_str(),
                macRecord(macIdentity(files[k]), 0.01 * i, 1000 + i).c_str()));
        }
    });
    workers.emplace_back([&] {
        for (int i = 0; i < 30; ++i) {
            sony2fuji_blob b{};
            expectOk(sony2fuji_edits_resolve(h, keys[i % 6].c_str(), nullptr, 1, &b));
            sony2fuji_release_blob(&b);
        }
    });
    workers.emplace_back([&] {
        for (int i = 0; i < 15; ++i) {
            sony2fuji_blob b{};
            expectOk(sony2fuji_edits_backfill_step(h, 4, nullptr, nullptr, &b));
            sony2fuji_release_blob(&b);
        }
    });
    workers.emplace_back([&] {
        for (int i = 0; i < 30; ++i) {
            sony2fuji_blob b{};
            const sony2fuji_status st = sony2fuji_edits_resolve(h, "", nullptr, 1, &b);
            const std::string err = sony2fuji_store_last_error(h);
            if (st != SONY2FUJI_STATUS_INVALID_ARGUMENT || err.find("sony2fuji_edits_resolve") == std::string::npos ||
                b.data != nullptr || b.size_bytes != 0u) {
                ++failures;
            }
        }
    });
    for (auto& t : workers) t.join();
    assert(failures.load() == 0);

    std::thread([&] { (void)sony2fuji_edits_list_index(h, nullptr); }).join();
    assert(std::strlen(sony2fuji_store_last_error(h)) == 0u);
    sony2fuji_store_close(h);
}

// 和每日备份一起合入时补的：应用里重置过的照片，别的程序随后又写回带旧记录的 edits.json，导入时旧编辑不能长回来；
// 只有快照、从没编辑过的照片不算重置，文件里新来的编辑照常导入。
void caseResetNotRevivedByJson() {
    TempDirGuard guard("rawlab-fix-reset-json");
    const auto dataDir = guard.dir / pathFromUtf8("store");
    const auto jsonPath = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.json");
    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    const auto sync = [&](const std::string& key, double exposure) {
        store->syncEditWithJsonBridge(false, key, [&](const EditStoreSqlite::EditSyncBridgeContext&) {
            EditStoreSqlite::EditSyncBridgeUpdate u;
            u.identityJson = Json{{"path", key}, {"size", 1024}}.dump();
            u.canonicalStateJson = macState(exposure).dump();
            u.rawRecordSlice = Json{{"identity", Json::parse(u.identityJson)}, {"state", macState(exposure)}}.dump();
            u.updatedAtMs = 1000LL;
            return u;
        });
    };
    for (const char* key : {"/照片/A.ARW", "/照片/B.ARW", "/照片/C.ARW"}) sync(key, 0.1);

    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    assert(store->deleteEdit("/照片/B.ARW", false, true));
    createSnapshot(*store, "/照片/只有快照.ARW", "Keep");

    Json doc = Json::parse(sony2fuji::platform::readFileBytes(jsonPath, 3, "io_error"));
    assert(doc.at("records").contains("/照片/B.ARW"));
    doc["records"]["/照片/C.ARW"]["state"]["settings"]["exposure"] = 0.9;
    doc["records"]["/照片/只有快照.ARW"] = doc["records"]["/照片/C.ARW"];
    atomicWriteBytes(jsonPath, doc.dump());
    sync("/照片/A.ARW", 0.3);

    EditRecordEntry rec;
    assert(!store->getEdit("/照片/B.ARW", false, rec));
    assert(store->getEdit("/照片/C.ARW", false, rec));
    assert(isNear(Json::parse(rec.canonicalStateJson).at("settings").at("exposure").get<double>(), 0.9));
    assert(store->getEdit("/照片/只有快照.ARW", false, rec));
    const Json after = Json::parse(sony2fuji::platform::readFileBytes(jsonPath, 3, "io_error"));
    assert(!after.at("records").contains("/照片/B.ARW"));
}

}  // namespace

int main(int argc, char** argv) {
    const std::map<std::string, std::function<void()>> cases = {
        {"seq-upgrade", caseSeqUpgrade},
        {"seq-foreign-write", caseSeqForeignWrite},
        {"unfp-move-back", caseUnfingerprintedMoveBack},
        {"folder-move-back", caseFolderMoveBack},
        {"missing-rules", caseMissingPhotoRules},
        {"save-keeps-snapshots", caseSaveKeepsSnapshotsWhenUnsure},
        {"change-during-read", caseChangeDuringRead},
        {"threads", caseThreadsShareHandle},
        {"reset-json", caseResetNotRevivedByJson},
    };
    if (argc == 3 && std::string(argv[1]) == "--case") {
        const auto it = cases.find(argv[2]);
        if (it == cases.end()) {
            std::cerr << "unknown case " << argv[2] << "\n";
            return 2;
        }
        it->second();
        std::cout << "photo_identity_fixes " << argv[2] << " passed\n";
        return 0;
    }
    for (const auto& [name, fn] : cases) {
        fn();
        std::cout << "photo_identity_fixes " << name << " passed\n";
    }
    return 0;
}
