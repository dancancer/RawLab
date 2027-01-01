#include "domain/store/edit_store_sqlite.h"
#include "domain/store/gui_store_internal.h"
#include "platform/photo_fingerprint.h"
#include "sqlite3/sqlite3.h"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#endif

namespace {

using sony2fuji::gui_store::GuiStoreOptions;
using sony2fuji::gui_store::GuiStorePlatform;
using sony2fuji::gui_store::syncPhotoEditFromRequestJson;
using sony2fuji::platform::PhotoFileStamp;
using sony2fuji::platform::StoreError;
using sony2fuji::platform::atomicWriteBytes;
using sony2fuji::platform::clearPhotoFingerprintCacheForTesting;
using sony2fuji::platform::pathFromUtf8;
using sony2fuji::platform::pathToUtf8;
using sony2fuji::platform::photoFingerprintBytesReadForTesting;
using sony2fuji::platform::readPhotoFileStamp;
using sony2fuji::platform::resetPhotoFingerprintIoCountersForTesting;
using sony2fuji::platform::setCloudOnlyTestPredicateForTesting;
using sony2fuji::store::EditRecordEntry;
using sony2fuji::store::EditStoreSqlite;
using sony2fuji::store::Json;
using sony2fuji::store::StoreDomain;
using sony2fuji::store::StorePlatform;

struct TempDirGuard {
    std::filesystem::path dir;
    explicit TempDirGuard(const std::string& tag) {
        const auto base = std::filesystem::temp_directory_path();
        const auto stamp = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        dir = base / pathFromUtf8(tag + "-" + stamp);
        std::filesystem::create_directories(dir);
    }
    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

std::string makePhotoPayload(size_t sizeBytes, uint32_t seed) {
    uint32_t x = seed;
    std::string out(sizeBytes, '\0');
    for (size_t i = 0; i < sizeBytes; ++i) {
        x ^= (x << 13);
        x ^= (x >> 17);
        x ^= (x << 5);
        out[i] = static_cast<char>(x & 0xFFu);
    }
    return out;
}

Json buildMacIdentityForFile(const std::filesystem::path& p) {
    PhotoFileStamp st;
    const bool ok = readPhotoFileStamp(p, st);
    assert(ok);
    const int64_t sec = st.mtimeNs / 1000000000LL;
    const int64_t nsec = st.mtimeNs % 1000000000LL;
    const double cfSec = static_cast<double>(sec - 978307200LL) + static_cast<double>(nsec) / 1e9;
    return Json{
        {"fileNumber", st.posixFileNumber},
        {"modified", cfSec},
        {"path", st.resolvedPath},
        {"size", st.fileSize},
    };
}

std::string resolvedKey(const std::filesystem::path& p) {
    PhotoFileStamp st;
    const bool ok = readPhotoFileStamp(p, st);
    assert(ok);
    return st.resolvedPath;
}

void setFixedFileMtimeSec(const std::filesystem::path& p, int64_t unixSec) {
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

Json makeMacRecordJson(const Json& idObj, double exposure, int64_t updatedAtMs) {
    return Json{
        {"identity", idObj},
        {"updated_at_ms", updatedAtMs},
        {"state", {
            {"filmID", "builtin:provia"},
            {"masterRecipeID", nullptr},
            {"settings", {
                {"settingsVersion", 2},
                {"exposure", exposure},
            }},
        }},
    };
}

double exposureFromResolved(const Json& res) {
    return res.at("record").at("state").at("settings").at("exposure").get<double>();
}

void createNamedSnapshot(EditStoreSqlite& store, const std::string& photoKey, const std::string& name, double expVal) {
    const Json req = {
        {"photo_key", photoKey},
        {"rendition", "sdr"},
        {"name", name},
        {"schema_version", 25},
        {"payload", {{"settings", {{"schemaVersion", 25}, {"exposure", expVal}}}}},
    };
    (void)store.createEditSnapshotJson(req.dump());
}

size_t snapshotCount(EditStoreSqlite& store, const std::string& photoKey) {
    const Json list = Json::parse(store.listEditSnapshotsJson(photoKey, "sdr"));
    return list.at("snapshots").size();
}

std::string sqlQuoted(const std::string& s) {
    std::string out = "'";
    for (char ch : s) {
        out += ch;
        if (ch == '\'') out += '\'';
    }
    return out + "'";
}

// 绕过句柄直接改库（造一条在没插的盘上、已有指纹的记录）。
void rawExecSql(const std::filesystem::path& dataDir, const std::string& sql) {
    sqlite3* db = nullptr;
    const auto dbPath = dataDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
    assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    sqlite3_busy_timeout(db, 5000);
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr);
    sqlite3_close(db);
    assert(rc == SQLITE_OK);
}

// 一个“所在的盘没插”的照片路径：Mac 用 /Volumes/<不存在的名字>；Linux 用现有挂盘目录（/media、/run/media、/mnt）
// 下不存在的名字，都没有时用一个空目录（没挂上的自定义挂载点）；Windows 用一个不存在的盘符。
std::string unpluggedDiskPhotoKey(const std::filesystem::path& scratchDir, const std::string& fileName) {
    const std::string tag = "RawLabNoSuchDisk-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
    (void)scratchDir;
    for (char letter = 'Z'; letter >= 'D'; --letter) {
        const std::string root = std::string(1, letter) + ":\\";
        std::error_code ec;
        if (!std::filesystem::exists(pathFromUtf8(root), ec)) {
            return root + tag + "\\DCIM\\" + fileName;
        }
    }
    assert(false && "no unused drive letter for the unplugged-disk case");
    return "";
#elif defined(__APPLE__)
    (void)scratchDir;
    return "/Volumes/" + tag + "/DCIM/" + fileName;
#else
    for (const char* mountBase : {"/media", "/run/media", "/mnt"}) {
        std::error_code ec;
        if (std::filesystem::is_directory(mountBase, ec)) {
            return std::string(mountBase) + "/" + tag + "/DCIM/" + fileName;
        }
    }
    const auto emptyMountPoint = scratchDir / pathFromUtf8("EmptyMountPoint");
    std::filesystem::create_directories(emptyMountPoint);
    return pathToUtf8(emptyMountPoint) + "/" + tag + "/DCIM/" + fileName;
#endif
}

// 1. 规则 1/2、保存零读盘、改名/跨卷搬移/多副本取最新 updated_at_ms 与原位恢复。
void testRelinkCopyMultiReplicaAndZeroReadFastPaths() {
    TempDirGuard guard("rawlab-id-core-basic");
    clearPhotoFingerprintCacheForTesting();

    const auto dataDir = guard.dir / pathFromUtf8("store");
    const auto dirA = guard.dir / pathFromUtf8("AlbumA");
    const auto dirB = guard.dir / pathFromUtf8("AlbumB");
    const auto dirC = guard.dir / pathFromUtf8("AlbumC");
    std::filesystem::create_directories(dirA);
    std::filesystem::create_directories(dirB);
    std::filesystem::create_directories(dirC);

    const std::string rawBytes = makePhotoPayload(300000u, 101u);
    const auto photoA = dirA / pathFromUtf8("DSC_0001.ARW");
    atomicWriteBytes(photoA, rawBytes);
    const std::string keyA = resolvedKey(photoA);

    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);

