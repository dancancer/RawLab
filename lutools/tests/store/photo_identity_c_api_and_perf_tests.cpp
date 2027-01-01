#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_photo_identity.h"

#include "domain/store/edit_store_sqlite.h"
#include "nlohmann/json.hpp"
#include "platform/file_lock.h"
#include "platform/photo_fingerprint.h"
#include "sqlite3/sqlite3.h"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using Json = nlohmann::json;
using sony2fuji::platform::PhotoFileStamp;
using sony2fuji::platform::atomicWriteBytes;
using sony2fuji::platform::clearPhotoFingerprintCacheForTesting;
using sony2fuji::platform::pathFromUtf8;
using sony2fuji::platform::pathToUtf8;
using sony2fuji::platform::photoFingerprintBytesReadForTesting;
using sony2fuji::platform::readPhotoFileStamp;
using sony2fuji::platform::resetPhotoFingerprintIoCountersForTesting;
using sony2fuji::platform::setCloudOnlyTestPredicateForTesting;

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

struct BlobGuard {
    sony2fuji_blob blob{};
    ~BlobGuard() { sony2fuji_release_blob(&blob); }
    std::string str() const {
        if (!blob.data || blob.size_bytes == 0u) return "";
        return std::string(static_cast<const char*>(blob.data), blob.size_bytes);
    }
};

struct StoreGuard {
    sony2fuji_store* ptr = nullptr;
    ~StoreGuard() {
        if (ptr) sony2fuji_store_close(ptr);
    }
};