    // 打开未编辑新照片（库为空）：候选集为空，0 字节照片读盘。
    resetPhotoFingerprintIoCountersForTesting();
    const Json rEmpty = Json::parse(store->resolveEditJson(keyA));
    assert(rEmpty.at("resolution") == "none" && !rEmpty.at("found").get<bool>());
    assert(photoFingerprintBytesReadForTesting() == 0u);

    // 保存编辑时（upsertEdit）：绝不读照片内容（0 字节读盘）。
    clearPhotoFingerprintCacheForTesting();
    resetPhotoFingerprintIoCountersForTesting();
    store->upsertEdit(keyA, makeMacRecordJson(buildMacIdentityForFile(photoA), 0.75, 1000).dump());
    assert(photoFingerprintBytesReadForTesting() == 0u);
    createNamedSnapshot(*store, keyA, "Snap-1", 0.25);

    // 规则 1：位置、大小、时间、文件号都对得上，直接返回 exact，0 字节读盘。
    resetPhotoFingerprintIoCountersForTesting();
    const Json rExact = Json::parse(store->resolveEditJson(keyA));
    assert(rExact.at("resolution") == "exact" && rExact.at("found").get<bool>());
    assert(std::abs(exposureFromResolved(rExact) - 0.75) < 1e-6);
    assert(photoFingerprintBytesReadForTesting() == 0u);

    // 后台补算一次指纹，使 keyA 拥有持久化内容指纹。
    const Json bf = Json::parse(store->backfillFingerprintsStepJson(16));
    assert(bf.at("updated") == 1);

    // 复制到新目录并改名（模拟跨卷移动/副本，inode 与路径全变，原文件仍在）：复制编辑与快照，原记录保留。
    const auto photoB = dirB / pathFromUtf8("Renamed_0001.ARW");
    atomicWriteBytes(photoB, rawBytes);
    const std::string keyB = resolvedKey(photoB);

    const Json rCopied = Json::parse(store->resolveEditJson(keyB));
    assert(rCopied.at("resolution") == "copied" && rCopied.at("found").get<bool>());
    assert(rCopied.at("matched_from_key") == keyA);
    assert(rCopied.at("copied_snapshot_count") == 1);
    assert(std::abs(exposureFromResolved(rCopied) - 0.75) < 1e-6);
    assert(snapshotCount(*store, keyB) == 1u);

    // 修改副本 B 为 1.50（updated_at_ms=2000），原图 A 仍为 0.75（updated_at_ms=1000），互不影响。
    store->upsertEdit(keyB, makeMacRecordJson(buildMacIdentityForFile(photoB), 1.50, 2000).dump());
    const Json rStillA = Json::parse(store->resolveEditJson(keyA));
    assert(rStillA.at("resolution") == "exact");
    assert(std::abs(exposureFromResolved(rStillA) - 0.75) < 1e-6);

    // 再复制出第三份 C：多份候选时按 (updated_at_ms DESC, photo_key ASC) 取最新的 B（1.50）。
    const auto photoC = dirC / pathFromUtf8("ThirdCopy.ARW");
    atomicWriteBytes(photoC, rawBytes);
    const std::string keyC = resolvedKey(photoC);
    const Json rThird = Json::parse(store->resolveEditJson(keyC));
    assert(rThird.at("resolution") == "copied");
    assert(rThird.at("matched_from_key") == keyB);
    assert(std::abs(exposureFromResolved(rThird) - 1.50) < 1e-6);