std::string makeBytes(size_t n, uint32_t seed) {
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

Json macIdentityJsonFor(const std::filesystem::path& p, std::string& outResolvedPath) {
    PhotoFileStamp st;
    const bool ok = readPhotoFileStamp(p, st);
    assert(ok);
    outResolvedPath = st.resolvedPath;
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

// 1. C ABI 参数校验、Windows 忽略大小写与 FileID/Created 线索、奇数生僻 CJK + Emoji 路径测试。
void testCAbiContractsWindowsModeAndOddCjkPaths() {
    TempDirGuard guard("rawlab-cabi-photo-id");
    clearPhotoFingerprintCacheForTesting();

    // 参数校验与错误码检查。
    BlobGuard fpBlob;
    uint64_t fSize = 99;
    assert(sony2fuji_photo_fingerprint_file(nullptr, 1, &fSize, &fpBlob.blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(fSize == 0u);
    assert(sony2fuji_photo_fingerprint_file("", 1, nullptr, &fpBlob.blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_photo_fingerprint_file("/nonexistent/missing_rawlab_file.arw", 1, &fSize, &fpBlob.blob) ==
           SONY2FUJI_STATUS_IO_ERROR);

    const auto oddDir = guard.dir / pathFromUtf8("𠀀摄影目录📸");
    std::filesystem::create_directories(oddDir);
    const auto oddPhoto = oddDir / pathFromUtf8("𪚥奇名🖼️.ARW");
    const std::string rawContent = makeBytes(310000u, 1234u);
    atomicWriteBytes(oddPhoto, rawContent);

    // 云盘仅在线：allow_cloud_download=0 返回 OK 且空 blob；1 返回 32 字节指纹。
    setCloudOnlyTestPredicateForTesting([&](const std::filesystem::path& p) {
        return pathToUtf8(p.filename()) == "𪚥奇名🖼️.ARW";
    });
    assert(sony2fuji_photo_fingerprint_file(pathToUtf8(oddPhoto).c_str(), 0, &fSize, &fpBlob.blob) == SONY2FUJI_STATUS_OK);
    assert(fSize == 310000u && fpBlob.blob.size_bytes == 0u);
    assert(sony2fuji_photo_fingerprint_file(pathToUtf8(oddPhoto).c_str(), 1, &fSize, &fpBlob.blob) == SONY2FUJI_STATUS_OK);
    setCloudOnlyTestPredicateForTesting({});
    assert(fSize == 310000u && fpBlob.str().size() == 32u);
    const std::string expectedFp = fpBlob.str();

    // Windows 平台模式：大小写盘符/路径、FileID+Created 线索变化核对与跨路径接回。
    const auto winStoreDir = guard.dir / pathFromUtf8("win-store");
    StoreGuard winStore;
    assert(sony2fuji_store_open(
               pathToUtf8(winStoreDir).c_str(),
               SONY2FUJI_STORE_PLATFORM_WINDOWS,
               &winStore.ptr) == SONY2FUJI_STATUS_OK);

    assert(sony2fuji_edits_resolve(nullptr, "x", nullptr, 1, &fpBlob.blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_resolve(winStore.ptr, "", nullptr, 1, &fpBlob.blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(std::strlen(sony2fuji_store_last_error(winStore.ptr)) > 0u);
    assert(sony2fuji_edits_resolve_decision(winStore.ptr, "", nullptr, nullptr, 0, &fpBlob.blob) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_list_index(winStore.ptr, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_backfill_step(winStore.ptr, 16, nullptr, nullptr, nullptr) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);

    // 用真实本地路径配合 Windows 格式 Identity JSON 测试 Windows 模式下的大小写、FileID 刷新与搬家复制。
    PhotoFileStamp oddStamp;
    assert(readPhotoFileStamp(oddPhoto, oddStamp));
    const std::string realOddPath = oddStamp.resolvedPath;
    const int64_t realOddWinTicks = (oddStamp.mtimeNs / 100LL) + 621355968000000000LL;
    clearPhotoFingerprintCacheForTesting();
    const Json winId1 = {
        {"Path", realOddPath},
        {"Length", 310000},
        {"Modified", realOddWinTicks},
        {"Created", 638600000000000000LL},
        {"FileID", "11111111-00000001-00000002"},
    };
    const Json winRec1 = {
        {"Identity", winId1},
        {"Look", "builtin:astia"},
        {"Settings", {
            {"SettingsVersion", 2},
            {"Values", {1.0, 0.90, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0}},
        }},
    };
    assert(sony2fuji_edits_upsert(winStore.ptr, realOddPath.c_str(), winRec1.dump().c_str()) == SONY2FUJI_STATUS_OK);

    // 列表索引：零读盘返回活跃项与 candidate_sizes。
    BlobGuard idxBlob;
    assert(sony2fuji_edits_list_index(winStore.ptr, &idxBlob.blob) == SONY2FUJI_STATUS_OK);
    const Json idxJson = Json::parse(idxBlob.str());
    assert(idxJson.at("entries").size() == 1u);
    assert(idxJson.at("entries")[0].at("file_size") == 310000u);
    assert(idxJson.at("candidate_sizes").size() == 1u && idxJson.at("candidate_sizes")[0] == 310000u);

    // 取消回调返回非 0 时，sony2fuji_edits_backfill_step 必须返回 SONY2FUJI_STATUS_CANCELLED。
    BlobGuard cancelBlob;
    auto alwaysCancel = [](void* ctx) -> int {
        *static_cast<int*>(ctx) += 1;
        return 1;
    };
    int cancelCalls = 0;
    assert(sony2fuji_edits_backfill_step(winStore.ptr, 16, alwaysCancel, &cancelCalls, &cancelBlob.blob) ==
           SONY2FUJI_STATUS_CANCELLED);
    assert(cancelCalls >= 1);

    // 取消之后再次正常运行 backfill_step：断点续传完成指纹补算。
    BlobGuard okBfBlob;
    assert(sony2fuji_edits_backfill_step(winStore.ptr, 16, nullptr, nullptr, &okBfBlob.blob) ==
           SONY2FUJI_STATUS_OK);
    assert(Json::parse(okBfBlob.str()).at("updated") == 1);

    // FileID 变了但文件内容指纹一致 -> 核对指纹后 relinked 并刷新 FileID；搬到另一路径 -> copied！
    Json winIdNewFileId = winId1;
    winIdNewFileId["FileID"] = "22222222-00000009-00000008";
    BlobGuard resRelink;
    assert(sony2fuji_edits_resolve(
               winStore.ptr,
               realOddPath.c_str(),
               winIdNewFileId.dump().c_str(),
               1,
               &resRelink.blob) == SONY2FUJI_STATUS_OK);
    const Json relinkJ = Json::parse(resRelink.str());
    assert(relinkJ.at("found").get<bool>());
    assert(relinkJ.at("record").at("identity").at("FileID") == "22222222-00000009-00000008");

    const auto movedWinPhoto = oddDir / pathFromUtf8("Moved_𪚥.ARW");
    atomicWriteBytes(movedWinPhoto, rawContent);
    std::string realMovedPath;
    (void)macIdentityJsonFor(movedWinPhoto, realMovedPath);
    const Json winIdMoved = {
        {"Path", realMovedPath},
        {"Length", 310000},
        {"Modified", 638700000999000000LL},
        {"Created", 638700000999000000LL},
        {"FileID", "33333333-00000001-00000001"},
    };
    BlobGuard resMoved;
    assert(sony2fuji_edits_resolve(
               winStore.ptr,
               realMovedPath.c_str(),
               winIdMoved.dump().c_str(),
               1,
               &resMoved.blob) == SONY2FUJI_STATUS_OK);
    const Json movedJ = Json::parse(resMoved.str());
    assert(movedJ.at("resolution") == "copied" && movedJ.at("found").get<bool>());
    assert(movedJ.at("current_fingerprint") == expectedFp);
    assert(std::abs(movedJ.at("record").at("state").at("settings").at("exposure").get<double>() - 0.90) < 1e-6);
}

// 2. 1000 张等大小的照片，只有 1 张有编辑：测量第一次扫描总读盘字节与耗时，验证第二次扫描一个字节都不读。
void testThousandEqualSizePhotosFirstAndSecondScan() {
    TempDirGuard guard("rawlab-1000-equal-raws");
    clearPhotoFingerprintCacheForTesting();

    constexpr int kPhotoCount = 1000;
    constexpr size_t kEqualRawBytes = 300000u; // > 256 KiB，触发头/中/尾三段各 64 KiB 采样
    const auto storeDir = guard.dir / pathFromUtf8("store");
    const auto folderDir = guard.dir / pathFromUtf8("Folder1000");
    std::filesystem::create_directories(folderDir);

    const std::string commonTemplate = makeBytes(kEqualRawBytes, 9000u);
    std::vector<std::string> photoKeys;
    photoKeys.reserve(kPhotoCount);

    for (int i = 0; i < kPhotoCount; ++i) {
        std::string payload = commonTemplate;
        // 前 64 KiB 文件头保持相同，在中段写入唯一编号，使 1000 张等大小照片内容各异。
        const uint32_t tag = static_cast<uint32_t>(i + 1);
        std::memcpy(payload.data() + (kEqualRawBytes - 65536u) / 2u + 32u, &tag, sizeof(tag));

        char nameBuf[32];
        std::snprintf(nameBuf, sizeof(nameBuf), "DSC_%04d.ARW", i);
        const auto p = folderDir / pathFromUtf8(nameBuf);
        atomicWriteBytes(p, payload);
        std::string rPath;
        (void)macIdentityJsonFor(p, rPath);
        photoKeys.push_back(std::move(rPath));
    }

    StoreGuard store;
    assert(sony2fuji_store_open(
               pathToUtf8(storeDir).c_str(),
               SONY2FUJI_STORE_PLATFORM_MACOS,
               &store.ptr) == SONY2FUJI_STATUS_OK);

    // 只有第 500 张照片有编辑，并完成后台指纹补算。
    constexpr int kEditedIndex = 500;
    std::string editedResolved;
    const Json editedId = macIdentityJsonFor(pathFromUtf8(photoKeys[kEditedIndex]), editedResolved);
    const Json editedRec = {
        {"identity", editedId},
        {"updated_at_ms", 5000},
        {"state", {{"filmID", ""}, {"masterRecipeID", nullptr}, {"settings", {{"settingsVersion", 2}, {"exposure", 1.25}}}}},
    };
    assert(sony2fuji_edits_upsert(store.ptr, editedResolved.c_str(), editedRec.dump().c_str()) == SONY2FUJI_STATUS_OK);
    {
        BlobGuard bfBlob;
        assert(sony2fuji_edits_backfill_step(store.ptr, 16, nullptr, nullptr, &bfBlob.blob) == SONY2FUJI_STATUS_OK);
        assert(Json::parse(bfBlob.str()).at("updated") == 1);
    }

    // 清空进程内缓存，模拟刚启动打开这个 1000 张照片的文件夹。
    clearPhotoFingerprintCacheForTesting();
    resetPhotoFingerprintIoCountersForTesting();

    // 首屏索引查询（list_index）：0 字节读照片内容。
    const auto tIdxStart = std::chrono::steady_clock::now();
    BlobGuard listIdxBlob;
    assert(sony2fuji_edits_list_index(store.ptr, &listIdxBlob.blob) == SONY2FUJI_STATUS_OK);
    const auto tIdxUs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - tIdxStart).count();
    assert(photoFingerprintBytesReadForTesting() == 0u);
    assert(Json::parse(listIdxBlob.str()).at("entries").size() == 1u);

    // 第一次扫描全部 1000 张等大小照片。
    const auto tScan1Start = std::chrono::steady_clock::now();
    int foundCount1 = 0;
    for (int i = 0; i < kPhotoCount; ++i) {
        BlobGuard resBlob;
        assert(sony2fuji_edits_resolve(store.ptr, photoKeys[i].c_str(), nullptr, 0, &resBlob.blob) ==
               SONY2FUJI_STATUS_OK);
        const Json r = Json::parse(resBlob.str());
        if (r.at("found").get<bool>()) {
            ++foundCount1;
            assert(i == kEditedIndex);
        }
    }
    const auto tScan1Ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - tScan1Start).count();
    const uint64_t firstScanBytes = photoFingerprintBytesReadForTesting();
    assert(foundCount1 == 1);
    // 已编辑的 1 张命中同位置规则 1 读 0 字节，其余 999 张各读 3*65536 = 196608 字节。
    assert(firstScanBytes == static_cast<uint64_t>(kPhotoCount - 1) * 196608ULL);

    // 第二次扫描全部 1000 张照片：必须一个字节都不读！
    resetPhotoFingerprintIoCountersForTesting();
    const auto tScan2Start = std::chrono::steady_clock::now();
    int foundCount2 = 0;
    for (int i = 0; i < kPhotoCount; ++i) {
        BlobGuard resBlob;
        assert(sony2fuji_edits_resolve(store.ptr, photoKeys[i].c_str(), nullptr, 0, &resBlob.blob) ==
               SONY2FUJI_STATUS_OK);
        if (Json::parse(resBlob.str()).at("found").get<bool>()) {
            ++foundCount2;
        }
    }
    const auto tScan2Ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - tScan2Start).count();
    const uint64_t secondScanBytes = photoFingerprintBytesReadForTesting();
    assert(foundCount2 == 1);
    assert(secondScanBytes == 0u);

    std::cout << "[perf-1000-equal] list_index=" << tIdxUs << " us (0 bytes), "
              << "scan1=" << tScan1Ms << " ms (" << firstScanBytes << " bytes), "
              << "scan2=" << tScan2Ms << " ms (" << secondScanBytes << " bytes)\n";
}

// 给了真程序的路径却找不到文件时直接失败，不悄悄跳过互通检查。
void requireEnvFileIfSet(const char* name) {
    const char* value = std::getenv(name);
    if (!value || !*value) {
        return;
    }
    std::error_code ec;
    const bool isFile = std::filesystem::is_regular_file(pathFromUtf8(value), ec);
    if (!isFile) {
        std::cerr << name << " is set but is not a file: " << value << "\n";
    }
    assert(isFile);
#if defined(_WIN32)
    std::cerr << name << " interop check is not supported on Windows\n";
    assert(false);
#endif
}

// 3. 与 0.20.0 交替读写同一个库（含 SQLite 直接模拟 0.20.0 改写/重置 + 可选真 0.20.0 sony2fuji 二进制互操作）。
void testInteropWithV0200SchemaAndBinary() {
    requireEnvFileIfSet("RAWLAB_BASELINE_020_CLI");
    requireEnvFileIfSet("RAWLAB_NEW_CLI");
    TempDirGuard guard("rawlab-020-interop");
    clearPhotoFingerprintCacheForTesting();

    const auto storeDir = guard.dir / pathFromUtf8("store");
    const auto pOrig = guard.dir / pathFromUtf8("v020_orig.arw");
    const auto pMoved = guard.dir / pathFromUtf8("v020_moved.arw");
    const std::string bytes1 = makeBytes(280000u, 7701u);
    const std::string bytes2 = makeBytes(290000u, 7702u);
    atomicWriteBytes(pOrig, bytes1);

    std::string kOrig;
    const Json idOrig = macIdentityJsonFor(pOrig, kOrig);

    {
        StoreGuard store;
        assert(sony2fuji_store_open(
                   pathToUtf8(storeDir).c_str(),
                   SONY2FUJI_STORE_PLATFORM_MACOS,
                   &store.ptr) == SONY2FUJI_STATUS_OK);
        const Json rec = {
            {"identity", idOrig},
            {"updated_at_ms", 1000},
            {"state", {{"filmID", ""}, {"masterRecipeID", nullptr}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.45}}}}},
        };
        assert(sony2fuji_edits_upsert(store.ptr, kOrig.c_str(), rec.dump().c_str()) == SONY2FUJI_STATUS_OK);
        BlobGuard bf;
        assert(sony2fuji_edits_backfill_step(store.ptr, 16, nullptr, nullptr, &bf.blob) == SONY2FUJI_STATUS_OK);
    }

    // 确认 schema_version 仍为 "2"（0.20.0 不会把数据库当损坏隔离），并模拟 0.20.0 直接改写 edit_records 而不碰 edit_fingerprints。
    const auto dbPath = storeDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
    {
        sqlite3* rawDb = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &rawDb, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        sqlite3_stmt* st = nullptr;
        assert(sqlite3_prepare_v2(rawDb, "SELECT value FROM store_meta WHERE key='schema_version';", -1, &st, nullptr) == SQLITE_OK);
        assert(sqlite3_step(st) == SQLITE_ROW);
        const std::string ver(reinterpret_cast<const char*>(sqlite3_column_text(st, 0)));
        assert(ver == "2");
        sqlite3_finalize(st);

        // 3a. 0.20.0 对同一张照片改参数并 bump notify_seq。
        assert(sqlite3_exec(rawDb,
            "UPDATE edit_records SET canonical_state_json='{\"filmID\":\"\",\"masterRecipeID\":null,\"settings\":{\"exposure\":1.65,\"settingsVersion\":2}}', "
            "updated_at_ms=2000 WHERE rowid=1;"
            "UPDATE store_meta SET value='99' WHERE key='notify_seq';",
            nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(rawDb);
    }

    // 照片搬家后用新版打开：应保留原指纹并接回 0.20.0 改过的最新参数 1.65。
    std::filesystem::rename(pOrig, pMoved);
    std::string kMoved;
    (void)macIdentityJsonFor(pMoved, kMoved);
    {
        StoreGuard store;
        assert(sony2fuji_store_open(
                   pathToUtf8(storeDir).c_str(),
                   SONY2FUJI_STORE_PLATFORM_MACOS,
                   &store.ptr) == SONY2FUJI_STATUS_OK);
        BlobGuard res;
        assert(sony2fuji_edits_resolve(store.ptr, kMoved.c_str(), nullptr, 1, &res.blob) == SONY2FUJI_STATUS_OK);
        const Json r = Json::parse(res.str());
        assert(r.at("resolution") == "copied" && r.at("found").get<bool>());
        assert(std::abs(r.at("record").at("state").at("settings").at("exposure").get<double>() - 1.65) < 1e-6);
    }

    // 3b. 模拟 0.20.0 在 kMoved 执行“全部重置”（只删 edit_records，留下 edit_fingerprints 孤儿行）：新版重开 kMoved 必须是 none，不能从 kOrig 复活！
    {
        sqlite3* rawDb = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &rawDb, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        sqlite3_stmt* delSt = nullptr;
        assert(sqlite3_prepare_v2(rawDb, "DELETE FROM edit_records WHERE photo_key = ?1;", -1, &delSt, nullptr) == SQLITE_OK);
        sqlite3_bind_text(delSt, 1, kMoved.c_str(), static_cast<int>(kMoved.size()), SQLITE_TRANSIENT);
        assert(sqlite3_step(delSt) == SQLITE_DONE);
        sqlite3_finalize(delSt);
        assert(sqlite3_exec(rawDb, "UPDATE store_meta SET value='100' WHERE key='notify_seq';", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(rawDb);
    }
    {
        StoreGuard store;
        assert(sony2fuji_store_open(
                   pathToUtf8(storeDir).c_str(),
                   SONY2FUJI_STORE_PLATFORM_MACOS,
                   &store.ptr) == SONY2FUJI_STATUS_OK);
        BlobGuard res;
        assert(sony2fuji_edits_resolve(store.ptr, kMoved.c_str(), nullptr, 1, &res.blob) == SONY2FUJI_STATUS_OK);
        const Json r = Json::parse(res.str());
        assert(r.at("resolution") == "none" && !r.at("found").get<bool>());
    }

    // 3c. 模拟 0.20.0 在原路径覆盖保存了另一张完全不同的照片 bytes2：新版必须发现 identity_json 大小/时间已变，清空过期旧指纹。
    atomicWriteBytes(pOrig, bytes2);
    const Json idNewBytes2 = macIdentityJsonFor(pOrig, kOrig);
    {
        sqlite3* rawDb = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &rawDb, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        sqlite3_stmt* upSt = nullptr;
        assert(sqlite3_prepare_v2(rawDb,
            "UPDATE edit_records SET identity_json = ?1, canonical_state_json='{\"settings\":{\"exposure\":-0.5}}', updated_at_ms=3000 WHERE photo_key = ?2;",
            -1, &upSt, nullptr) == SQLITE_OK);
        const std::string idStr = idNewBytes2.dump();
        sqlite3_bind_text(upSt, 1, idStr.c_str(), static_cast<int>(idStr.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(upSt, 2, kOrig.c_str(), static_cast<int>(kOrig.size()), SQLITE_TRANSIENT);
        assert(sqlite3_step(upSt) == SQLITE_DONE);
        sqlite3_finalize(upSt);
        assert(sqlite3_exec(rawDb, "UPDATE store_meta SET value='101' WHERE key='notify_seq';", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(rawDb);
    }
    {
        StoreGuard store;
        assert(sony2fuji_store_open(
                   pathToUtf8(storeDir).c_str(),
                   SONY2FUJI_STORE_PLATFORM_MACOS,
                   &store.ptr) == SONY2FUJI_STATUS_OK);
        // kMoved 里仍是 bytes1（刚才已重置），不应误匹配已被 0.20.0 覆盖成 bytes2 的 kOrig。
        const auto pCopyBytes1 = guard.dir / pathFromUtf8("another_bytes1.arw");
        atomicWriteBytes(pCopyBytes1, bytes1);
        std::string kCopy1;
        (void)macIdentityJsonFor(pCopyBytes1, kCopy1);
        BlobGuard res;
        assert(sony2fuji_edits_resolve(store.ptr, kCopy1.c_str(), nullptr, 1, &res.blob) == SONY2FUJI_STATUS_OK);
        const Json r = Json::parse(res.str());
        assert(r.at("resolution") == "none" && !r.at("found").get<bool>());
    }

#if !defined(_WIN32)
    // 3d. 若设置了 RAWLAB_BASELINE_020_CLI（指向真 0.20.0 sony2fuji），用真 0.20.0 二进制读写新库并用新代码打开验证。
    if (const char* oldCliEnv = std::getenv("RAWLAB_BASELINE_020_CLI"); oldCliEnv && *oldCliEnv) {
        const auto cli020 = pathFromUtf8(oldCliEnv);
        {
            const auto realStoreDir = guard.dir / pathFromUtf8("real-020-store");
            const auto realPhoto1 = guard.dir / pathFromUtf8("real020_1.arw");
            const auto realPhoto2 = guard.dir / pathFromUtf8("real020_2.arw");
            const auto realPhoto2Moved = guard.dir / pathFromUtf8("real020_2_moved.arw");
            atomicWriteBytes(realPhoto1, makeBytes(270000u, 8801u));
            atomicWriteBytes(realPhoto2, makeBytes(275000u, 8802u));
            std::string rk1, rk2;
            const Json rid1 = macIdentityJsonFor(realPhoto1, rk1);
            (void)macIdentityJsonFor(realPhoto2, rk2);

            // 先用新版建库（含 edit_fingerprints 和 displaced_edits 两张新表）。
            {
                StoreGuard st;
                assert(sony2fuji_store_open(pathToUtf8(realStoreDir).c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &st.ptr) ==
                       SONY2FUJI_STATUS_OK);
                const Json rec1 = {
                    {"identity", rid1},
                    {"updated_at_ms", 1000},
                    {"state", {{"filmID", ""}, {"masterRecipeID", nullptr}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.30}}}}},
                };
                assert(sony2fuji_edits_upsert(st.ptr, rk1.c_str(), rec1.dump().c_str()) == SONY2FUJI_STATUS_OK);
                BlobGuard bf;
                assert(sony2fuji_edits_backfill_step(st.ptr, 16, nullptr, nullptr, &bf.blob) == SONY2FUJI_STATUS_OK);
            }

            // 用真的 0.20.0 sony2fuji 对同一个库跑 --sync-photo-edit 和 --snapshots-create！
            const auto reqSync1 = guard.dir / pathFromUtf8("req_020_sync1.json");
            atomicWriteBytes(reqSync1, Json{
                {"data_dir", pathToUtf8(realStoreDir)},
                {"photo_path", rk1},
                {"is_raster", false},
                {"auto_snapshot", false},
                {"adjustments", {{"exposure", 1.15}}},
            }.dump());
            const auto reqSync2 = guard.dir / pathFromUtf8("req_020_sync2.json");
            atomicWriteBytes(reqSync2, Json{
                {"data_dir", pathToUtf8(realStoreDir)},
                {"photo_path", rk2},
                {"is_raster", false},
                {"auto_snapshot", false},
                {"adjustments", {{"exposure", -0.45}}},
            }.dump());
            const auto reqSnap2 = guard.dir / pathFromUtf8("req_020_snap2.json");
            atomicWriteBytes(reqSnap2, Json{
                {"data_dir", pathToUtf8(realStoreDir)},
                {"platform", "macos"},
                {"photo_key", rk2},
                {"rendition", "sdr"},
                {"name", "FromReal020"},
                {"schema_version", 25},
                {"payload", {{"settings", {{"schemaVersion", 25}, {"exposure", -0.45}}}}},
            }.dump());

            auto runOldCli = [&](const char* flag, const std::filesystem::path& reqFile) {
                const std::string cmd = "\"" + pathToUtf8(cli020) + "\" " + flag +
                                        " --request \"" + pathToUtf8(reqFile) + "\" --json > /dev/null";
                const int rc = std::system(cmd.c_str());
                assert(rc == 0);
            };
            runOldCli("--sync-photo-edit", reqSync1);
            runOldCli("--sync-photo-edit", reqSync2);
            runOldCli("--snapshots-create", reqSnap2);

            // 检查 Edits/ 目录下绝没有产生任何 .corrupt-* 隔离文件！
            for (const auto& dirEntry : std::filesystem::directory_iterator(realStoreDir / pathFromUtf8("Edits"))) {
                const std::string fname = pathToUtf8(dirEntry.path().filename());
                assert(fname.find(".corrupt-") == std::string::npos);
            }

            // 再用新代码打开同一个库：补算 photo2 指纹，把 photo2 搬家后验证编辑(-0.45)与快照(FromReal020)全部接回，photo1 也是 1.15！
            {
                StoreGuard st;
                assert(sony2fuji_store_open(pathToUtf8(realStoreDir).c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &st.ptr) ==
                       SONY2FUJI_STATUS_OK);
                BlobGuard bf;
                assert(sony2fuji_edits_backfill_step(st.ptr, 16, nullptr, nullptr, &bf.blob) == SONY2FUJI_STATUS_OK);

                BlobGuard res1;
                assert(sony2fuji_edits_resolve(st.ptr, rk1.c_str(), nullptr, 1, &res1.blob) == SONY2FUJI_STATUS_OK);
                assert(std::abs(Json::parse(res1.str()).at("record").at("state").at("settings").at("exposure").get<double>() - 1.15) < 1e-6);

                std::filesystem::rename(realPhoto2, realPhoto2Moved);
                std::string rk2Moved;
                (void)macIdentityJsonFor(realPhoto2Moved, rk2Moved);
                BlobGuard res2;
                assert(sony2fuji_edits_resolve(st.ptr, rk2Moved.c_str(), nullptr, 1, &res2.blob) == SONY2FUJI_STATUS_OK);
                const Json r2 = Json::parse(res2.str());
                assert(r2.at("resolution") == "copied" && r2.at("copied_snapshot_count") == 1);
                assert(std::abs(r2.at("record").at("state").at("settings").at("exposure").get<double>() - (-0.45)) < 1e-6);

                BlobGuard snaps2;
                assert(sony2fuji_edits_snapshots_list(st.ptr, rk2Moved.c_str(), "sdr", &snaps2.blob) == SONY2FUJI_STATUS_OK);
                const Json sList = Json::parse(snaps2.str()).at("snapshots");
                assert(sList.size() == 1u && sList[0].at("name") == "FromReal020");
            }

            // 再把照片搬到第三个位置，直接通过新版 sony2fuji --snapshots-list CLI 命令访问，验证 CLI 自动接回快照！
            if (const char* newCliEnv = std::getenv("RAWLAB_NEW_CLI"); newCliEnv && *newCliEnv) {
                const auto cliNew = pathFromUtf8(newCliEnv);
                {
                    const auto realPhoto2MovedAgain = guard.dir / pathFromUtf8("real020_2_cli_moved.arw");
                    std::filesystem::rename(realPhoto2Moved, realPhoto2MovedAgain);
                    std::string rk2Cli;
                    (void)macIdentityJsonFor(realPhoto2MovedAgain, rk2Cli);
                    const auto reqCliList = guard.dir / pathFromUtf8("req_new_cli_snap_list.json");
                    const auto outCliList = guard.dir / pathFromUtf8("out_new_cli_snap_list.json");
                    atomicWriteBytes(reqCliList, Json{
                        {"data_dir", pathToUtf8(realStoreDir)},
                        {"platform", "macos"},
                        {"photo_key", rk2Cli},
                        {"rendition", "sdr"},
                    }.dump());
                    const std::string cmd = "\"" + pathToUtf8(cliNew) + "\" --snapshots-list --request \"" +
                                            pathToUtf8(reqCliList) + "\" --json > \"" + pathToUtf8(outCliList) + "\"";
                    assert(std::system(cmd.c_str()) == 0);
                    const Json cliEnvOut = Json::parse(sony2fuji::platform::readFileBytes(outCliList));
                    const Json cliSnaps = cliEnvOut.at("result").at("snapshots");
                    assert(cliSnaps.size() == 1u && cliSnaps[0].at("name") == "FromReal020");
                }
            }
            std::cout << "[interop-0.20.0] real v0.20.0 sony2fuji round-trip verified\n";
        }
    }
#endif
}


// 4. 3000 张同样大小的已编辑照片（每条带 30 KB 蒙版数据）：打开一张新照片只取判断要用的列，
//    不为落选的候选读编辑正文；数 SQLite 取出的文本字节，不断言毫秒。
void testManySameSizeEditedCandidatesSkipBodies() {
    TempDirGuard guard("rawlab-3000-same-size");
    clearPhotoFingerprintCacheForTesting();
    constexpr int kEdited = 3000;
    constexpr int kFreshOpens = 10;
    constexpr size_t kPhotoBytes = 300000u;
    constexpr size_t kMaskBytes = 30000u;
    const auto storeDir = guard.dir / pathFromUtf8("store");
    const auto folder = guard.dir / pathFromUtf8("Shoot");
    std::filesystem::create_directories(folder);
    {
        StoreGuard created;
        assert(sony2fuji_store_open(pathToUtf8(storeDir).c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &created.ptr) ==
               SONY2FUJI_STATUS_OK);
    }

    // 成批直接写库（照片文件不必存在）：两张表里的身份一致、已登记，每条编辑带 30 KB 蒙版，指纹各不相同。
    {
        sqlite3* db = nullptr;
        const auto dbPath = storeDir / pathFromUtf8("Edits") / pathFromUtf8("edits.db");
        assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        assert(sqlite3_exec(db, "BEGIN;", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_stmt* insRec = nullptr;
        sqlite3_stmt* insFp = nullptr;
        assert(sqlite3_prepare_v2(db,
            "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, canonical_state_json, "
            "unknown_slices_json, updated_at_ms) VALUES(?1, ?1, 'macos', ?2, ?3, '{}', ?4);",
            -1, &insRec, nullptr) == SQLITE_OK);
        assert(sqlite3_prepare_v2(db,
            "INSERT INTO edit_fingerprints(photo_key, lookup_key, file_name, file_size, mtime_ns, "
            "content_fingerprint, identity_json, updated_at_ms) VALUES(?1, ?1, ?2, ?3, ?4, ?5, ?6, ?7);",
            -1, &insFp, nullptr) == SQLITE_OK);
        const std::string mask(kMaskBytes, 'M');
        for (int i = 0; i < kEdited; ++i) {
            char name[32];
            std::snprintf(name, sizeof(name), "DSC_%05d.ARW", i);
            char fp[40];
            std::snprintf(fp, sizeof(fp), "%016llx%016llx", 0x5eedULL, static_cast<unsigned long long>(i));
            const std::string pk = pathToUtf8(folder / pathFromUtf8(name));
            const int64_t modifiedSec = 700000000LL + i;
            const std::string idJson = Json{
                {"fileNumber", 100000 + i}, {"modified", static_cast<double>(modifiedSec)},
                {"path", pk}, {"size", kPhotoBytes}}.dump();
            const std::string stateJson = Json{
                {"filmID", ""}, {"masterRecipeID", nullptr},
                {"settings", {{"settingsVersion", 2}, {"exposure", 0.1}}},
                {"localMasks", {{{"kind", "brush"}, {"data", mask}}}}}.dump();
            sqlite3_bind_text(insRec, 1, pk.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(insRec, 2, idJson.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(insRec, 3, stateJson.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(insRec, 4, 1000 + i);
            assert(sqlite3_step(insRec) == SQLITE_DONE);
            sqlite3_reset(insRec);
            sqlite3_bind_text(insFp, 1, pk.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(insFp, 2, name, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(insFp, 3, static_cast<sqlite3_int64>(kPhotoBytes));
            sqlite3_bind_int64(insFp, 4, (modifiedSec + 978307200LL) * 1000000000LL);
            sqlite3_bind_text(insFp, 5, fp, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(insFp, 6, idJson.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(insFp, 7, 1000 + i);
            assert(sqlite3_step(insFp) == SQLITE_DONE);
            sqlite3_reset(insFp);
        }
        sqlite3_finalize(insRec);
        sqlite3_finalize(insFp);
        assert(sqlite3_exec(db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);
    }

    std::vector<std::string> freshKeys;
    for (int j = 0; j <= kFreshOpens; ++j) {
        char name[32];
        std::snprintf(name, sizeof(name), "NEW_%02d.ARW", j);
        const auto p = folder / pathFromUtf8(name);
        atomicWriteBytes(p, makeBytes(kPhotoBytes, 4000u + static_cast<uint32_t>(j)));
        std::string key;
        (void)macIdentityJsonFor(p, key);
        freshKeys.push_back(std::move(key));
    }

    StoreGuard store;
    assert(sony2fuji_store_open(pathToUtf8(storeDir).c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &store.ptr) ==
           SONY2FUJI_STATUS_OK);
    auto openFresh = [&](const std::string& key) {
        BlobGuard res;
        assert(sony2fuji_edits_resolve(store.ptr, key.c_str(), nullptr, 1, &res.blob) == SONY2FUJI_STATUS_OK);
        const Json r = Json::parse(res.str());
        assert(r.at("resolution") == "none" && !r.at("found").get<bool>());
    };
    openFresh(freshKeys[0]);  // 第一次打开会核对登记编号，之后再计数

    sony2fuji::store::resetSqliteTextBytesReadForTesting();
    const auto t0 = std::chrono::steady_clock::now();
    for (int j = 1; j <= kFreshOpens; ++j) {
        openFresh(freshKeys[j]);
    }
    const auto totalUs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - t0).count();
    const uint64_t textBytesPerOpen = sony2fuji::store::sqliteTextBytesReadForTesting() / kFreshOpens;
    std::cout << "[perf-3000-same-size] open=" << (totalUs / kFreshOpens) << " us/photo, sqlite text "
              << textBytesPerOpen << " bytes/photo\n";
    // 每打开一张取出的文本比一条蒙版正文还少：没有为任何落选的候选读正文。
    assert(textBytesPerOpen < kMaskBytes);
}

}  // namespace

int main() {
    testCAbiContractsWindowsModeAndOddCjkPaths();
    testThousandEqualSizePhotosFirstAndSecondScan();
    testInteropWithV0200SchemaAndBinary();
    testManySameSizeEditedCandidatesSkipBodies();
    std::cout << "photo_identity_c_api_and_perf_tests passed\n";
    return 0;
}