    // 模拟原位从备份恢复 photoA（路径与内容相同，但重写文件导致 mtime 与 inode 变了）：自动 relinked 刷新身份，不弹窗，快照仍在。
    atomicWriteBytes(photoA, rawBytes);
    setFixedFileMtimeSec(photoA, 1700000999LL);
    const Json rRestored = Json::parse(store->resolveEditJson(keyA));
    assert(rRestored.at("resolution") == "relinked" && rRestored.at("found").get<bool>());
    assert(snapshotCount(*store, keyA) == 1u);
}

// 2. 批复 1：搬家 -> 接回 -> 重置 -> 重开仍空 -> 再搬一次仍空（快照照常接回）-> 撤销重置恢复 -> 旧位置记录没动。
void testResetDoesNotResurrectOldEditsAcrossMoves() {
    TempDirGuard guard("rawlab-id-reset");
    clearPhotoFingerprintCacheForTesting();

    const auto dataDir = guard.dir / pathFromUtf8("store");
    const auto p1 = guard.dir / pathFromUtf8("loc1.arw");
    const auto p2 = guard.dir / pathFromUtf8("loc2.arw");
    const auto p3 = guard.dir / pathFromUtf8("loc3.arw");
    const std::string content = makePhotoPayload(280000u, 202u);
    atomicWriteBytes(p1, content);
    const std::string k1 = resolvedKey(p1);

    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    store->upsertEdit(k1, makeMacRecordJson(buildMacIdentityForFile(p1), 1.10, 1000).dump());
    createNamedSnapshot(*store, k1, "KeepSnap", 0.50);
    (void)store->backfillFingerprintsStepJson(16);

    // 搬家到 p2 并打开接回。
    std::filesystem::rename(p1, p2);
    const std::string k2 = resolvedKey(p2);
    const Json r2 = Json::parse(store->resolveEditJson(k2));
    assert(r2.at("resolution") == "copied" && r2.at("found").get<bool>());
    assert(snapshotCount(*store, k2) == 1u);

    // 在 p2 执行桌面“全部重置”（deleteEdit writeTombstone=false），重开 p2 必须是空的 none。
    assert(store->deleteEdit(k2, /*writeTombstone=*/false, /*clearMigration=*/false));
    const Json r2AfterReset = Json::parse(store->resolveEditJson(k2));
    assert(r2AfterReset.at("resolution") == "none" && !r2AfterReset.at("found").get<bool>());

    // 再从 p2 搬到 p3 打开：编辑仍是空的 none，但命名快照照常接回！
    std::filesystem::rename(p2, p3);
    const std::string k3 = resolvedKey(p3);
    const Json r3 = Json::parse(store->resolveEditJson(k3));
    assert(r3.at("resolution") == "none" && !r3.at("found").get<bool>());
    assert(r3.at("copied_snapshot_count") == 1);
    assert(snapshotCount(*store, k3) == 1u);

    // 撤销重置（重新 upsert）：编辑立刻回来；且最初旧位置 k1 的数据库记录自始至终未动。
    store->upsertEdit(k3, makeMacRecordJson(buildMacIdentityForFile(p3), 1.10, 1500).dump());
    const Json r3Undo = Json::parse(store->resolveEditJson(k3));
    assert(r3Undo.at("found").get<bool>() && std::abs(exposureFromResolved(r3Undo) - 1.10) < 1e-6);

    EditRecordEntry untouchedK1;
    assert(store->getEdit(k1, false, untouchedK1));
    assert(std::abs(Json::parse(untouchedK1.canonicalStateJson).at("settings").at("exposure").get<double>() - 1.10) < 1e-6);
}

// 3. 补充规则（201-reply2）：搬走、改过（或重置）、又搬回原位的全部 5 种情形。
void testMoveOutModifyOrResetAndMoveBack() {
    TempDirGuard guard("rawlab-id-moveback");
    clearPhotoFingerprintCacheForTesting();

    const auto dataDir = guard.dir / pathFromUtf8("store");
    const auto dirA = guard.dir / pathFromUtf8("A");
    const auto dirB = guard.dir / pathFromUtf8("B");
    std::filesystem::create_directories(dirA);
    std::filesystem::create_directories(dirB);

    const std::string content = makePhotoPayload(270000u, 303u);
    const auto fileA = dirA / pathFromUtf8("1.ARW");
    const auto fileB = dirB / pathFromUtf8("1.ARW");
    atomicWriteBytes(fileA, content);
    const std::string keyA = resolvedKey(fileA);

    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    // A/1.ARW 调成 e1 (0.40) 并建快照 S1，补齐指纹。
    store->upsertEdit(keyA, makeMacRecordJson(buildMacIdentityForFile(fileA), 0.40, 1000).dump());
    createNamedSnapshot(*store, keyA, "S1", 0.40);
    (void)store->backfillFingerprintsStepJson(16);

    // 移到 B/1.ARW（rename 不改大小、时间、文件号），接回 e1，改成 e2 (1.80) 并新增快照 S2。
    std::filesystem::rename(fileA, fileB);
    const std::string keyB = resolvedKey(fileB);
    const Json rAtB = Json::parse(store->resolveEditJson(keyB));
    assert(rAtB.at("resolution") == "copied" && std::abs(exposureFromResolved(rAtB) - 0.40) < 1e-6);
    store->upsertEdit(keyB, makeMacRecordJson(buildMacIdentityForFile(fileB), 1.80, 2000).dump());
    createNamedSnapshot(*store, keyB, "S2", 1.80);

    // 再移回 A/1.ARW：B 文件夹还在、B/1.ARW 文件已不在 -> 打开 A 应拿到最新的 e2 (1.80)，快照合并为 S1+S2 共 2 个，B 记录不动。
    std::filesystem::rename(fileB, fileA);
    const Json rBackA = Json::parse(store->resolveEditJson(keyA));
    assert(rBackA.at("resolution") == "copied" && rBackA.at("found").get<bool>());
    assert(rBackA.at("matched_from_key") == keyB);
    assert(std::abs(exposureFromResolved(rBackA) - 1.80) < 1e-6);
    assert(snapshotCount(*store, keyA) == 2u);
    EditRecordEntry recB;
    assert(store->getEdit(keyB, false, recB));
    assert(std::abs(Json::parse(recB.canonicalStateJson).at("settings").at("exposure").get<double>() - 1.80) < 1e-6);

    // 搬回来之后再打开一次 A：不再写库，notify_seq 不变，快照数量不变。
    const uint64_t seqBeforeSecondOpen = store->notifySequence(StoreDomain::Edits);
    const Json rBackASecond = Json::parse(store->resolveEditJson(keyA));
    assert(rBackASecond.at("resolution") == "exact" && std::abs(exposureFromResolved(rBackASecond) - 1.80) < 1e-6);
    assert(store->notifySequence(StoreDomain::Edits) == seqBeforeSecondOpen);
    assert(snapshotCount(*store, keyA) == 2u);

    // 复制而不是移动：A 是 1.80，B 也存在且改成 2.50，两个文件都在 -> 打开 A 仍是自己的 1.80。
    atomicWriteBytes(fileB, content);
    (void)store->resolveEditJson(keyB);
    store->upsertEdit(keyB, makeMacRecordJson(buildMacIdentityForFile(fileB), 2.50, 3000).dump());
    const Json rBothExist = Json::parse(store->resolveEditJson(keyA));
    assert(rBothExist.at("resolution") == "exact");
    assert(std::abs(exposureFromResolved(rBothExist) - 1.80) < 1e-6);
    std::filesystem::remove(fileB);

    // B 所在的盘没插（Mac 的 /Volumes/<不存在的名字>、Linux 的挂盘目录、Windows 不存在的盘符），那里存了更新的 -1.20：打开 A 仍是自己的 1.80。
    const std::string keyDisk = unpluggedDiskPhotoKey(guard.dir, "1.ARW");
    Json diskId = buildMacIdentityForFile(fileA);
    diskId["path"] = keyDisk;
    store->upsertEdit(keyDisk, makeMacRecordJson(diskId, -1.20, 4000).dump());
    rawExecSql(dataDir,
        "UPDATE edit_fingerprints SET content_fingerprint = (SELECT content_fingerprint FROM edit_fingerprints "
        "WHERE photo_key = " + sqlQuoted(keyA) + ") WHERE photo_key = " + sqlQuoted(keyDisk) + ";");
    const Json rUnmounted = Json::parse(store->resolveEditJson(keyA));
    assert(rUnmounted.at("resolution") == "exact");
    assert(std::abs(exposureFromResolved(rUnmounted) - 1.80) < 1e-6);

    // 在 B 里重置，再搬回 A：得到“没有编辑”（none），二次打开 notify_seq 不变。
    std::filesystem::rename(fileA, fileB);
    (void)store->resolveEditJson(keyB);
    assert(store->deleteEdit(keyB, false, false));
    std::filesystem::rename(fileB, fileA);
    const Json rResetBack = Json::parse(store->resolveEditJson(keyA));
    assert(rResetBack.at("resolution") == "none" && !rResetBack.at("found").get<bool>());
    const uint64_t seqAfterResetBack = store->notifySequence(StoreDomain::Edits);
    const Json rResetBack2 = Json::parse(store->resolveEditJson(keyA));
    assert(rResetBack2.at("resolution") == "none" && !rResetBack2.at("found").get<bool>());
    assert(store->notifySequence(StoreDomain::Edits) == seqAfterResetBack);
}

// 4. 批复 2：三张等大小、同修改时间的连拍，删掉第一张再改号后，各自拿到自己的编辑。
void testBurstEqualSizeSameMtimeDeleteFirstAndRenumber() {
    TempDirGuard guard("rawlab-id-burst");
    clearPhotoFingerprintCacheForTesting();

    const auto dataDir = guard.dir / pathFromUtf8("store");
    const auto f1 = guard.dir / pathFromUtf8("DSC_0101.ARW");
    const auto f2 = guard.dir / pathFromUtf8("DSC_0102.ARW");
    const auto f3 = guard.dir / pathFromUtf8("DSC_0103.ARW");

    // 三张 320 KiB 未压缩 RAW：前 64 KiB 头完全一致，中尾像素不同，修改时间完全相同。
    const std::string baseRaw = makePhotoPayload(327680u, 500u);
    std::string raw1 = baseRaw;
    std::string raw2 = baseRaw;
    raw2[160000u] ^= 0x11u;
    std::string raw3 = baseRaw;
    raw3[320000u] ^= 0x22u;

    atomicWriteBytes(f1, raw1);
    atomicWriteBytes(f2, raw2);
    atomicWriteBytes(f3, raw3);
    constexpr int64_t kBurstSec = 1735689600LL;
    setFixedFileMtimeSec(f1, kBurstSec);
    setFixedFileMtimeSec(f2, kBurstSec);
    setFixedFileMtimeSec(f3, kBurstSec);

    const std::string k1 = resolvedKey(f1);
    const std::string k2 = resolvedKey(f2);
    const std::string k3 = resolvedKey(f3);

    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    store->upsertEdit(k1, makeMacRecordJson(buildMacIdentityForFile(f1), 0.10, 1000).dump());
    store->upsertEdit(k2, makeMacRecordJson(buildMacIdentityForFile(f2), 0.20, 1001).dump());
    store->upsertEdit(k3, makeMacRecordJson(buildMacIdentityForFile(f3), 0.30, 1002).dump());
    (void)store->backfillFingerprintsStepJson(16);

    // 删掉第一张 f1，把 f2 改名为 f1，把 f3 改名为 f2。
    std::filesystem::remove(f1);
    std::filesystem::rename(f2, f1);
    std::filesystem::rename(f3, f2);

    const Json resNew1 = Json::parse(store->resolveEditJson(k1));
    const Json resNew2 = Json::parse(store->resolveEditJson(k2));
    assert(resNew1.at("found").get<bool>() && std::abs(exposureFromResolved(resNew1) - 0.20) < 1e-6);
    assert(resNew2.at("found").get<bool>() && std::abs(exposureFromResolved(resNew2) - 0.30) < 1e-6);

    // 被删掉并顶替的原第一张若从废纸篓恢复到别处，也能从 displaced_edits 找回 0.10。
    const auto recovered1 = guard.dir / pathFromUtf8("Recovered_0101.ARW");
    atomicWriteBytes(recovered1, raw1);
    const Json resRec1 = Json::parse(store->resolveEditJson(resolvedKey(recovered1)));
    assert(resRec1.at("found").get<bool>() && std::abs(exposureFromResolved(resRec1) - 0.10) < 1e-6);
}

// 5. 规则 5（同位置换异物询问一次：沿用 / 不沿用不再问 / 直接保存归档）、规则 4（2s 无指纹搬家）、Linux 1s 兼容、CLI 先调参与后台补算。
void testDecisionRule4LinuxCompatBackfillAndCliRelink() {
    TempDirGuard guard("rawlab-id-rules45");
    clearPhotoFingerprintCacheForTesting();

    const auto dataDir = guard.dir / pathFromUtf8("store");
    auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);

    // 5a. 同位置换成完全不同照片 -> needs_decision -> 选“不沿用”后不再问第二次，旧照片在新路径可从 displaced_edits 找回。
    const auto slotPath = guard.dir / pathFromUtf8("slot.arw");
    const std::string oldBytes = makePhotoPayload(150000u, 601u);
    const std::string newBytes = makePhotoPayload(180000u, 602u);
    atomicWriteBytes(slotPath, oldBytes);
    const std::string slotKey = resolvedKey(slotPath);
    store->upsertEdit(slotKey, makeMacRecordJson(buildMacIdentityForFile(slotPath), -0.65, 1000).dump());
    createNamedSnapshot(*store, slotKey, "OldPhotoSnap", -0.65);
    (void)store->backfillFingerprintsStepJson(16);

    atomicWriteBytes(slotPath, newBytes);
    const Json nd = Json::parse(store->resolveEditJson(slotKey));
    assert(nd.at("resolution") == "needs_decision" && !nd.at("found").get<bool>());
    assert(std::abs(nd.at("previous_record").at("state").at("settings").at("exposure").get<double>() - (-0.65)) < 1e-6);

    const Json dismissed = Json::parse(store->resolveEditDecisionJson(
        slotKey, "", nd.at("current_fingerprint").get<std::string>(), /*adoptPrevious=*/false));
    assert(dismissed.at("resolution") == "none" && !dismissed.at("found").get<bool>());
    assert(snapshotCount(*store, slotKey) == 0u);

    // 再次打开同一位置的新照片：这个位置已无记录，直接返 none，绝不再问第二次。
    const Json secondOpen = Json::parse(store->resolveEditJson(slotKey));
    assert(secondOpen.at("resolution") == "none" && !secondOpen.at("found").get<bool>());

    // 旧照片在另一个位置出现时，能从 displaced_edits 完整找回编辑与快照。
    const auto rescuedOld = guard.dir / pathFromUtf8("rescued_old.arw");
    atomicWriteBytes(rescuedOld, oldBytes);
    const Json rescuedRes = Json::parse(store->resolveEditJson(resolvedKey(rescuedOld)));
    assert(rescuedRes.at("resolution") == "copied" && rescuedRes.at("found").get<bool>());
    assert(std::abs(exposureFromResolved(rescuedRes) - (-0.65)) < 1e-6);
    assert(snapshotCount(*store, resolvedKey(rescuedOld)) == 1u);

    // 5b. 测试“沿用”分支（adoptPrevious=true）。
    const auto adoptSlot = guard.dir / pathFromUtf8("adopt.arw");
    atomicWriteBytes(adoptSlot, makePhotoPayload(90000u, 603u));
    const std::string adoptKey = resolvedKey(adoptSlot);
    store->upsertEdit(adoptKey, makeMacRecordJson(buildMacIdentityForFile(adoptSlot), 0.95, 1100).dump());
    (void)store->backfillFingerprintsStepJson(16);
    atomicWriteBytes(adoptSlot, makePhotoPayload(95000u, 604u));
    const Json nd2 = Json::parse(store->resolveEditJson(adoptKey));
    assert(nd2.at("resolution") == "needs_decision");
    const Json adopted = Json::parse(store->resolveEditDecisionJson(
        adoptKey, "", nd2.at("current_fingerprint").get<std::string>(), /*adoptPrevious=*/true));
    assert(adopted.at("resolution") == "relinked" && adopted.at("found").get<bool>());
    assert(std::abs(exposureFromResolved(adopted) - 0.95) < 1e-6);
    const Json afterAdopt = Json::parse(store->resolveEditJson(adoptKey));
    assert(afterAdopt.at("resolution") == "exact");

    // 5c. 规则 4：尚未补算指纹前照片搬走了（跨 exFAT 时间戳相差 2 秒以内），同名+同大小+2s 内时间且原文件已不在 -> 接回！
    clearPhotoFingerprintCacheForTesting();
    const auto unfpSrc = guard.dir / pathFromUtf8("Sub1") / pathFromUtf8("EXFAT_01.ARW");
    const auto unfpDst = guard.dir / pathFromUtf8("Sub2") / pathFromUtf8("EXFAT_01.ARW");
    std::filesystem::create_directories(unfpSrc.parent_path());
    std::filesystem::create_directories(unfpDst.parent_path());
    const std::string exfatBytes = makePhotoPayload(120000u, 605u);
    atomicWriteBytes(unfpSrc, exfatBytes);
    setFixedFileMtimeSec(unfpSrc, 1730000000LL);
    const std::string unfpSrcKey = resolvedKey(unfpSrc);
    store->upsertEdit(unfpSrcKey, makeMacRecordJson(buildMacIdentityForFile(unfpSrc), 1.35, 1200).dump());

    std::filesystem::remove(unfpSrc);
    atomicWriteBytes(unfpDst, exfatBytes);
    setFixedFileMtimeSec(unfpDst, 1730000002LL); // 相差 2 秒（exFAT 精度）
    const Json rRule4 = Json::parse(store->resolveEditJson(resolvedKey(unfpDst)));
    assert(rRule4.at("resolution") == "copied" && std::abs(exposureFromResolved(rRule4) - 1.35) < 1e-6);

    // 5d. Linux 没有指纹的旧记录继续允许 1 秒时间容差，不误弹询问。
    clearPhotoFingerprintCacheForTesting();
    const auto linuxPhoto = guard.dir / pathFromUtf8("linux_legacy.arw");
    atomicWriteBytes(linuxPhoto, makePhotoPayload(80000u, 606u));
    setFixedFileMtimeSec(linuxPhoto, 1731000000LL);
    const std::string linuxKey = resolvedKey(linuxPhoto);
    store->upsertEdit(linuxKey, makeMacRecordJson(buildMacIdentityForFile(linuxPhoto), 0.55, 1300).dump());
    setFixedFileMtimeSec(linuxPhoto, 1731000001LL); // 相差 1 秒且尚无指纹
    store->setLinuxLegacyTimeToleranceForTesting(true);
    const Json rLinux1s = Json::parse(store->resolveEditJson(linuxKey));
    assert(rLinux1s.at("resolution") == "exact" && std::abs(exposureFromResolved(rLinux1s) - 0.55) < 1e-6);
    store->setLinuxLegacyTimeToleranceForTesting(false);

    // 5e. 搬家后未开 GUI，直接用 CLI syncPhotoEditFromRequestJson 改单个滑杆：先按指纹接回旧记录（保留旧色彩与快照）再合并。
    const auto cliSrc = guard.dir / pathFromUtf8("cli_before.arw");
    const auto cliDst = guard.dir / pathFromUtf8("cli_after.arw");
    const std::string cliBytes = makePhotoPayload(200000u, 607u);
    atomicWriteBytes(cliSrc, cliBytes);
    const std::string cliSrcKey = resolvedKey(cliSrc);
    GuiStoreOptions guiOpts;
    guiOpts.targetPlatform = GuiStorePlatform::MacOS;
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", cliSrcKey},
        {"is_raster", false},
        {"film_id", "builtin:velvia"},
        {"auto_snapshot", false},
        {"adjustments", {{"exposure", 0.30}, {"contrast", 22.0}}},
    }.dump(), guiOpts).ok);
    createNamedSnapshot(*store, cliSrcKey, "CliSnap", 0.30);
    (void)store->backfillFingerprintsStepJson(32);

    std::filesystem::rename(cliSrc, cliDst);
    const std::string cliDstKey = resolvedKey(cliDst);
    const auto syncMovedRes = syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", cliDstKey},
        {"is_raster", false},
        {"auto_snapshot", false},
        {"adjustments", {{"exposure", 0.80}}},
    }.dump(), guiOpts);
    assert(syncMovedRes.ok);
    const Json syncOut = Json::parse(syncMovedRes.resultJson);
    assert(syncOut.at("action") == "updated");
    assert(syncOut.at("filmID") == "builtin:velvia");
    EditRecordEntry mergedCliRec;
    assert(store->getEdit(cliDstKey, false, mergedCliRec));
    const Json mergedSt = Json::parse(mergedCliRec.canonicalStateJson).at("settings");
    assert(std::abs(mergedSt.at("exposure").get<double>() - 0.80) < 1e-6);
    assert(std::abs(mergedSt.at("contrast").get<double>() - 22.0) < 1e-6);
    assert(snapshotCount(*store, cliDstKey) == 1u);

    // 5f. 后台补算跳过拔掉硬盘路径与云盘仅在线文件、不改 notify_seq、支持中途取消。
    clearPhotoFingerprintCacheForTesting();
    const std::string unpluggedKey = pathToUtf8(guard.dir / pathFromUtf8("UnpluggedVol") / pathFromUtf8("miss.arw"));
    store->upsertEdit(unpluggedKey, makeMacRecordJson(
        Json{{"fileNumber", 77}, {"modified", 700000000.0}, {"path", unpluggedKey}, {"size", 99999}}, 0.2, 1400).dump());
    const auto cloudFile = guard.dir / pathFromUtf8("cloud_backfill.arw");
    atomicWriteBytes(cloudFile, makePhotoPayload(60000u, 608u));
    store->upsertEdit(resolvedKey(cloudFile), makeMacRecordJson(buildMacIdentityForFile(cloudFile), 0.3, 1401).dump());

    setCloudOnlyTestPredicateForTesting([&](const std::filesystem::path& p) {
        return pathToUtf8(p.filename()) == "cloud_backfill.arw";
    });
    const uint64_t seqBeforeBf = store->notifySequence(StoreDomain::Edits);
    const Json bfSkip = Json::parse(store->backfillFingerprintsStepJson(32));
    setCloudOnlyTestPredicateForTesting({});
    assert(bfSkip.at("skipped_cloud_only").get<int>() >= 1);
    assert(bfSkip.at("skipped_missing").get<int>() >= 1);
    assert(bfSkip.at("done_for_session").get<bool>());
    assert(store->notifySequence(StoreDomain::Edits) == seqBeforeBf);
    EditRecordEntry stillThereUnplugged;
    assert(store->getEdit(unpluggedKey, false, stillThereUnplugged));

    bool gotCancelled = false;
    try {
        (void)store->backfillFingerprintsStepJson(16, []() { return true; });
    } catch (const StoreError& err) {
        gotCancelled = (err.status == 7 && err.code == "cancelled");
    }
    assert(gotCancelled);

    // 5g. iOS 与 Android 平台完全旁路，行为零变化。
    for (const StorePlatform mobilePlat : {StorePlatform::IOS, StorePlatform::Android}) {
        const auto mDir = guard.dir / pathFromUtf8(mobilePlat == StorePlatform::IOS ? "ios" : "android");
        auto mStore = EditStoreSqlite::openEditsOnly(mDir, mobilePlat);
        mStore->upsertEdit("photo:asset-1", R"({"settings":{"settingsVersion":2,"exposure":0.45}})");
        assert(mStore->deleteEdit("photo:asset-1", /*writeTombstone=*/true, false));
        EditRecordEntry tomb;
        assert(!mStore->getEdit("photo:asset-1", false, tomb));
        assert(mStore->getEdit("photo:asset-1", true, tomb) && tomb.deletedTombstone);
    }
}

}  // namespace

int main() {
    testRelinkCopyMultiReplicaAndZeroReadFastPaths();
    testResetDoesNotResurrectOldEditsAcrossMoves();
    testMoveOutModifyOrResetAndMoveBack();
    testBurstEqualSizeSameMtimeDeleteFirstAndRenumber();
    testDecisionRule4LinuxCompatBackfillAndCliRelink();
    std::cout << "photo_identity_store_tests passed\n";
    return 0;
}
