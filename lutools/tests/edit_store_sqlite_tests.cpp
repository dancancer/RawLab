#include "domain/store/edit_store_sqlite.h"
#include "nlohmann/json.hpp"
#include "platform/file_lock.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/gui_store.h"
#include "sqlite3.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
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
        dir = base / (prefix + "-" + std::to_string(now));
        std::filesystem::create_directories(dir);
    }
    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void writeRaw(const std::filesystem::path& p, const std::string& bytes) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    assert(out.good());
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    assert(out.good());
}

std::string readRaw(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    assert(in.good());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string base64UrlNoPad(const std::string& bytes) {
    static constexpr char kAlpha[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    size_t i = 0;
    while (i < bytes.size()) {
        const uint32_t b0 = static_cast<unsigned char>(bytes[i++]);
        const bool has1 = i < bytes.size();
        const uint32_t b1 = has1 ? static_cast<unsigned char>(bytes[i++]) : 0u;
        const bool has2 = i < bytes.size();
        const uint32_t b2 = has2 ? static_cast<unsigned char>(bytes[i++]) : 0u;
        const uint32_t t = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kAlpha[(t >> 18) & 0x3Fu]);
        out.push_back(kAlpha[(t >> 12) & 0x3Fu]);
        if (has1) out.push_back(kAlpha[(t >> 6) & 0x3Fu]);
        if (has2) out.push_back(kAlpha[t & 0x3Fu]);
    }
    return out;
}

void testPortableUtf8NfcParity() {
    const std::string nfdCafe = "Cafe\xCC\x81";
    const std::string nfcCafe = "Caf\xC3\xA9";
    assert(normalizeUtf8NfcPortable(nfdCafe) == nfcCafe);
    assert(normalizeUtf8NfcPortable(nfdCafe) == normalizePresetNameUtf8(nfdCafe));

    const std::string reordered = normalizeUtf8NfcPortable("e\xCC\x81\xCC\xA3");
    assert(reordered == normalizePresetNameUtf8("e\xCC\xA3\xCC\x81"));

    const std::string jamo = "\xE1\x84\x80\xE1\x85\xA1\xE1\x86\xA8";
    const std::string hangul = "\xEA\xB0\x81";
    assert(normalizeUtf8NfcPortable(jamo) == hangul);
    assert(normalizeUtf8NfcPortable(jamo) == normalizePresetNameUtf8(jamo));
}

void testMacLegacyMigrationAndX1Isolation() {
    TempDirGuard guard("rawlab-sqlite-mac-mig");
    const auto dataDir = guard.dir / "data";
    const std::string macRaw = R"({
        "version": 1,
        "customTier1Root": {"keep": true},
        "records": {
            "/Photos/LegacyV1.ARW": {
                "identity": {"path": "/Photos/LegacyV1.ARW", "size": 100, "modified": 700000000.5, "fileNumber": 42},
                "customRecordTag": "keep-rec",
                "state": {
                    "filmID": "",
                    "masterRecipeID": "recipe-abc",
                    "settings": {
                        "processing": {"family": "rawlab", "quality": "standard", "version": 2},
                        "exposureMode": "匹配内嵌预览",
                        "whiteBalanceMode": "自定义",
                        "exposure": -0.0,
                        "contrast": 25.0,
                        "highlights": -30.0,
                        "shadows": 40.0,
                        "toneCurve": 15.0,
                        "saturation": 10.0,
                        "sharpening": 50.0,
                        "temperature": 5400.0,
                        "tint": -8.0,
                        "hdr": {"mode": "hdr", "peakLimit": 3.5},
                        "hdrCameraAI": true,
                        "proRAWDecodeVersion": 2,
                        "aiDenoiseEnabled": true,
                        "aiDenoiseBlend": 75.0,
                        "asShotWhiteBalance": {"temperature": 5200.0, "tint": 2.0},
                        "futureExtension": {"nested": [1, 2, 3]}
                    }
                }
            },
            "/Photos/CanonV2.ARW": {
                "identity": {"path": "/Photos/CanonV2.ARW", "size": 200, "modified": 700000100.0, "fileNumber": 43},
                "state": {
                    "filmID": "builtin:classic_chrome",
                    "settings": {
                        "settingsVersion": 2,
                        "processing": {"family": "rawlab", "quality": "standard", "version": 3},
                        "exposureMode": "传感器基准",
                        "whiteBalanceMode": "拍摄时设置",
                        "contrast": 1.15,
                        "highlights": -0.25,
                        "shadows": 0.35,
                        "toneCurve": 0.1,
                        "saturation": 1.05,
                        "sharpening": 0.4,
                        "lutID": "builtin:classic_chrome",
                        "lutStrength": 0.85,
                        "denoise": {"enabled": false},
                        "displayChromaDenoise": 1
                    }
                }
            },
            "/Photos/FutureUnusable.ARW": {
                "identity": {"path": "/Photos/FutureUnusable.ARW", "size": 300, "modified": 700000200.0, "fileNumber": 44},
                "state": {
                    "filmID": "builtin:velvia",
                    "settings": {
                        "processing": {"family": "rawlab", "quality": "standard", "version": 99},
                        "futureOnly": "preserve-verbatim"
                    }
                }
            }
        },
        "processingMigrations": {
            "/Photos/LegacyV1.ARW": {
                "identity": {"path": "/Photos/LegacyV1.ARW", "size": 100, "modified": 700000000.5, "fileNumber": 42},
                "receipt": {"policyVersion": 1, "targetVersion": 3, "status": "migrated"}
            }
        }
    })";
    writeRaw(dataDir / "Edits" / "edits.json", macRaw);

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    const auto sum = store->migrateLegacy();
    assert(sum.editsMigrated);
    assert(sum.editsSourceKind == "macos_json");
    assert(sum.migratedEditCount == 3);
    assert(sum.migratedMigrationCount == 1);
    assert(std::filesystem::exists(dataDir / "Edits" / "edits.json.bak"));
    assert(readRaw(dataDir / "Edits" / "edits.json.bak") == macRaw);
    assert(std::filesystem::exists(dataDir / "Edits" / "edits.json.migrated"));
    assert(readRaw(dataDir / "Edits" / "edits.json.migrated") == macRaw);

    auto store2 = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    const auto sum2 = store2->migrateLegacy();
    assert(!sum2.editsMigrated);

    EditRecordEntry e1;
    assert(store2->getEdit("/Photos/LegacyV1.ARW", false, e1));
    assert(!e1.isUnusable);
    const Json s1 = Json::parse(e1.canonicalStateJson);
    const Json st1 = s1.at("settings");
    assert(st1.at("settingsVersion") == 2);
    assert(st1.at("exposureMode") == "preview");
    assert(st1.at("whiteBalanceMode") == "custom");
    assert(!std::signbit(st1.at("exposure").get<double>()));
    assert(std::abs(st1.at("contrast").get<double>() - 1.25) < 1e-9);
    assert(std::abs(st1.at("highlights").get<double>() - 0.30) < 1e-9);
    assert(std::abs(st1.at("shadows").get<double>() - 0.40) < 1e-9);
    assert(std::abs(st1.at("toneCurve").get<double>() - 0.15) < 1e-9);
    assert(std::abs(st1.at("saturation").get<double>() - 1.10) < 1e-9);
    assert(std::abs(st1.at("sharpening").get<double>() - 0.50) < 1e-9);
    assert(st1.at("masterRecipeSettingsVersion") == 2);
    assert(st1.at("hdr").at("peakLimit") == 3.5);
    assert(st1.at("hdrCameraAI") == true);
    assert(st1.at("proRAWDecodeVersion") == 2);
    assert(st1.at("aiDenoiseEnabled") == true);
    assert(st1.at("aiDenoiseBlend") == 75.0);
    assert(st1.at("asShotWhiteBalance").at("temperature") == 5200.0);
    assert(st1.at("futureExtension").at("nested").size() == 3);
    const Json unk1 = Json::parse(e1.unknownSlicesJson);
    assert(unk1.at("wrapper_customRecordTag") == "keep-rec");

    EditRecordEntry e2;
    assert(store2->getEdit("/Photos/CanonV2.ARW", false, e2));
    const Json st2 = Json::parse(e2.canonicalStateJson).at("settings");
    assert(st2.at("exposureMode") == "sensor");
    assert(st2.at("whiteBalanceMode") == "camera");
    assert(st2.at("lutID") == "builtin:classic_chrome");
    assert(std::abs(st2.at("strength").get<double>() - 0.85) < 1e-9);

    EditRecordEntry eFuture;
    assert(store2->getEdit("/Photos/FutureUnusable.ARW", false, eFuture));
    assert(eFuture.isUnusable);
    assert(eFuture.rawUnusableBlob.find("preserve-verbatim") != std::string::npos);

    std::string mig1;
    assert(store2->getProcessingMigration("/Photos/LegacyV1.ARW", mig1));
    assert(Json::parse(mig1).at("receipt").at("status") == "migrated");

    const Json snap = Json::parse(store2->exportEditsSnapshotJson());
    assert(snap.at("root_unknown").at("customTier1Root").at("keep") == true);
}

void testProcessingV4RawDetailRecords() {
    TempDirGuard guard("rawlab-sqlite-v4-detail");
    const auto dataDir = guard.dir / "data";
    auto record = [](const std::string& path, const std::string& settings) {
        return "\"" + path + "\": {\"identity\": {\"path\": \"" + path +
            "\", \"size\": 1, \"modified\": 1.0, \"fileNumber\": 1}, \"state\": {\"filmID\": \"\", \"settings\": " +
            settings + "}}";
    };
    const std::string proc = R"({"family": "rawlab", "quality": "standard", "version": )";
    const std::string macRaw = "{\"version\": 1, \"records\": {" +
        record("/P/V4Off.ARW", "{\"settingsVersion\": 2, \"processing\": " + proc + "4}, \"rawDetail\": false}") + "," +
        record("/P/V4.ARW", "{\"settingsVersion\": 2, \"processing\": " + proc + "4}}") + "," +
        record("/P/V3Off.ARW", "{\"settingsVersion\": 2, \"processing\": " + proc + "3}, \"rawDetail\": false}") + "," +
        record("/P/V4Str.ARW", "{\"settingsVersion\": 2, \"processing\": " + proc + "4}, \"rawDetail\": \"off\"}") + "," +
        record("/P/NoProcOff.ARW", "{\"settingsVersion\": 2, \"rawDetail\": false}") + "," +
        record("/P/V5Off.ARW", "{\"settingsVersion\": 2, \"processing\": " + proc + "5}, \"rawDetail\": false}") + "," +
        record("/P/V6.ARW", "{\"settingsVersion\": 2, \"processing\": " + proc + "6}}") + "," +
        record("/P/V5Overflow.ARW", "{\"settingsVersion\": 2, \"processing\": " + proc + "4294967301}}") +
        "}}";
    writeRaw(dataDir / "Edits" / "edits.json", macRaw);
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    const auto sum = store->migrateLegacy();
    assert(sum.editsMigrated && sum.migratedEditCount == 8);

    EditRecordEntry e;
    assert(store->getEdit("/P/V4Off.ARW", false, e) && !e.isUnusable);
    const Json off = Json::parse(e.canonicalStateJson).at("settings");
    assert(off.at("processing").at("version") == 4);
    assert(off.at("rawDetail") == false);
    const Json offUnknown = Json::parse(e.unknownSlicesJson);
    assert(!offUnknown.contains("settings") || !offUnknown.at("settings").contains("rawDetail"));

    assert(store->getEdit("/P/V5Off.ARW", false, e) && !e.isUnusable);
    const Json v5Off = Json::parse(e.canonicalStateJson).at("settings");
    assert(v5Off.at("processing").at("version") == 5 && v5Off.at("rawDetail") == false);

    assert(store->getEdit("/P/V4.ARW", false, e) && !e.isUnusable);
    const Json on = Json::parse(e.canonicalStateJson).at("settings");
    assert(on.at("processing").at("version") == 4 && !on.contains("rawDetail"));

    for (const char* repaired : {"/P/V3Off.ARW", "/P/NoProcOff.ARW"}) {
        EditRecordEntry r;
        assert(store->getEdit(repaired, false, r) && !r.isUnusable);
        assert(!Json::parse(r.canonicalStateJson).at("settings").contains("rawDetail"));
        const Json slices = Json::parse(r.unknownSlicesJson);
        assert(slices.at("raw_bridge_slice").get<std::string>().find("\"rawDetail\": false") != std::string::npos);
    }
    for (const char* unusable : {"/P/V4Str.ARW", "/P/V6.ARW", "/P/V5Overflow.ARW"}) {
        EditRecordEntry u;
        assert(store->getEdit(unusable, false, u));
        assert(u.isUnusable);
    }
}

void testWindowsProcessingV4RawDetailRecords() {
    TempDirGuard guard("rawlab-sqlite-win-v4-detail");
    const auto dataDir = guard.dir / "data";
    auto record = [](const std::string& path, const std::string& settings) {
        return "\"" + path + "\": {\"Identity\": {\"Path\": \"" + path +
            "\", \"Size\": 1, \"LastWriteUtcTicks\": 100}, \"Look\": null, \"Settings\": " +
            settings + "}";
    };
    const std::string proc = R"({"family": "rawlab", "quality": "standard", "version": )";
    const std::string baseVals = R"("SettingsVersion": 2, "Values": [1,0,6500,0,1,0,0,0,1,0], )";
    const std::string winRaw = "{\"Version\": 1, \"Records\": {" +
        record("C:/P/V4Off.ARW", "{" + baseVals + "\"Processing\": " + proc + "4}, \"RawDetail\": false}") + "," +
        record("C:/P/V4On.ARW", "{" + baseVals + "\"Processing\": " + proc + "4}, \"RawDetail\": true}") + "," +
        record("C:/P/V3Off.ARW", "{" + baseVals + "\"Processing\": " + proc + "3}, \"RawDetail\": false}") + "," +
        record("C:/P/NoProcOff.ARW", "{" + baseVals + "\"RawDetail\": false}") + "," +
        record("C:/P/V4Str.ARW", "{" + baseVals + "\"Processing\": " + proc + "4}, \"RawDetail\": \"off\"}") + "," +
        record("C:/P/V5Off.ARW", "{" + baseVals + "\"Processing\": " + proc + "5}, \"RawDetail\": false}") + "," +
        record("C:/P/V6.ARW", "{" + baseVals + "\"Processing\": " + proc + "6}}") + "," +
        record("C:/P/V5Overflow.ARW", "{" + baseVals + "\"Processing\": " + proc + "4294967301}}") +
        "}}";
    writeRaw(dataDir / "Edits" / "edits.json", winRaw);
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::Windows);
    const auto sum = store->migrateLegacy();
    assert(sum.editsMigrated && sum.migratedEditCount == 8);

    EditRecordEntry e;
    assert(store->getEdit("C:/P/V4Off.ARW", true, e) && !e.isUnusable);
    const Json off = Json::parse(e.canonicalStateJson).at("settings");
    assert(off.at("processing").at("version") == 4);
    assert(off.at("rawDetail") == false);
    const Json offUnknown = Json::parse(e.unknownSlicesJson);
    assert(!offUnknown.contains("settings") || !offUnknown.at("settings").contains("RawDetail"));

    assert(store->getEdit("C:/P/V5Off.ARW", true, e) && !e.isUnusable);
    const Json v5Off = Json::parse(e.canonicalStateJson).at("settings");
    assert(v5Off.at("processing").at("version") == 5 && v5Off.at("rawDetail") == false);

    assert(store->getEdit("C:/P/V4On.ARW", true, e) && !e.isUnusable);
    const Json on = Json::parse(e.canonicalStateJson).at("settings");
    assert(on.at("processing").at("version") == 4 && !on.contains("rawDetail"));

    for (const char* repaired : {"C:/P/V3Off.ARW", "C:/P/NoProcOff.ARW"}) {
        EditRecordEntry r;
        assert(store->getEdit(repaired, true, r) && !r.isUnusable);
        assert(!Json::parse(r.canonicalStateJson).at("settings").contains("rawDetail"));
    }
    for (const char* unusable : {"C:/P/V4Str.ARW", "C:/P/V6.ARW", "C:/P/V5Overflow.ARW"}) {
        EditRecordEntry u;
        assert(store->getEdit(unusable, true, u));
        assert(u.isUnusable);
    }

    const std::string v4ReEnabled = "{\"Identity\": {\"Path\": \"C:/P/V4Off.ARW\", \"Size\": 1, \"LastWriteUtcTicks\": 100}, \"Look\": null, \"Settings\": {" +
        baseVals + "\"Processing\": " + proc + "4}}}";
    store->upsertEdit("C:/P/V4Off.ARW", v4ReEnabled);
    EditRecordEntry eRe;
    assert(store->getEdit("C:/P/V4Off.ARW", true, eRe) && !eRe.isUnusable);
    const Json reSt = Json::parse(eRe.canonicalStateJson).at("settings");
    assert(reSt.at("processing").at("version") == 4 && !reSt.contains("rawDetail"));
    const Json reUnk = Json::parse(eRe.unknownSlicesJson);
    assert(!reUnk.contains("settings") || !reUnk.at("settings").contains("RawDetail"));
}

void testIosLegacyMigrationWithTombstones() {
    TempDirGuard guard("rawlab-sqlite-ios-mig");
    const auto dataDir = guard.dir / "data";
    const std::string iosRaw = R"({
        "records": {
            "photo-content:5:res-1:aaaa": {
                "filmID": "builtin:astia",
                "updatedAt": 750000000.0,
                "settings": {
                    "exposureMode": 1,
                    "whiteBalanceMode": "camera",
                    "lutID": "builtin:astia",
                    "lutStrength": 0.9,
                    "contrast": 1.1,
                    "highlights": -0.2,
                    "shadows": 0.15,
                    "toneCurve": 0.05,
                    "saturation": 1.05,
                    "sharpening": 0.25,
                    "denoise": {"enabled": false},
                    "displayChromaDenoise": 2
                }
            },
            "content:bbbb": {
                "updatedAt": 750000010.0,
                "settings": {
                    "settingsVersion": 2,
                    "exposureMode": "scene",
                    "whiteBalanceMode": "custom",
                    "contrast": 1.2,
                    "hdr": {"mode": "hdr"},
                    "hdrCameraAI": false
                }
            }
        },
        "deleted": ["photo:deleted-explicit"],
        "revisions": {
            "photo-content:5:res-1:aaaa": "rev-1",
            "photo:deleted-via-revision": "rev-99"
        },
        "processingMigrations": {
            "photo-content:5:res-1:aaaa": {"identity": {"key": "photo-content:5:res-1:aaaa"}, "receipt": {"status": "kept"}}
        }
    })";
    writeRaw(dataDir / "Edits" / "edits.json", iosRaw);

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::IOS);
    const auto sum = store->migrateLegacy();
    assert(sum.editsMigrated);
    assert(sum.editsSourceKind == "ios_json");
    assert(sum.migratedEditCount == 2);
    assert(sum.migratedTombstoneCount == 2);

    EditRecordEntry e1;
    assert(store->getEdit("photo-content:5:res-1:aaaa", false, e1));
    const Json s1 = Json::parse(e1.canonicalStateJson);
    assert(s1.at("settings").at("exposureMode") == "preview");
    assert(std::abs(s1.at("settings").at("strength").get<double>() - 0.9) < 1e-9);
    assert(e1.updatedAtMs > 1700000000000LL);

    EditRecordEntry t1, t2;
    assert(!store->getEdit("photo:deleted-explicit", false, t1));
    assert(store->getEdit("photo:deleted-explicit", true, t1));
    assert(t1.deletedTombstone);
    assert(store->getEdit("photo:deleted-via-revision", true, t2));
    assert(t2.deletedTombstone);
}

void testWindowsLegacyMigration() {
    TempDirGuard guard("rawlab-sqlite-win-mig");
    const auto dataDir = guard.dir / "data";
    const std::string winRaw = R"({
        "Version": 1,
        "CustomWinRoot": "keep-win-root",
        "Records": {
            "C:\\Photos\\WinV1.ARW": {
                "Identity": {"Path": "C:\\Photos\\WinV1.ARW", "Length": 4096, "Modified": 638500000000000000, "Created": 638400000000000000, "FileID": "1-2-3"},
                "Look": "builtin:provia",
                "Settings": {
                    "SettingsVersion": 1,
                    "Values": [80, 0.5, 5800, 4, 20, -30, 40, 10, 15, 50],
                    "ExposureMode": 2,
                    "CameraWhiteBalance": false,
                    "Processing": {"family": "rawlab", "version": 2, "quality": "standard"},
                    "hdrCameraAI": true,
                    "ProRAWDecodeVersion": 2,
                    "CustomWinSetting": "keep-win-setting"
                }
            }
        },
        "MigrationReceipts": {
            "C:\\Photos\\WinV1.ARW": {
                "Status": "migrated"
            }
        }
    })";
    writeRaw(dataDir / "Edits" / "edits.json", winRaw);

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::Windows);
    const auto sum = store->migrateLegacy();
    assert(sum.editsMigrated);
    assert(sum.editsSourceKind == "windows_json");

    EditRecordEntry e;
    assert(store->getEdit("c:\\photos\\winv1.arw", false, e));
    assert(e.photoKey == "C:\\Photos\\WinV1.ARW");
    const Json s = Json::parse(e.canonicalStateJson);
    assert(s.at("filmID") == "builtin:provia");
    const Json st = s.at("settings");
    assert(std::abs(st.at("strength").get<double>() - 0.80) < 1e-9);
    assert(std::abs(st.at("contrast").get<double>() - 1.20) < 1e-9);
    assert(std::abs(st.at("highlights").get<double>() - 0.30) < 1e-9);
    assert(std::abs(st.at("shadows").get<double>() - 0.40) < 1e-9);
    assert(std::abs(st.at("toneCurve").get<double>() - 0.10) < 1e-9);
    assert(std::abs(st.at("saturation").get<double>() - 1.15) < 1e-9);
    assert(std::abs(st.at("sharpening").get<double>() - 0.50) < 1e-9);
    assert(st.at("exposureMode") == "sensor");
    assert(st.at("whiteBalanceMode") == "custom");
    assert(st.at("hdrCameraAI") == true);
    assert(st.at("proRAWDecodeVersion") == 2);
    assert(Json::parse(e.unknownSlicesJson).at("settings").at("CustomWinSetting") == "keep-win-setting");

    std::string mig;
    assert(store->getProcessingMigration("c:\\photos\\winv1.arw", mig));
    const Json mj = Json::parse(mig);
    assert(mj.at("policyVersion") == 1);
    assert(mj.at("targetVersion") == 3);
}

void testAndroidLegacyPropertiesMigration() {
    TempDirGuard guard("rawlab-sqlite-android-mig");
    const auto dataDir = guard.dir / "data";

    const std::string idCsv11 = "content://media/external/11";
    const std::string idCsv15 = "content://media/external/15";
    const std::string idCsv24 = "content://media/external/24";
    const std::string idCsv49 = "content://media/external/49";
    const std::string idV2 = "content://media/external/v2";
    const std::string idV3 = "content://media/external/v3";
    const std::string idBad = "content://media/external/corrupt";

    const std::string enc11 = base64UrlNoPad(idCsv11);
    const std::string enc15 = base64UrlNoPad(idCsv15);
    const std::string enc24 = base64UrlNoPad(idCsv24);
    const std::string enc49 = base64UrlNoPad(idCsv49);
    const std::string encV2 = base64UrlNoPad(idV2);
    const std::string encV3 = base64UrlNoPad(idV3);
    const std::string encBad = base64UrlNoPad(idBad);

    const std::string filmB64 = base64UrlNoPad("builtin:classic_neg");
    const std::string profB64 = base64UrlNoPad("Sony FE 35mm F1.4 GM");

    const std::string v2Json =
        R"(v2:{"format":"photo_edit","version":2,"settings":{"film":"builtin:astia","strength":1.0,"exposure":0.25,"exposureMode":1,"highlights":-0.2,"shadows":0.1,"contrast":0.25,"toneCurve":0.05,"saturation":0.1,"sharpening":0.3,"customWb":true,"temperature":5600,"tint":-4,"recipeID":null,"displayChromaDenoise":1,"hsl":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0],"tone":{"blackPoint":-5,"whitePoint":10,"vibrance":15},"denoise":{"enabled":false,"luma":0,"chroma":46,"coarse":50},"effects":{"vignetteAmount":0,"vignetteMidpoint":50,"vignetteRoundness":0,"vignetteFeather":50,"vignetteHighlights":0,"grainAmount":0,"grainSize":25,"grainRoughness":50},"lens":{"distortion":false,"tca":false,"autoCrop":true,"manual":false,"profileId":null},"geometry":{"cropX":0,"cropY":0,"cropWidth":1,"cropHeight":1,"quarterTurns":0,"flipHorizontal":false,"flipVertical":false,"straightenDegrees":0,"perspectiveHorizontal":0,"perspectiveVertical":0},"processing":{"family":"rawlab","version":2,"quality":"standard"}}})";

    const std::string v3Json =
        R"(v3:{"format":"photo_edit","version":3,"settings":{"film":"\u4e2d\u6587\uD83C\uDFA8","strength":0.9,"x3fMode":"normal-v1","exposure":0.4,"exposureMode":2,"highlights":-0.15,"shadows":0.2,"contrast":1.15,"toneCurve":0.0,"saturation":1.08,"sharpening":0.45,"customWb":false,"temperature":6500,"tint":0,"recipeID":null,"displayChromaDenoise":0,"masterRecipeSettingsVersion":3,"hsl":[1,0,0,0,0,0,0,0,0,2,0,0,0,0,0,0,0,0,-3,0,0,0,0,0],"tone":{"blackPoint":0,"whitePoint":0,"vibrance":0},"denoise":{"enabled":true,"luma":20,"chroma":40,"coarse":50},"effects":{"vignetteAmount":0,"vignetteMidpoint":50,"vignetteRoundness":0,"vignetteFeather":50,"vignetteHighlights":0,"grainAmount":0,"grainSize":25,"grainRoughness":50},"lens":{"distortion":true,"tca":true,"autoCrop":true,"manual":false,"profileId":null},"geometry":{"cropX":0,"cropY":0,"cropWidth":1,"cropHeight":1,"quarterTurns":0,"flipHorizontal":false,"flipVertical":false,"straightenDegrees":0,"perspectiveHorizontal":0,"perspectiveVertical":0},"processing":{"family":"rawlab","version":3,"quality":"standard"},"hdr":{"mode":"hdr","record_version":9,"hdr_processing_version":9,"exposure_ev":0.5,"relative_temperature":6500,"relative_tint":0,"contrast":10,"highlights":-15,"shadows":20,"saturation":5,"geometry":{"cropX":0,"cropY":0,"cropWidth":1,"cropHeight":1,"quarterTurns":0,"flipHorizontal":false,"flipVertical":false,"straightenDegrees":0,"perspectiveHorizontal":0,"perspectiveVertical":0}},"sdrSnapshot":"v3:{\"format\":\"photo_edit\",\"version\":3,\"settings\":{}}","proRAWDecodeVersion":2}})";

    auto escapePropsVal = [](const std::string& s) {
        std::string out;
        for (char c : s) {
            if (c == '\\') out += "\\\\";
            else out.push_back(c);
        }
        return out;
    };

    std::string props;
    props += "# Android legacy edits\n";
    props += "format.version=1\n";
    props += "revision." + enc11 + "=rev1\n";
    props += "record." + enc11 + ".values=1.0,0.3,0.2,0.1,0.25,0.05,0.15,1.0,5500.0,-3.0,0.4\n";
    props += "record." + enc11 + ".film=builtin:velvia\n";
    props += "record." + enc11 + ".processing=rawlab,1,standard\n";
    props += "record." + enc15 + ".values=0.8,-0.2,0.1,0.2,-0.1,0.0,0.05,0.0,6500.0,0.0,0.2,1.0,15.0,45.0,55.0\n";
    props += "record." + enc15 + ".film=" + filmB64 + "\n";
    props += "record." + enc15 + ".lens=true|true|true|true|" + profB64 + "|35.0|1.0|true|4.0|50.0|2.0|50.0\n";
    props += "record." + enc24 + ".values=1.0,0.0,0.0,0.0,0.0,0.0,0.0,0.0,6500.0,0.0,0.0,0.0,0.0,46.0,50.0,2.0,-20.0,50.0,0.0,50.0,0.0,10.0,25.0,50.0\n";
    props += "record." + enc49 + ".values=1.0,0.0,0.0,0.0,0.0,0.0,0.0,0.0,6500.0,0.0,0.0,0.0,0.0,46.0,50.0,0.0,0.0,50.0,0.0,50.0,0.0,0.0,25.0,50.0,2.0,5.0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0\n";
    props += "record." + encV2 + ".values=" + escapePropsVal(v2Json) + "\n";
    // Note: keep \uXXXX escapes un-doubled so Java .properties decodes them, while escaping \\" for inner JSON string
    const std::string v3Escaped = [&]() {
        std::string out;
        for (size_t i = 0; i < v3Json.size(); ++i) {
            if (v3Json[i] == '\\' && i + 1 < v3Json.size() && v3Json[i + 1] != 'u') {
                out += "\\\\";
            } else {
                out.push_back(v3Json[i]);
            }
        }
        return out;
    }();
    props += "record." + encV3 + ".values=" + v3Escaped.substr(0, 40) + "\\\n  " + v3Escaped.substr(40) + "\n";
    props += "record." + encBad + ".values=not,enough,floats\n";
    props += "migration." + encV2 + "={\"policyVersion\":1,\"targetVersion\":3,\"status\":\"migrated\",\"original\":\"v3:{}\"}\n";

    writeRaw(dataDir / "Edits" / "edits.properties", props);

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::Android);
    const auto sum = store->migrateLegacy();
    assert(sum.editsMigrated);
    assert(sum.editsSourceKind == "android_properties");
    assert(sum.migratedEditCount == 7);
    assert(sum.migratedMigrationCount == 1);

    EditRecordEntry e11, e15, e24, e49, eV2, eV3, eBad;
    assert(store->getEdit(idCsv11, false, e11) && !e11.isUnusable);
    const Json s11 = Json::parse(e11.canonicalStateJson);
    assert(s11.at("filmID") == "builtin:velvia");
    assert(std::abs(s11.at("settings").at("highlights").get<double>() - (-0.2)) < 1e-6);
    assert(std::abs(s11.at("settings").at("contrast").get<double>() - 1.25) < 1e-6);
    assert(std::abs(s11.at("settings").at("saturation").get<double>() - 1.15) < 1e-6);

    assert(store->getEdit(idCsv15, false, e15) && !e15.isUnusable);
    const Json s15 = Json::parse(e15.canonicalStateJson);
    assert(s15.at("filmID") == "builtin:classic_neg");
    assert(s15.at("settings").at("lensCorrection").at("profileId") == "Sony FE 35mm F1.4 GM");

    assert(store->getEdit(idCsv24, false, e24) && !e24.isUnusable);
    assert(Json::parse(e24.canonicalStateJson).at("settings").at("chromaNoiseReduction") == 2);

    assert(store->getEdit(idCsv49, false, e49) && !e49.isUnusable);
    assert(Json::parse(e49.canonicalStateJson).at("settings").at("exposureMode") == "sensor");
    assert(Json::parse(e49.canonicalStateJson).at("settings").at("hsl").at("hue")[0] == 5.0);

    assert(store->getEdit(idV2, false, eV2) && !eV2.isUnusable);
    const Json sv2 = Json::parse(eV2.canonicalStateJson).at("settings");
    assert(std::abs(sv2.at("highlights").get<double>() - 0.2) < 1e-6);
    assert(std::abs(sv2.at("contrast").get<double>() - 1.25) < 1e-6);

    assert(store->getEdit(idV3, false, eV3) && !eV3.isUnusable);
    const Json sv3 = Json::parse(eV3.canonicalStateJson);
    assert(sv3.at("filmID") == "\xE4\xB8\xAD\xE6\x96\x87\xF0\x9F\x8E\xA8");
    assert(sv3.at("settings").at("hdr").at("hdr_processing_version") == 9);
    assert(sv3.at("settings").at("proRAWDecodeVersion") == 2);
    assert(sv3.at("settings").at("sdrSnapshot").get<std::string>().rfind("v3:", 0) == 0);

    assert(store->getEdit(idBad, false, eBad));
    assert(eBad.isUnusable);

    std::string mig;
    assert(store->getProcessingMigration(idV2, mig));
    assert(Json::parse(mig).at("status") == "migrated");
}

void testPresetsMigrationCollisionMonotonicAndRetire() {
    TempDirGuard guard("rawlab-sqlite-presets");
    const auto dataDir = guard.dir / "data";
    const std::string retiredUuid = "11111111-1111-4111-8111-111111111111";
    const std::string validUuid = "22222222-2222-4222-8222-222222222222";
    const std::string futureRaw = R"({"id":"33333333-3333-4333-8333-333333333333","name":"Cafe\u0301Future","future_v99":{"k":1}})";
    const std::string presetsRaw =
        "\xEF\xBB\xBF"
        "{\"registry_version\":1,\"presets\":["
        "{\"id\":\"" + validUuid + "\",\"name\":\"WarmLook\",\"created_at\":1700000000000,\"updated_at\":1700000005000,"
        "\"payload\":{\"payload_version\":1,\"scope_version\":1,\"source\":{\"identifier\":\"preset:" + validUuid +
        "\",\"is_raw\":true,\"processing_version\":3,\"recipe\":null},\"values\":{\"light.exposure\":0.5}}}," +
        futureRaw +
        "],\"retired_ids\":[\"" + retiredUuid + "\"]}";
    writeRaw(dataDir / "Presets" / "presets.json", presetsRaw);

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::Canonical);
    const auto sum = store->migrateLegacy();
    assert(sum.presetsMigrated);
    assert(sum.migratedPresetCount == 2);
    assert(sum.migratedRetiredPresetCount == 1);

    bool threwCollision = false;
    try {
        const Json req = {
            {"name", "Caf\xC3\xA9""Future"},
            {"overwrite", true},
            {"payload", {
                {"payload_version", 1}, {"scope_version", 1},
                {"source", {{"identifier", "preset:44444444-4444-4444-8444-444444444444"}, {"is_raw", true}, {"processing_version", 3}, {"recipe", nullptr}}},
                {"values", {{"light.exposure", 0.2}}},
            }},
        };
        (void)store->upsertPresetJson(req.dump());
    } catch (const StoreError& err) {
        threwCollision = (err.status == 2);
    }
    assert(threwCollision);

    bool threwRetired = false;
    try {
        const Json req = {
            {"id", retiredUuid},
            {"name", "BrandNew"},
            {"payload", {
                {"payload_version", 1}, {"scope_version", 1},
                {"source", {{"identifier", "preset:" + retiredUuid}, {"is_raw", true}, {"processing_version", 3}, {"recipe", nullptr}}},
                {"values", {{"light.exposure", 0.2}}},
            }},
        };
        (void)store->upsertPresetJson(req.dump());
    } catch (const StoreError& err) {
        threwRetired = (err.status == 2);
    }
    assert(threwRetired);

    PresetCallbacks cbs;
    cbs.clockMillis = []() { return 1600000000000LL; };
    const Json upd = {
        {"name", "  WarmLook  "},
        {"overwrite", true},
        {"payload", {
            {"payload_version", 1}, {"scope_version", 1},
            {"source", {{"identifier", "preset:" + validUuid}, {"is_raw", true}, {"processing_version", 3}, {"recipe", nullptr}}},
            {"values", {{"light.exposure", 1.0}}},
        }},
    };
    const Json res = Json::parse(store->upsertPresetJson(upd.dump(), cbs));
    assert(res.at("action") == "updated");
    assert(res.at("updated_at") == 1700000005001LL);

    const Json listed = Json::parse(store->listPresetsJson());
    assert(listed.at("presets").size() == 1);
    assert(listed.at("unusable_raw").size() == 1);
    assert(listed.at("unusable_raw")[0].get<std::string>() == futureRaw);
}

void testCorruptDbQuarantineAndRecovery() {
    TempDirGuard guard("rawlab-sqlite-corrupt");
    const auto dataDir = guard.dir / "data";
    writeRaw(dataDir / "Edits" / "edits.db", "NOT A SQLITE DATABASE AT ALL!");
    writeRaw(dataDir / "Edits" / "edits.db-wal", "GARBAGE WAL");
    writeRaw(dataDir / "Presets" / "presets.db", "");

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    const auto sum = store->migrateLegacy();
    assert(!sum.quarantinedEditsPath.empty());
    assert(!sum.quarantinedPresetsPath.empty());
    assert(std::filesystem::exists(dataDir / "Edits" / sum.quarantinedEditsPath));
    assert(std::filesystem::exists(dataDir / "Edits" / (sum.quarantinedEditsPath + "-wal")));
    assert(std::filesystem::exists(dataDir / "Presets" / sum.quarantinedPresetsPath));

    store->upsertEdit("/Recovered/IMG.ARW", R"({"settings":{"exposure":0.75}})");
    EditRecordEntry e;
    assert(store->getEdit("/Recovered/IMG.ARW", false, e));

    sqlite3* rawDb = nullptr;
    assert(sqlite3_open_v2(pathToUtf8(dataDir / "Edits" / "edits.db").c_str(), &rawDb, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* stmt = nullptr;
    assert(sqlite3_prepare_v2(rawDb, "PRAGMA journal_mode;", -1, &stmt, nullptr) == SQLITE_OK);
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    const std::string jm(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
    sqlite3_finalize(stmt);
    sqlite3_close(rawDb);
    assert(jm == "wal");
}

void testConcurrencyWalAndNotifySeq() {
    TempDirGuard guard("rawlab-sqlite-concurrent");
    const auto dataDir = guard.dir / "data";

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    const uint64_t seqBefore = store->notifySequence(StoreDomain::Edits);

    constexpr int kThreads = 4;
    constexpr int kOpsPerThread = 25;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            try {
                auto localStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
                for (int i = 0; i < kOpsPerThread; ++i) {
                    const std::string key = "/Thread/" + std::to_string(t) + "/IMG_" + std::to_string(i) + ".ARW";
                    const Json rec = {{"settings", {{"exposure", 0.01 * i}}}};
                    localStore->upsertEdit(key, rec.dump());
                }
            } catch (...) {
                failures.fetch_add(1);
            }
        });
    }
    for (auto& th : threads) th.join();
    assert(failures.load() == 0);

    const uint64_t seqAfter = store->notifySequence(StoreDomain::Edits);
    assert(seqAfter >= seqBefore + static_cast<uint64_t>(kThreads * kOpsPerThread));

    const std::string notifyBytes = readRaw(dataDir / "Edits" / ".edits.notify");
    assert(std::stoull(notifyBytes) == seqAfter);

    const Json listed = Json::parse(store->listEditsJson());
    assert(listed.at("keys").size() == static_cast<size_t>(kThreads * kOpsPerThread));
}

void testCApiRoundTripAndStatusMapping() {
    TempDirGuard guard("rawlab-sqlite-capi");
    const auto dataDir = guard.dir / "data";
    const std::string dataDirStr = pathToUtf8(dataDir);

    sony2fuji_store* invalidOut = nullptr;
    assert(sony2fuji_store_open("", SONY2FUJI_STORE_PLATFORM_MACOS, &invalidOut) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(invalidOut == nullptr);

    sony2fuji_store* store = nullptr;
    assert(sony2fuji_store_open(dataDirStr.c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK);
    assert(store != nullptr);

    assert(sony2fuji_edits_upsert(store, "/bad.ARW", "{not json") == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(std::string(sony2fuji_store_last_error(store)).size() > 0);

    const char* recJson = R"({"identity":{"path":"/a.ARW","size":10},"state":{"filmID":"builtin:provia","settings":{"exposure":0.5,"hdr":{"mode":"hdr"}}}})";
    assert(sony2fuji_edits_upsert(store, "/a.ARW", recJson) == SONY2FUJI_STATUS_OK);

    uint64_t seq = 0;
    assert(sony2fuji_store_notify_sequence(store, 0, &seq) == SONY2FUJI_STATUS_OK);
    assert(seq >= 1);

    int32_t found = 0;
    sony2fuji_blob blob{};
    assert(sony2fuji_edits_get(store, "/a.ARW", 0, &found, &blob) == SONY2FUJI_STATUS_OK);
    assert(found == 1);
    const Json got = Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes));
    sony2fuji_release_blob(&blob);
    assert(got.at("state").at("settings").at("hdr").at("mode") == "hdr");

    assert(sony2fuji_edits_upsert_migration(store, "/a.ARW", R"({"status":"migrated"})") == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_edits_get_migration(store, "/a.ARW", &found, &blob) == SONY2FUJI_STATUS_OK);
    assert(found == 1);
    sony2fuji_release_blob(&blob);

    assert(sony2fuji_edits_delete(store, "/a.ARW", 1, 1) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_edits_get(store, "/a.ARW", 0, &found, &blob) == SONY2FUJI_STATUS_OK);
    assert(found == 0);
    assert(sony2fuji_edits_get(store, "/a.ARW", 1, &found, &blob) == SONY2FUJI_STATUS_OK);
    assert(found == 1);
    sony2fuji_release_blob(&blob);

    const std::string pid = "55555555-5555-4555-8555-555555555555";
    const Json presetReq = {
        {"id", pid},
        {"name", "CabiPreset"},
        {"payload", {
            {"payload_version", 1}, {"scope_version", 1},
            {"source", {{"identifier", "preset:" + pid}, {"is_raw", true}, {"processing_version", 3}, {"recipe", nullptr}}},
            {"values", {{"light.exposure", 0.3}}},
        }},
    };
    assert(sony2fuji_presets_upsert(store, presetReq.dump().c_str(), &blob) == SONY2FUJI_STATUS_OK);
    sony2fuji_release_blob(&blob);

    assert(sony2fuji_presets_get(store, "CabiPreset", 1, &found, &blob) == SONY2FUJI_STATUS_OK);
    assert(found == 1);
    sony2fuji_release_blob(&blob);

    assert(sony2fuji_presets_list(store, &blob) == SONY2FUJI_STATUS_OK);
    assert(Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes)).at("presets").size() == 1);
    sony2fuji_release_blob(&blob);

    int32_t deleted = 0;
    assert(sony2fuji_presets_delete(store, pid.c_str(), 1, &deleted) == SONY2FUJI_STATUS_OK);
    assert(deleted == 1);

    sony2fuji_store_close(store);
}

void testO1ScalingBenchmark10kRecords() {
    TempDirGuard guard("rawlab-sqlite-bench-10k");
    const auto dataDir = guard.dir / "data";
    std::filesystem::create_directories(dataDir / "Edits");

    Json recordsObj = Json::object();
    for (int i = 0; i < 10000; ++i) {
        const std::string pk = "/Bench/Photos/IMG_" + std::to_string(i) + ".ARW";
        recordsObj[pk] = {
            {"identity", {{"path", pk}, {"size", 1024 + i}, {"modified", 750000000.0}, {"fileNumber", 1000 + i}}},
            {"state", {
                {"filmID", "builtin:classic_chrome"},
                {"settings", {{"settingsVersion", 2}, {"exposure", 0.1}, {"contrast", 1.05}}},
            }},
        };
    }
    const Json legacyDoc = {{"version", 1}, {"records", std::move(recordsObj)}};
    const std::string legacyStr = legacyDoc.dump();
    writeRaw(dataDir / "Edits" / "edits.json", legacyStr);

    const auto jsonStart = std::chrono::steady_clock::now();
    {
        Json parsed = Json::parse(readRaw(dataDir / "Edits" / "edits.json"));
        parsed["records"]["/Bench/Photos/IMG_5000.ARW"]["state"]["settings"]["exposure"] = 0.75;
        writeRaw(dataDir / "Edits" / "edits.json", parsed.dump());
    }
    const auto jsonEnd = std::chrono::steady_clock::now();
    const double jsonRewriteMs = std::chrono::duration<double, std::milli>(jsonEnd - jsonStart).count();

    sony2fuji_store* store = nullptr;
    assert(sony2fuji_store_open(pathToUtf8(dataDir).c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK);

    const char* singleRec = R"({"identity":{"path":"/Bench/Photos/IMG_5000.ARW","size":6024},"state":{"filmID":"builtin:astia","settings":{"settingsVersion":2,"exposure":0.85,"contrast":1.15}}})";
    const auto sqlStart = std::chrono::steady_clock::now();
    assert(sony2fuji_edits_upsert(store, "/Bench/Photos/IMG_5000.ARW", singleRec) == SONY2FUJI_STATUS_OK);
    const auto sqlEnd = std::chrono::steady_clock::now();
    const double sqliteUpsertMs = std::chrono::duration<double, std::milli>(sqlEnd - sqlStart).count();

    std::cout << "[BENCH 10k records] legacy_json_rewrite_ms=" << jsonRewriteMs
              << " sqlite_wal_upsert_ms=" << sqliteUpsertMs << "\n";

    assert(sqliteUpsertMs < 50.0);
    assert(sqliteUpsertMs < jsonRewriteMs);

    int32_t found = 0;
    sony2fuji_blob blob{};
    assert(sony2fuji_edits_get(store, "/Bench/Photos/IMG_5000.ARW", 0, &found, &blob) == SONY2FUJI_STATUS_OK);
    assert(found == 1);
    assert(Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes))
               .at("state").at("settings").at("exposure") == 0.85);
    sony2fuji_release_blob(&blob);
    sony2fuji_store_close(store);
}

void testMultiProcessOpenCloseWalShmRace(const std::filesystem::path& exeDir) {
    {
        TempDirGuard guard("rawlab-sqlite-open-close-mt");
        const auto dataDir = guard.dir / "data";
        const std::string dataDirStr = pathToUtf8(dataDir);

        constexpr int kThreads = 6;
        constexpr int kIters = 25;
        std::atomic<int> failures{0};
        std::vector<std::thread> workers;
        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&, t]() {
                for (int i = 0; i < kIters; ++i) {
                    sony2fuji_store* s = nullptr;
                    if (sony2fuji_store_open(dataDirStr.c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &s) != SONY2FUJI_STATUS_OK || !s) {
                        failures.fetch_add(1);
                        continue;
                    }
                    const std::string key = "/MT/" + std::to_string(t) + "/IMG_" + std::to_string(i) + ".ARW";
                    const std::string rec = R"({"identity":{"path":")" + key + R"("},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.2}}})";
                    if (sony2fuji_edits_upsert(s, key.c_str(), rec.c_str()) != SONY2FUJI_STATUS_OK) {
                        failures.fetch_add(1);
                    }
                    sony2fuji_store_close(s);
                }
            });
        }
        for (auto& w : workers) w.join();
        assert(failures.load() == 0);

        auto verifyStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        const Json listed = Json::parse(verifyStore->listEditsJson());
        assert(listed.at("keys").size() == static_cast<size_t>(kThreads * kIters));
    }

    {
        TempDirGuard guard("rawlab-sqlite-bridge-mt");
        const auto dataDir = guard.dir / "data";
        const std::string dataDirStr = pathToUtf8(dataDir);
        const auto samplePhoto = guard.dir / "sample.ARW";
        writeRaw(samplePhoto, "RAWDATA");

        constexpr int kPresetWorkers = 4;
        constexpr int kEditWorkers = 4;
        constexpr int kIters = 6;
        std::atomic<int> failures{0};
        std::vector<std::thread> workers;

        for (int p = 0; p < kPresetWorkers; ++p) {
            workers.emplace_back([&, p]() {
                for (int i = 0; i < kIters; ++i) {
                    const Json req = {
                        {"data_dir", dataDirStr},
                        {"name", "RacePreset_" + std::to_string(p) + "_" + std::to_string(i)},
                        {"values", {{"light.exposure", 0.1 * i}}},
                    };
                    const auto res = sony2fuji::gui_store::savePresetFromRequestJson(req.dump());
                    if (!res.ok) failures.fetch_add(1);
                }
            });
        }
        for (int e = 0; e < kEditWorkers; ++e) {
            workers.emplace_back([&, e]() {
                sony2fuji::gui_store::GuiStoreOptions opts;
                opts.targetPlatform = sony2fuji::gui_store::GuiStorePlatform::MacOS;
                opts.readIdentity = [e](const std::string& p, sony2fuji::gui_store::GuiStorePlatform) {
                    sony2fuji::gui_store::GuiStoreFileIdentity id;
                    id.path = p;
                    id.size = 1024 + static_cast<uint64_t>(e);
                    id.macModified = 750000000.0;
                    id.macFileNumber = static_cast<uint64_t>(100 + e);
                    return id;
                };
                for (int i = 0; i < kIters; ++i) {
                    const std::string photoPath = "/BridgeRace/" + std::to_string(e) + "_" + std::to_string(i) + ".ARW";
                    const Json req = {
                        {"data_dir", dataDirStr},
                        {"photo_path", photoPath},
                        {"is_raster", false},
                        {"film_id", "builtin:astia"},
                        {"adjustments", {{"exposure", 0.25}}},
                    };
                    const auto res = sony2fuji::gui_store::syncPhotoEditFromRequestJson(req.dump(), opts);
                    if (!res.ok) failures.fetch_add(1);
                }
            });
        }
        for (auto& w : workers) w.join();
        assert(failures.load() == 0);

        auto verifyStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        assert(Json::parse(verifyStore->listPresetsJson()).at("presets").size() == static_cast<size_t>(kPresetWorkers * kIters));
        assert(Json::parse(verifyStore->listEditsJson()).at("keys").size() == static_cast<size_t>(kEditWorkers * kIters));
    }

#if !defined(_WIN32)
    {
        TempDirGuard guard("rawlab-sqlite-open-close-mp");
        const auto dataDir = guard.dir / "data";
        const std::string dataDirStr = pathToUtf8(dataDir);

        constexpr int kProcs = 6;
        constexpr int kIters = 20;
        std::vector<pid_t> pids;
        for (int p = 0; p < kProcs; ++p) {
            const pid_t pid = fork();
            assert(pid >= 0);
            if (pid == 0) {
                for (int i = 0; i < kIters; ++i) {
                    sony2fuji_store* s = nullptr;
                    if (sony2fuji_store_open(dataDirStr.c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &s) != SONY2FUJI_STATUS_OK || !s) {
                        _exit(2);
                    }
                    const std::string key = "/MP/" + std::to_string(p) + "/IMG_" + std::to_string(i) + ".ARW";
                    const std::string rec = R"({"identity":{"path":")" + key + R"("},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.1}}})";
                    if (sony2fuji_edits_upsert(s, key.c_str(), rec.c_str()) != SONY2FUJI_STATUS_OK) {
                        sony2fuji_store_close(s);
                        _exit(3);
                    }
                    sony2fuji_store_close(s);
                }
                _exit(0);
            }
            pids.push_back(pid);
        }
        for (pid_t pid : pids) {
            int status = 0;
            assert(waitpid(pid, &status, 0) == pid);
            assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        }

        auto verifyStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        const Json listed = Json::parse(verifyStore->listEditsJson());
        assert(listed.at("keys").size() == static_cast<size_t>(kProcs * kIters));
    }

    const auto cliBin = exeDir / "sony2fuji";
    if (std::filesystem::exists(cliBin) && sony2fuji::gui_store::currentHostPlatform().has_value()) {
        TempDirGuard guard("rawlab-sqlite-cli-mp");
        const auto dataDir = guard.dir / "data";
        const std::string dataDirStr = pathToUtf8(dataDir);
        const auto photoFile = guard.dir / "photo.ARW";
        writeRaw(photoFile, "DUMMYRAW");

        constexpr int kCliProcs = 6;
        std::vector<std::string> reqFiles(kCliProcs);
        for (int p = 0; p < kCliProcs; ++p) {
            reqFiles[p] = pathToUtf8(guard.dir / ("req_" + std::to_string(p) + ".json"));
            if (p % 2 == 0) {
                const Json req = {
                    {"data_dir", dataDirStr},
                    {"name", "CliPreset_" + std::to_string(p)},
                    {"values", {{"light.exposure", 0.25}}},
                };
                writeRaw(guard.dir / ("req_" + std::to_string(p) + ".json"), req.dump());
            } else {
                const Json req = {
                    {"data_dir", dataDirStr},
                    {"photo_path", pathToUtf8(photoFile)},
                    {"is_raster", false},
                    {"film_id", "builtin:provia"},
                    {"adjustments", {{"exposure", 0.35}}},
                };
                writeRaw(guard.dir / ("req_" + std::to_string(p) + ".json"), req.dump());
            }
        }
        std::vector<pid_t> pids;
        for (int p = 0; p < kCliProcs; ++p) {
            const pid_t pid = fork();
            assert(pid >= 0);
            if (pid == 0) {
                const std::string cliStr = pathToUtf8(cliBin);
                execl(cliStr.c_str(), cliStr.c_str(),
                      "--json", (p % 2 == 0) ? "--save-preset" : "--sync-photo-edit",
                      "--request", reqFiles[p].c_str(),
                      static_cast<char*>(nullptr));
                _exit(127);
            }
            pids.push_back(pid);
        }
        for (pid_t pid : pids) {
            int status = 0;
            assert(waitpid(pid, &status, 0) == pid);
            assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        }
        auto verifyStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        assert(Json::parse(verifyStore->listPresetsJson()).at("presets").size() == 3);
        assert(Json::parse(verifyStore->listEditsJson()).at("keys").size() == 1);
    }
#else
    (void)exeDir;
#endif
}

void testTrueO1ScalingCurve10kAnd30k() {
    TempDirGuard guard("rawlab-sqlite-scale");
    const char* recJson = R"({"identity":{"path":"/Scale/IMG_50.ARW","size":2048},"state":{"filmID":"builtin:astia","settings":{"settingsVersion":2,"exposure":0.5,"contrast":1.1}}})";
    auto openSeededStore = [&](int totalRecords) -> sony2fuji_store* {
        const auto dataDir = guard.dir / ("data-" + std::to_string(totalRecords));
        {
            auto initStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            (void)initStore;
        }
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dataDir / "Edits" / "edits.db").c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        assert(sqlite3_exec(db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_stmt* st = nullptr;
        assert(sqlite3_prepare_v2(db,
            "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, is_unusable, deleted_tombstone, updated_at_ms) "
            "VALUES(?1, ?1, 'macos', '{}', '{\"filmID\":\"builtin:provia\",\"settings\":{\"settingsVersion\":2}}', '{}', 0, 0, 1000);",
            -1, &st, nullptr) == SQLITE_OK);
        for (int i = 0; i < totalRecords; ++i) {
            const std::string k = "/Scale/IMG_" + std::to_string(i) + ".ARW";
            sqlite3_bind_text(st, 1, k.c_str(), static_cast<int>(k.size()), SQLITE_TRANSIENT);
            assert(sqlite3_step(st) == SQLITE_DONE);
            sqlite3_reset(st);
        }
        sqlite3_finalize(st);
        assert(sqlite3_exec(db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);

        sony2fuji_store* store = nullptr;
        assert(sony2fuji_store_open(pathToUtf8(dataDir).c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK);
        assert(sony2fuji_edits_upsert(store, "/Scale/IMG_50.ARW", recJson) == SONY2FUJI_STATUS_OK);
        return store;
    };

    const int sizes[] = {100, 10000, 30000};
    std::vector<sony2fuji_store*> stores;
    for (int totalRecords : sizes) stores.push_back(openSeededStore(totalRecords));

    // Interleave sizes within each round so CPU contention from parallel ctest
    // jobs hits all of them alike; timing each size in its own window let one
    // noisy window fail the ratio on hosted CI (#940).
    constexpr int kRounds = 51;
    std::vector<std::vector<double>> samples(stores.size());
    for (int i = 0; i < kRounds; ++i) {
        for (size_t s = 0; s < stores.size(); ++s) {
            const std::string k = "/Scale/IMG_" + std::to_string(i % sizes[s]) + ".ARW";
            const auto t0 = std::chrono::steady_clock::now();
            assert(sony2fuji_edits_upsert(stores[s], k.c_str(), recJson) == SONY2FUJI_STATUS_OK);
            const auto t1 = std::chrono::steady_clock::now();
            samples[s].push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        }
    }
    std::vector<double> p50;
    for (size_t s = 0; s < stores.size(); ++s) {
        sony2fuji_store_close(stores[s]);
        std::sort(samples[s].begin(), samples[s].end());
        p50.push_back(samples[s][samples[s].size() / 2]);
    }

    const double p50_100 = p50[0];
    const double p50_10k = p50[1];
    const double p50_30k = p50[2];
    std::cout << "[BENCH O(1) p50_ms] N=100:" << p50_100
              << " N=10000:" << p50_10k
              << " N=30000:" << p50_30k << "\n";

    const double baseline = std::max(p50_100, 0.25);
    assert(p50_10k / baseline < 2.0);
    assert(p50_30k / baseline < 2.0);
}

void testWindowsMixedCaseDeleteAndMigration() {
    TempDirGuard guard("rawlab-sqlite-win-case");
    const auto dataDir = guard.dir / "data";
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::Windows);

    store->upsertEdit("C:\\Photos\\CaseTest.ARW",
        R"({"Identity":{"Path":"C:\\Photos\\CaseTest.ARW","Length":100},"Look":"builtin:provia","Settings":{"SettingsVersion":2,"Values":[1,0,6500,0,1,0,0,0,1,0]}})");

    assert(store->deleteEdit("c:\\photos\\casetest.arw", true, false));
    EditRecordEntry e;
    assert(!store->getEdit("C:\\Photos\\CaseTest.ARW", false, e));
    assert(!store->getEdit("c:\\photos\\casetest.arw", false, e));
    assert(store->getEdit("C:\\Photos\\CaseTest.ARW", true, e));
    assert(e.deletedTombstone);
    assert(e.photoKey == "C:\\Photos\\CaseTest.ARW");

    const Json listed = Json::parse(store->listEditsJson());
    assert(listed.at("keys").empty());
    assert(listed.at("deleted").size() == 1);

    store->upsertProcessingMigration("C:\\Photos\\CaseTest.ARW", R"({"Status":"migrated","policyVersion":1,"targetVersion":3})");
    store->upsertProcessingMigration("c:\\photos\\casetest.arw", R"({"Status":"updated","policyVersion":1,"targetVersion":3})");

    std::string mig;
    assert(store->getProcessingMigration("C:\\Photos\\CaseTest.ARW", mig));
    assert(Json::parse(mig).at("Status") == "updated");
    const Json snap = Json::parse(store->exportEditsSnapshotJson());
    assert(snap.at("processing_migrations").size() == 1);
}

void testAndroidLegacy5FieldLensAndStrictCsv() {
    TempDirGuard guard("rawlab-sqlite-android-strict");
    const auto dataDir = guard.dir / "data";

    const std::string id5Field = "content://media/external/lens5";
    const std::string id7Field = "content://media/external/lens7";
    const std::string idGeomVer = "content://media/external/geom_v2";
    const std::string idGeomShort = "content://media/external/geom_short";
    const std::string idGeomNan = "content://media/external/geom_nan";
    const std::string idLensBad = "content://media/external/lens_bad";
    const std::string idProcBad = "content://media/external/proc_bad";

    std::string props = "format.version=1\n";
    const std::string baseCsv = "1.0,0.0,0.0,0.0,0.0,0.0,0.0,0.0,6500.0,0.0,0.0";
    props += "record." + base64UrlNoPad(id5Field) + ".values=" + baseCsv + "\n";
    props += "record." + base64UrlNoPad(id5Field) + ".lens=1|0|1|0|\n";

    props += "record." + base64UrlNoPad(id7Field) + ".values=" + baseCsv + "\n";
    props += "record." + base64UrlNoPad(id7Field) + ".lens=1|0|1|0||35.0|\n";

    props += "record." + base64UrlNoPad(idGeomVer) + ".values=" + baseCsv + "\n";
    props += "record." + base64UrlNoPad(idGeomVer) + ".geometry=2,0.1,0.2,0.7,0.6,1,1,0,4.0,0.25,-0.4\n";

    props += "record." + base64UrlNoPad(idGeomShort) + ".values=" + baseCsv + "\n";
    props += "record." + base64UrlNoPad(idGeomShort) + ".geometry=0.1|0.2|corrupt\n";

    props += "record." + base64UrlNoPad(idGeomNan) + ".values=" + baseCsv + "\n";
    props += "record." + base64UrlNoPad(idGeomNan) + ".geometry=NaN|0|1|1|1abc|0|0|0\n";

    props += "record." + base64UrlNoPad(idLensBad) + ".values=" + baseCsv + "\n";
    props += "record." + base64UrlNoPad(idLensBad) + ".lens=1|0|1|0||35.0abc|1.0\n";

    props += "record." + base64UrlNoPad(idProcBad) + ".values=" + baseCsv + "\n";
    props += "record." + base64UrlNoPad(idProcBad) + ".processing=rawlab,1abc,standard\n";

    writeRaw(dataDir / "Edits" / "edits.properties", props);

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::Android);
    EditRecordEntry e;
    assert(store->getEdit(id5Field, false, e) && !e.isUnusable);
    assert(Json::parse(e.canonicalStateJson).at("settings").at("lensCorrection").at("profileId").is_null());

    assert(store->getEdit(id7Field, false, e) && !e.isUnusable);
    assert(std::abs(Json::parse(e.canonicalStateJson).at("settings").at("lensCorrection").at("focalLength").get<double>() - 35.0) < 1e-9);

    assert(store->getEdit(idGeomVer, false, e) && !e.isUnusable);
    assert(Json::parse(e.canonicalStateJson).at("settings").at("geometry").at("quarterTurns") == 1);

    assert(store->getEdit(idGeomShort, false, e) && e.isUnusable);
    assert(store->getEdit(idGeomNan, false, e) && e.isUnusable);
    assert(store->getEdit(idLensBad, false, e) && e.isUnusable);
    assert(store->getEdit(idProcBad, false, e) && e.isUnusable);
}

void testAndroidPropertiesCorruptEscapeIsolation() {
    TempDirGuard guard("rawlab-sqlite-android-escape");
    const auto dataDir = guard.dir / "data";
    const std::string idGood = "content://media/external/good_sib";
    const std::string idBadVal = "content://media/external/bad_u_val";
    const std::string idBadKey = "content://media/external/bad_u_key";

    std::string props = "format.version=1\n";
    props += "record." + base64UrlNoPad(idGood) + ".values=1.0,0.0,0.0,0.0,0.0,0.0,0.0,0.0,6500.0,0.0,0.0\n";
    props += "record." + base64UrlNoPad(idGood) + ".film=builtin:provia\n";
    props += "record." + base64UrlNoPad(idBadVal) + ".values=v3:{\"format\":\"photo_edit\",\"version\":3,\"settings\":{\"film\":\"\\uZZZZ\"}}\n";
    props += "record." + base64UrlNoPad(idBadKey) + ".val\\uZZZZ=1.0,0.0,0.0,0.0,0.0,0.0,0.0,0.0,6500.0,0.0,0.0\n";
    writeRaw(dataDir / "Edits" / "edits.properties", props);

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::Android);
    EditRecordEntry eGood, eBadVal, eBadKey;
    assert(store->getEdit(idGood, false, eGood) && !eGood.isUnusable);
    assert(Json::parse(eGood.canonicalStateJson).at("filmID") == "builtin:provia");
    assert(store->getEdit(idBadVal, false, eBadVal) && eBadVal.isUnusable);
    assert(store->getEdit(idBadKey, false, eBadKey) && eBadKey.isUnusable);
}

void testWindowsBridgeFallbackFormat() {
    TempDirGuard guard("rawlab-sqlite-win-bridge");
    const auto dataDir = guard.dir / "data";

    sony2fuji_store* cStore = nullptr;
    assert(sony2fuji_store_open(pathToUtf8(dataDir).c_str(), SONY2FUJI_STORE_PLATFORM_WINDOWS, &cStore) == SONY2FUJI_STATUS_OK);
    const char* directRec = R"({"identity":{"path":"C:\\Other\\Direct.ARW","size":512},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.3,"contrast":1.15}}})";
    assert(sony2fuji_edits_upsert(cStore, "C:\\Other\\Direct.ARW", directRec) == SONY2FUJI_STATUS_OK);
    sony2fuji_store_close(cStore);

    sony2fuji::gui_store::GuiStoreOptions opts;
    opts.targetPlatform = sony2fuji::gui_store::GuiStorePlatform::Windows;
    opts.readIdentity = [](const std::string& p, sony2fuji::gui_store::GuiStorePlatform) {
        sony2fuji::gui_store::GuiStoreFileIdentity id;
        id.path = p;
        id.size = 2048;
        id.winModifiedTicks = 638500000000000000LL;
        id.winCreatedTicks = 638400000000000000LL;
        id.winFileId = "1-2-3";
        return id;
    };
    const Json req = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", "C:\\Photos\\Bridge.ARW"},
        {"is_raster", false},
        {"film_id", "builtin:astia"},
        {"adjustments", {{"exposure", 0.5}}},
    };
    const auto res = sony2fuji::gui_store::syncPhotoEditFromRequestJson(req.dump(), opts);
    assert(res.ok);

    const Json editsDoc = Json::parse(readRaw(dataDir / "Edits" / "edits.json"));
    assert(editsDoc.contains("Version") && editsDoc.at("Version") == 1);
    const Json& directProj = editsDoc.at("Records").at("C:\\Other\\Direct.ARW");
    assert(directProj.contains("Identity") && directProj.contains("Settings") && directProj.contains("Look"));
    assert(!directProj.contains("identity") && !directProj.contains("state"));
    assert(directProj.at("Identity").at("Path") == "C:\\Other\\Direct.ARW");
    assert(directProj.at("Look") == "builtin:provia");
    assert(directProj.at("Settings").at("SettingsVersion") == 2);
    assert(std::abs(directProj.at("Settings").at("Values").at(4).get<double>() - 1.15) < 1e-9);

    const Json reqDirect = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", "c:\\other\\direct.arw"},
        {"is_raster", false},
        {"adjustments", {{"exposure", 0.75}}},
    };
    const auto resDirect = sony2fuji::gui_store::syncPhotoEditFromRequestJson(reqDirect.dump(), opts);
    assert(resDirect.ok);
    const Json editsDoc2 = Json::parse(readRaw(dataDir / "Edits" / "edits.json"));
    const Json& updatedDirect = editsDoc2.at("Records").at("C:\\Other\\Direct.ARW");
    assert(std::abs(updatedDirect.at("Settings").at("Values").at(1).get<double>() - 0.75) < 1e-9);
    assert(std::abs(updatedDirect.at("Settings").at("Values").at(4).get<double>() - 1.15) < 1e-9);
}

void testInvalidUtf8InputRejectedWithoutPoisoning() {
    TempDirGuard guard("rawlab-sqlite-utf8-guard");
    const auto dataDir = guard.dir / "data";
    sony2fuji_store* store = nullptr;
    assert(sony2fuji_store_open(pathToUtf8(dataDir).c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK);

    const std::string badKey = "\xff\xfe/bad.ARW";
    assert(sony2fuji_edits_upsert(store, badKey.c_str(), R"({"settings":{"exposure":0.2}})") == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(std::string(sony2fuji_store_last_error(store)).size() > 0);

    int32_t found = 0;
    sony2fuji_blob blob{};
    assert(sony2fuji_edits_get(store, badKey.c_str(), 0, &found, &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_delete(store, badKey.c_str(), 1, 0) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_upsert_migration(store, badKey.c_str(), R"({"status":"x"})") == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_get_migration(store, badKey.c_str(), &found, &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_presets_get(store, badKey.c_str(), 0, &found, &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    int32_t deleted = 0;
    assert(sony2fuji_presets_delete(store, badKey.c_str(), 0, &deleted) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

    assert(sony2fuji_edits_upsert(store, "/good.ARW", R"({"settings":{"exposure":0.2}})") == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_edits_list(store, &blob) == SONY2FUJI_STATUS_OK);
    assert(Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes)).at("keys").size() == 1);
    sony2fuji_release_blob(&blob);

    assert(sony2fuji_edits_export_snapshot(store, &blob) == SONY2FUJI_STATUS_OK);
    assert(Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes)).at("records").size() == 1);
    sony2fuji_release_blob(&blob);

    sony2fuji_store_close(store);
}

void testMacV1EnglishSceneAndNegZeroIdentityRootUnknown() {
    TempDirGuard guard("rawlab-sqlite-mac-v1-scene");
    const auto dataDir = guard.dir / "data";
    const std::string macRaw = R"({
        "version": 1,
        "customRoot": {"val": -0.0},
        "records": {
            "/Mac/V1_Scene.ARW": {
                "identity": {"fileNumber": 1, "modified": -0.0, "path": "/Mac/V1_Scene.ARW", "size": 100},
                "extraMeta": {"z": -0.0},
                "state": {
                    "filmID": "builtin:provia",
                    "settings": {
                        "settingsVersion": 1,
                        "exposureMode": "scene",
                        "contrast": 25.0,
                        "highlights": -30.0,
                        "shadows": 15.0,
                        "saturation": 10.0,
                        "sharpening": 40.0
                    }
                }
            },
            "/Mac/V1_Scene_OmittedVer.ARW": {
                "identity": {"fileNumber": 2, "modified": 700000000.0, "path": "/Mac/V1_Scene_OmittedVer.ARW", "size": 200},
                "state": {
                    "filmID": "builtin:velvia",
                    "settings": {
                        "exposureMode": "scene",
                        "contrast": 20.0
                    }
                }
            }
        }
    })";
    writeRaw(dataDir / "Edits" / "edits.json", macRaw);

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    EditRecordEntry e1, e2;
    assert(store->getEdit("/Mac/V1_Scene.ARW", false, e1));
    const Json st1 = Json::parse(e1.canonicalStateJson).at("settings");
    assert(st1.at("settingsVersion") == 2);
    assert(st1.at("exposureMode") == "scene");
    assert(std::abs(st1.at("contrast").get<double>() - 1.25) < 1e-9);
    assert(std::abs(st1.at("highlights").get<double>() - 0.30) < 1e-9);
    assert(std::abs(st1.at("shadows").get<double>() - 0.15) < 1e-9);
    assert(std::abs(st1.at("saturation").get<double>() - 1.10) < 1e-9);
    assert(std::abs(st1.at("sharpening").get<double>() - 0.40) < 1e-9);

    const Json id1 = Json::parse(e1.identityJson);
    assert(!std::signbit(id1.at("modified").get<double>()));
    const Json unk1 = Json::parse(e1.unknownSlicesJson);
    assert(!std::signbit(unk1.at("wrapper_extraMeta").at("z").get<double>()));

    assert(store->getEdit("/Mac/V1_Scene_OmittedVer.ARW", false, e2));
    assert(std::abs(Json::parse(e2.canonicalStateJson).at("settings").at("contrast").get<double>() - 1.20) < 1e-9);

    const Json snap = Json::parse(store->exportEditsSnapshotJson());
    assert(!std::signbit(snap.at("root_unknown").at("customRoot").at("val").get<double>()));
}

void seedLargeEditsDbPages(const std::filesystem::path& dbPath, int rowCount) {
    sqlite3* db = nullptr;
    assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    assert(sqlite3_exec(db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_stmt* st = nullptr;
    assert(sqlite3_prepare_v2(db,
        "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, is_unusable, deleted_tombstone, updated_at_ms) "
        "VALUES(?1, ?1, 'macos', '{}', ?2, '{}', 0, 0, 1000);",
        -1, &st, nullptr) == SQLITE_OK);
    const std::string statePayload =
        R"({"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.25,"contrast":1.10,"highlights":0.0,"shadows":0.0,"padding":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}})";
    for (int i = 0; i < rowCount; ++i) {
        const std::string k = "/Seed/PageFiller/Dir_" + std::to_string(i / 100) + "/IMG_" + std::to_string(i) + ".ARW";
        sqlite3_bind_text(st, 1, k.c_str(), static_cast<int>(k.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, statePayload.c_str(), static_cast<int>(statePayload.size()), SQLITE_TRANSIENT);
        assert(sqlite3_step(st) == SQLITE_DONE);
        sqlite3_reset(st);
    }
    sqlite3_finalize(st);
    assert(sqlite3_exec(db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK);
    assert(sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(db);
    std::error_code ec;
    assert(std::filesystem::file_size(dbPath, ec) > 2000ULL * 4096ULL);
}

void seedLargePresetsDbPages(const std::filesystem::path& dbPath, int rowCount) {
    sqlite3* db = nullptr;
    assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    assert(sqlite3_exec(db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_stmt* st = nullptr;
    assert(sqlite3_prepare_v2(db,
        "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
        "VALUES(?1, ?2, 1700000000000, 1700000000000, ?3, 0, NULL);",
        -1, &st, nullptr) == SQLITE_OK);
    const std::string payload =
        R"({"payload_version":1,"scope_version":1,"source":{"identifier":"preset:seed","is_raw":true,"processing_version":3,"recipe":null},"values":{"light.exposure":0.25},"pad":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"})";
    for (int i = 0; i < rowCount; ++i) {
        char idBuf[64];
        std::snprintf(idBuf, sizeof(idBuf), "00000000-0000-4000-8000-%012d", i + 1);
        const std::string name = "SeedPreset_" + std::to_string(i);
        sqlite3_bind_text(st, 1, idBuf, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, name.c_str(), static_cast<int>(name.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, payload.c_str(), static_cast<int>(payload.size()), SQLITE_TRANSIENT);
        assert(sqlite3_step(st) == SQLITE_DONE);
        sqlite3_reset(st);
    }
    sqlite3_finalize(st);
    assert(sqlite3_exec(db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK);
    assert(sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(db);
    std::error_code ec;
    assert(std::filesystem::file_size(dbPath, ec) > 2000ULL * 4096ULL);
}

void zeroDbPagesFromOffset4096(const std::filesystem::path& dbPath) {
    std::error_code ec;
    const uintmax_t sz = std::filesystem::file_size(dbPath, ec);
    assert(!ec && sz > 4096ULL);
    std::fstream f(dbPath, std::ios::binary | std::ios::in | std::ios::out);
    assert(f.good());
    f.seekp(4096, std::ios::beg);
    std::vector<char> zeros(65536, '\0');
    uintmax_t remaining = sz - 4096ULL;
    while (remaining > 0) {
        const size_t chunk = static_cast<size_t>(std::min<uintmax_t>(remaining, zeros.size()));
        f.write(zeros.data(), static_cast<std::streamsize>(chunk));
        assert(f.good());
        remaining -= chunk;
    }
    f.flush();
    assert(f.good());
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

void testMidSessionSqliteCorruptRecoveryAllOperations() {
    {
        TempDirGuard guard("rawlab-sqlite-midsess-presets-capi");
        const auto dataDir = guard.dir / "data";
        {
            auto initStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            (void)initStore;
        }
        seedLargePresetsDbPages(dataDir / "Presets" / "presets.db", 40000);

        sony2fuji_store* store = nullptr;
        assert(sony2fuji_store_open(pathToUtf8(dataDir).c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK);
        zeroDbPagesFromOffset4096(dataDir / "Presets" / "presets.db");

        const char* req = R"({"id":"55555555-5555-4555-8555-555555555555","name":"RecoveredCApiPreset","payload":{"payload_version":1,"scope_version":1,"source":{"identifier":"preset:55555555-5555-4555-8555-555555555555","is_raw":true,"processing_version":3,"recipe":null},"values":{"light.exposure":0.4}}})";
        sony2fuji_blob blob{};
        assert(sony2fuji_presets_upsert(store, req, &blob) == SONY2FUJI_STATUS_OK);
        assert(Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes)).at("action") == "created");
        sony2fuji_release_blob(&blob);
        assert(countCorruptFiles(dataDir / "Presets", "presets.db") >= 1);

        int32_t found = 0;
        assert(sony2fuji_presets_get(store, "RecoveredCApiPreset", 1, &found, &blob) == SONY2FUJI_STATUS_OK);
        assert(found == 1);
        sony2fuji_release_blob(&blob);
        sony2fuji_store_close(store);
    }

    {
        TempDirGuard guard("rawlab-sqlite-midsess-preset-bridge");
        const auto dataDir = guard.dir / "data";
        {
            auto initStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            (void)initStore;
        }
        seedLargePresetsDbPages(dataDir / "Presets" / "presets.db", 40000);

        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        zeroDbPagesFromOffset4096(dataDir / "Presets" / "presets.db");

        PresetCallbacks cbs;
        const auto outcome = store->savePresetWithJsonBridge(
            "RecoveredBridgePreset", false, false, std::nullopt, true, 3, nullptr,
            Json{{"light.exposure", 0.5}}, cbs);
        assert(outcome.action == "created");
        assert(countCorruptFiles(dataDir / "Presets", "presets.db") >= 1);
        const Json pDoc = Json::parse(readRaw(dataDir / "Presets" / "presets.json"));
        assert(pDoc.at("presets").size() == 1);
        assert(pDoc.at("presets")[0].at("name") == "RecoveredBridgePreset");
    }

    {
        TempDirGuard guard("rawlab-sqlite-midsess-edit-bridge");
        const auto dataDir = guard.dir / "data";
        {
            auto initStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            (void)initStore;
        }
        seedLargeEditsDbPages(dataDir / "Edits" / "edits.db", 40000);

        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        zeroDbPagesFromOffset4096(dataDir / "Edits" / "edits.db");

        store->syncEditWithJsonBridge(false, "/Recovered/Bridge.ARW",
            [](const EditStoreSqlite::EditSyncBridgeContext& ctx) {
                assert(!ctx.existingRecordJson.has_value());
                EditStoreSqlite::EditSyncBridgeUpdate upd;
                upd.identityJson = R"({"path":"/Recovered/Bridge.ARW","size":1024})";
                upd.canonicalStateJson = R"({"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.6}})";
                upd.rawRecordSlice = R"({"identity":{"path":"/Recovered/Bridge.ARW","size":1024},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.6}}})";
                upd.updatedAtMs = 1700000001000LL;
                return upd;
            });
        assert(countCorruptFiles(dataDir / "Edits", "edits.db") >= 1);
        EditRecordEntry e;
        assert(store->getEdit("/Recovered/Bridge.ARW", false, e));
        const Json eDoc = Json::parse(readRaw(dataDir / "Edits" / "edits.json"));
        assert(eDoc.at("records").contains("/Recovered/Bridge.ARW"));
    }

    {
        TempDirGuard guard("rawlab-sqlite-midsess-migrate");
        const auto dataDir = guard.dir / "data";
        {
            auto initStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
            (void)initStore;
        }
        seedLargeEditsDbPages(dataDir / "Edits" / "edits.db", 40000);
        seedLargePresetsDbPages(dataDir / "Presets" / "presets.db", 40000);

        sony2fuji_store* store = nullptr;
        assert(sony2fuji_store_open(pathToUtf8(dataDir).c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK);
        zeroDbPagesFromOffset4096(dataDir / "Edits" / "edits.db");
        zeroDbPagesFromOffset4096(dataDir / "Presets" / "presets.db");

        sony2fuji_blob migBlob{};
        assert(sony2fuji_store_migrate_legacy(store, &migBlob) == SONY2FUJI_STATUS_OK);
        const Json migJson = Json::parse(std::string(static_cast<const char*>(migBlob.data), migBlob.size_bytes));
        sony2fuji_release_blob(&migBlob);
        assert(!migJson.at("quarantined_edits").get<std::string>().empty());
        assert(!migJson.at("quarantined_presets").get<std::string>().empty());
        assert(countCorruptFiles(dataDir / "Edits", "edits.db") >= 1);
        assert(countCorruptFiles(dataDir / "Presets", "presets.db") >= 1);

        assert(sony2fuji_edits_upsert(store, "/PostMig/IMG.ARW", R"({"settings":{"exposure":0.3}})") == SONY2FUJI_STATUS_OK);
        sony2fuji_store_close(store);
    }
}

void testWindowsTombstoneThenMixedCaseBridgeSync() {
    TempDirGuard guard("rawlab-sqlite-win-tomb-bridge");
    const auto dataDir = guard.dir / "data";
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::Windows);

    store->upsertEdit("C:\\Photos\\IMG.ARW",
        R"({"Identity":{"Path":"C:\\Photos\\IMG.ARW","Length":100},"Look":"builtin:provia","Settings":{"SettingsVersion":2,"Values":[1,0,6500,0,1,0,0,0,1,0]}})");
    store->upsertProcessingMigration("C:\\Photos\\IMG.ARW",
        R"({"Status":"migrated","policyVersion":1,"targetVersion":3})");

    assert(store->deleteEdit("C:\\Photos\\IMG.ARW", true, false));

    bool sawExistingRecord = true;
    store->syncEditWithJsonBridge(true, "c:\\photos\\img.arw",
        [&](const EditStoreSqlite::EditSyncBridgeContext& ctx) {
            sawExistingRecord = ctx.existingRecordJson.has_value();
            assert(ctx.existingMigrationJson.has_value());
            EditStoreSqlite::EditSyncBridgeUpdate upd;
            upd.identityJson = R"({"Path":"c:\\photos\\img.arw","Length":200})";
            upd.canonicalStateJson = R"({"filmID":"builtin:astia","settings":{"settingsVersion":2,"exposure":0.4}})";
            upd.rawRecordSlice = R"({"Identity":{"Path":"c:\\photos\\img.arw","Length":200},"Look":"builtin:astia","Settings":{"SettingsVersion":2,"Values":[1,0,6500,0,1,0,0,0,1,0],"Exposure":0.4}})";
            upd.updatedMigrationJson = R"({"Status":"resynced","policyVersion":1,"targetVersion":3})";
            upd.updatedAtMs = 1700000002000LL;
            return upd;
        });
    assert(!sawExistingRecord);

    {
        sqlite3* rawDb = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dataDir / "Edits" / "edits.db").c_str(), &rawDb, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
        sqlite3_stmt* st = nullptr;
        assert(sqlite3_prepare_v2(rawDb,
            "SELECT count(*) FROM edit_records WHERE lookup_key = 'c:\\photos\\img.arw';", -1, &st, nullptr) == SQLITE_OK);
        assert(sqlite3_step(st) == SQLITE_ROW);
        assert(sqlite3_column_int(st, 0) == 1);
        sqlite3_finalize(st);

        assert(sqlite3_prepare_v2(rawDb,
            "SELECT count(*) FROM processing_migrations WHERE lookup_key = 'c:\\photos\\img.arw';", -1, &st, nullptr) == SQLITE_OK);
        assert(sqlite3_step(st) == SQLITE_ROW);
        assert(sqlite3_column_int(st, 0) == 1);
        sqlite3_finalize(st);
        sqlite3_close(rawDb);
    }

    EditRecordEntry e;
    assert(store->getEdit("c:\\photos\\img.arw", false, e));
    assert(!e.deletedTombstone);
    assert(Json::parse(e.canonicalStateJson).at("filmID") == "builtin:astia");

    const Json snap = Json::parse(store->exportEditsSnapshotJson());
    assert(snap.at("deleted").empty());
    assert(snap.at("records").size() == 1);
    assert(snap.at("processing_migrations").size() == 1);

    assert(store->deleteEdit("c:\\photos\\img.arw", true, false));
    assert(!store->getEdit("c:\\photos\\img.arw", false, e));
    assert(!store->getEdit("C:\\Photos\\IMG.ARW", false, e));
    assert(store->getEdit("c:\\photos\\img.arw", true, e) && e.deletedTombstone);
}

void testLargeStoreBridgeO1IncrementalSyncAndBackup() {
    TempDirGuard guard("rawlab-sqlite-large-bridge-o1");
    const auto dataDir = guard.dir / "data";
    const auto editsJsonPath = dataDir / "Edits" / "edits.json";

    Json recs = Json::object();
    for (int i = 0; i < 300; ++i) {
        const std::string p = "/Synthetic/Photo_" + std::to_string(i) + ".DNG";
        recs[p] = {
            {"identity", {{"path", p}, {"size", 4096}, {"modified", 750000000.0 + i}, {"fileNumber", 1000 + i}}},
            {"state", {{"filmID", ""}, {"settings", {{"exposure", 0.0}}}}},
        };
    }
    const std::string legacyRaw = Json{{"version", 1}, {"records", recs}}.dump();
    writeRaw(editsJsonPath, legacyRaw);

    {
        auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        assert(std::filesystem::exists(dataDir / "Edits" / "edits.json.bak"));
        assert(readRaw(dataDir / "Edits" / "edits.json.bak") == legacyRaw);
        assert(std::filesystem::exists(dataDir / "Edits" / "edits.json.migrated"));
    }

    for (int iter = 0; iter < 5; ++iter) {
        auto store = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
        const double expVal = 0.25 * (iter + 1);
        store->syncEditWithJsonBridge(false, "/Synthetic/Photo_0.DNG",
            [&](const EditStoreSqlite::EditSyncBridgeContext& ctx) {
                assert(ctx.existingRecordJson.has_value());
                EditStoreSqlite::EditSyncBridgeUpdate upd;
                upd.identityJson = R"({"path":"/Synthetic/Photo_0.DNG","size":4096,"modified":750000000.0,"fileNumber":1000})";
                upd.canonicalStateJson = Json{{"filmID", "builtin:provia"}, {"settings", {{"settingsVersion", 2}, {"exposure", expVal}}}}.dump();
                upd.rawRecordSlice = Json{
                    {"identity", {{"path", "/Synthetic/Photo_0.DNG"}, {"size", 4096}, {"modified", 750000000.0}, {"fileNumber", 1000}}},
                    {"state", {{"filmID", "builtin:provia"}, {"settings", {{"settingsVersion", 2}, {"exposure", expVal}}}}}
                }.dump();
                upd.updatedAtMs = 1700000000000LL + iter;
                return upd;
            });
    }

    assert(readRaw(editsJsonPath) == legacyRaw);
    auto verifyStore = EditStoreSqlite::openEditsOnly(dataDir, StorePlatform::MacOS);
    EditRecordEntry e0;
    assert(verifyStore->getEdit("/Synthetic/Photo_0.DNG", false, e0));
    const Json s0 = Json::parse(e0.canonicalStateJson);
    assert(s0.at("filmID") == "builtin:provia");
    assert(std::abs(s0.at("settings").at("exposure").get<double>() - 1.25) < 1e-9);
    EditRecordEntry e299;
    assert(verifyStore->getEdit("/Synthetic/Photo_299.DNG", false, e299));
}

void testWave2LocalMasksSpotHealPersistenceAndUnknownSlices() {
    const Json sampleMasks = {
        {"version", 1},
        {"masks", Json::array({
            {
                {"id", "mask-1"},
                {"name", "Sky"},
                {"enabled", true},
                {"inverted", false},
                {"amount", 1.0},
                {"op", 0},
                {"opacity", 1.0},
                {"auto_mask", false},
                {"erase", false},
                {"feather", 0.5},
                {"exposure", 0.35},
            }
        })},
    };
    const Json sampleHeal = {
        {"version", 1},
        {"ops", Json::array({
            {
                {"id", "heal-1"},
                {"kind", "heal"},
                {"mode", "manual"},
                {"feather", 0.25},
                {"opacity", 1.0},
                {"source_x", 0.2},
                {"source_y", 0.3},
                {"strokes", Json::array({{{"x", 0.5}, {"y", 0.5}, {"radius", 0.02}}})},
            }
        })},
    };

    for (StorePlatform plat : {StorePlatform::MacOS, StorePlatform::IOS, StorePlatform::Android}) {
        TempDirGuard guard("rawlab-sqlite-wave2-apple-android");
        const auto dataDir = guard.dir / "data";
        auto store = EditStoreSqlite::open(dataDir, plat);
        const std::string key = (plat == StorePlatform::Android)
            ? "content://media/external/wave2_1"
            : "/Photos/Wave2.ARW";

        const Json initialRec = {
            {"identity", {{"path", key}, {"size", 1024}}},
            {"state", {
                {"filmID", "builtin:provia"},
                {"masterRecipeID", nullptr},
                {"settings", {
                    {"settingsVersion", 2},
                    {"exposure", 0.25},
                    {"localMasks", sampleMasks},
                    {"spotHeal", sampleHeal},
                    {"schemaVersion", 22},
                    {"futureV24Key", "new-unk"},
                }},
            }},
            {"unknown_slices", {
                {"settings", {
                    {"futureV23Key", 123},
                    {"localMasks", {{"version", 1}, {"masks", Json::array({{{"id", "stale"}}})}}},
                    {"spotHeal", {{"version", 1}, {"ops", Json::array()}}},
                    {"schemaVersion", 22},
                }},
            }},
        };
        store->upsertEdit(key, initialRec.dump());

        EditRecordEntry e1;
        assert(store->getEdit(key, false, e1));
        const Json st1 = Json::parse(e1.canonicalStateJson).at("settings");
        assert(st1.at("localMasks") == sampleMasks);
        assert(st1.at("spotHeal") == sampleHeal);
        assert(st1.at("schemaVersion") == 22);

        const Json unk1 = Json::parse(e1.unknownSlicesJson);
        assert(unk1.at("settings").at("futureV23Key") == 123);
        assert(unk1.at("settings").at("futureV24Key") == "new-unk");
        assert(!unk1.at("settings").contains("localMasks"));
        assert(!unk1.at("settings").contains("spotHeal"));
        assert(!unk1.at("settings").contains("schemaVersion"));

        const Json clearedNullRec = {
            {"identity", {{"path", key}, {"size", 1024}}},
            {"state", {
                {"filmID", "builtin:provia"},
                {"masterRecipeID", nullptr},
                {"settings", {
                    {"settingsVersion", 2},
                    {"exposure", 0.25},
                    {"localMasks", nullptr},
                    {"spotHeal", nullptr},
                    {"schemaVersion", nullptr},
                }},
            }},
            {"unknown_slices", {
                {"settings", {
                    {"futureV23Key", 123},
                    {"localMasks", sampleMasks},
                    {"spotHeal", sampleHeal},
                    {"schemaVersion", 22},
                }},
            }},
        };
        store->upsertEdit(key, clearedNullRec.dump());

        EditRecordEntry e2;
        assert(store->getEdit(key, false, e2));
        const Json st2 = Json::parse(e2.canonicalStateJson).at("settings");
        assert(!st2.contains("localMasks"));
        assert(!st2.contains("spotHeal"));
        assert(!st2.contains("schemaVersion"));
        const Json unk2 = Json::parse(e2.unknownSlicesJson);
        assert(unk2.at("settings").at("futureV23Key") == 123);
        assert(!unk2.at("settings").contains("localMasks"));
        assert(!unk2.at("settings").contains("spotHeal"));
        assert(!unk2.at("settings").contains("schemaVersion"));

        const Json clearedOmittedRec = {
            {"identity", {{"path", key}, {"size", 1024}}},
            {"state", {
                {"filmID", "builtin:provia"},
                {"masterRecipeID", nullptr},
                {"settings", {
                    {"settingsVersion", 2},
                    {"exposure", 0.1},
                }},
            }},
            {"unknown_slices", {
                {"settings", {
                    {"localMasks", sampleMasks},
                    {"spotHeal", sampleHeal},
                    {"schemaVersion", 22},
                }},
            }},
        };
        store->upsertEdit(key, clearedOmittedRec.dump());

        EditRecordEntry e3;
        assert(store->getEdit(key, false, e3));
        const Json st3 = Json::parse(e3.canonicalStateJson).at("settings");
        assert(!st3.contains("localMasks"));
        assert(!st3.contains("spotHeal"));
        const Json unk3 = Json::parse(e3.unknownSlicesJson);
        assert(!unk3.contains("settings"));
    }

    {
        TempDirGuard guard("rawlab-sqlite-wave2-android-props");
        const auto dataDir = guard.dir / "data";
        const std::string photoId = "content://media/external/wave2_props";
        const Json v3Settings = {
            {"film", "builtin:provia"},
            {"strength", 1.0},
            {"exposure", 0.3},
            {"exposureMode", 0},
            {"highlights", 0.0},
            {"shadows", 0.0},
            {"contrast", 1.0},
            {"toneCurve", 0.0},
            {"saturation", 1.0},
            {"sharpening", 0.0},
            {"customWb", false},
            {"temperature", 6500.0},
            {"tint", 0.0},
            {"recipeID", nullptr},
            {"displayChromaDenoise", 0},
            {"hsl", std::vector<double>(24, 0.0)},
            {"tone", {{"blackPoint", 0.0}, {"whitePoint", 0.0}, {"vibrance", 0.0}}},
            {"denoise", {{"enabled", false}, {"luma", 0.0}, {"chroma", 46.0}, {"coarse", 50.0}}},
            {"effects", {{"vignetteAmount", 0.0}, {"vignetteMidpoint", 50.0}, {"vignetteRoundness", 0.0}, {"vignetteFeather", 50.0}, {"vignetteHighlights", 0.0}, {"grainAmount", 0.0}, {"grainSize", 25.0}, {"grainRoughness", 50.0}}},
            {"lens", {{"distortion", false}, {"tca", false}, {"autoCrop", true}, {"manual", false}, {"profileId", nullptr}}},
            {"geometry", {{"cropX", 0.0}, {"cropY", 0.0}, {"cropWidth", 1.0}, {"cropHeight", 1.0}, {"quarterTurns", 0}, {"flipHorizontal", false}, {"flipVertical", false}, {"straightenDegrees", 0.0}, {"perspectiveHorizontal", 0.0}, {"perspectiveVertical", 0.0}}},
            {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
            {"localMasks", sampleMasks},
            {"spotHeal", sampleHeal},
            {"schemaVersion", 22},
            {"futureV23Key", 123},
        };
        const Json envelope = {
            {"format", "photo_edit"},
            {"version", 3},
            {"settings", v3Settings},
        };
        const std::string props = "format.version=1\nrecord." + base64UrlNoPad(photoId) +
            ".values=v3:" + envelope.dump() + "\n";
        writeRaw(dataDir / "Edits" / "edits.properties", props);

        auto store = EditStoreSqlite::open(dataDir, StorePlatform::Android);
        EditRecordEntry e;
        assert(store->getEdit(photoId, false, e));
        const Json st = Json::parse(e.canonicalStateJson).at("settings");
        assert(st.at("localMasks") == sampleMasks);
        assert(st.at("spotHeal") == sampleHeal);
        assert(st.at("schemaVersion") == 22);
        const Json unk = Json::parse(e.unknownSlicesJson);
        assert(unk.at("settings").at("futureV23Key") == 123);
        assert(!unk.at("settings").contains("localMasks"));
        assert(!unk.at("settings").contains("spotHeal"));
        assert(!unk.at("settings").contains("schemaVersion"));
    }

    {
        TempDirGuard guard("rawlab-sqlite-wave2-windows");
        const auto dataDir = guard.dir / "data";
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::Windows);

        const std::string winKey = "C:\\Photos\\Wave2Win.ARW";
        const Json winRec = {
            {"Identity", {{"Path", winKey}, {"Length", 2048}}},
            {"Look", "builtin:astia"},
            {"Settings", {
                {"SettingsVersion", 2},
                {"Values", Json::array({1.0, 0.2, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
                {"ExposureMode", 0},
                {"CameraWhiteBalance", true},
                {"LocalMasks", sampleMasks},
                {"SpotHeal", sampleHeal},
                {"SchemaVersion", 22},
                {"FutureWinV24", "win-unk"},
            }},
            {"unknown_slices", {
                {"settings", {
                    {"futureV23Key", 123},
                    {"LocalMasks", {{"version", 1}, {"masks", Json::array({{{"id", "stale"}}})}}},
                    {"SpotHeal", {{"version", 1}, {"ops", Json::array()}}},
                    {"SchemaVersion", 22},
                }},
            }},
        };
        store->upsertEdit(winKey, winRec.dump());

        EditRecordEntry e;
        assert(store->getEdit("c:\\photos\\wave2win.arw", false, e));
        const Json st = Json::parse(e.canonicalStateJson).at("settings");
        assert(st.at("localMasks") == sampleMasks);
        assert(st.at("spotHeal") == sampleHeal);
        assert(st.at("schemaVersion") == 22);
        const Json unk = Json::parse(e.unknownSlicesJson);
        assert(unk.at("settings").at("futureV23Key") == 123);
        assert(unk.at("settings").at("FutureWinV24") == "win-unk");
        assert(!unk.at("settings").contains("LocalMasks"));
        assert(!unk.at("settings").contains("SpotHeal"));
        assert(!unk.at("settings").contains("SchemaVersion"));

        store->syncEditWithJsonBridge(true, "c:\\photos\\wave2win.arw",
            [&](const EditStoreSqlite::EditSyncBridgeContext& ctx) {
                assert(ctx.existingRecordJson.has_value());
                const Json existing = Json::parse(*ctx.existingRecordJson);
                const Json& existingSettings = existing.at("Settings");
                assert(existingSettings.at("LocalMasks") == sampleMasks);
                assert(existingSettings.at("SpotHeal") == sampleHeal);
                assert(existingSettings.at("SchemaVersion") == 22);

                EditStoreSqlite::EditSyncBridgeUpdate upd;
                upd.identityJson = existing.at("Identity").dump();
                upd.canonicalStateJson = e.canonicalStateJson;
                upd.rawRecordSlice = existing.dump();
                upd.updatedAtMs = 1700000012345LL;
                return upd;
            });

        const Json winCleared = {
            {"Identity", {{"Path", winKey}, {"Length", 2048}}},
            {"Look", "builtin:astia"},
            {"Settings", {
                {"SettingsVersion", 2},
                {"Values", Json::array({1.0, 0.2, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
                {"LocalMasks", nullptr},
                {"SpotHeal", nullptr},
                {"SchemaVersion", nullptr},
            }},
            {"unknown_slices", {
                {"settings", {
                    {"futureV23Key", 123},
                    {"LocalMasks", sampleMasks},
                    {"SpotHeal", sampleHeal},
                    {"SchemaVersion", 22},
                }},
            }},
        };
        store->upsertEdit(winKey, winCleared.dump());

        EditRecordEntry eCleared;
        assert(store->getEdit(winKey, false, eCleared));
        const Json stCleared = Json::parse(eCleared.canonicalStateJson).at("settings");
        assert(!stCleared.contains("localMasks"));
        assert(!stCleared.contains("spotHeal"));
        assert(!stCleared.contains("schemaVersion"));
        const Json unkCleared = Json::parse(eCleared.unknownSlicesJson);
        assert(unkCleared.at("settings").at("futureV23Key") == 123);
        assert(!unkCleared.at("settings").contains("LocalMasks"));
        assert(!unkCleared.at("settings").contains("SpotHeal"));
        assert(!unkCleared.at("settings").contains("SchemaVersion"));

        {
            const std::string modeKey = "C:\\Photos\\ai_mode_win.arw";
            const Json winQuality = {
                {"Identity", {{"Path", modeKey}, {"Length", 4096}}},
                {"Look", "builtin:astia"},
                {"Settings", {
                    {"SettingsVersion", 2},
                    {"Values", Json::array({1.0, 0.2, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
                    {"AIDenoiseEnabled", true},
                    {"AIDenoiseMode", "quality"},
                    {"futureOrthogonalKey", "keep-me"},
                }},
            };
            store->upsertEdit(modeKey, winQuality.dump());
            EditRecordEntry eQuality;
            assert(store->getEdit(modeKey, false, eQuality));
            const Json stQ = Json::parse(eQuality.canonicalStateJson).at("settings");
            assert(stQ.at("aiDenoiseMode") == "quality");
            const Json unkQ = Json::parse(eQuality.unknownSlicesJson);
            assert(!unkQ.at("settings").contains("AIDenoiseMode"));
            assert(unkQ.at("settings").at("futureOrthogonalKey") == "keep-me");

            const Json winFast = {
                {"Identity", {{"Path", modeKey}, {"Length", 4096}}},
                {"Look", "builtin:astia"},
                {"Settings", {
                    {"SettingsVersion", 2},
                    {"Values", Json::array({1.0, 0.2, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
                    {"AIDenoiseEnabled", true},
                }},
                {"unknown_slices", unkQ},
            };
            store->upsertEdit(modeKey, winFast.dump());
            EditRecordEntry eFast;
            assert(store->getEdit(modeKey, false, eFast));
            const Json stF = Json::parse(eFast.canonicalStateJson).at("settings");
            assert(!stF.contains("aiDenoiseMode"));
            const Json unkF = Json::parse(eFast.unknownSlicesJson);
            assert(!unkF.contains("settings") || !unkF.at("settings").contains("AIDenoiseMode"));
            assert(unkF.at("settings").at("futureOrthogonalKey") == "keep-me");
        }
    }
}

void testAndroidStructuredRawDetailMigration() {
    TempDirGuard guard("rawlab-sqlite-android-rawdetail");
    const auto dataDir = guard.dir / "data";
    auto makeEnvelope = [](int64_t procVer, const Json* rawDetailVal) {
        Json s = {
            {"film", "neutral"},
            {"strength", 1.0},
            {"exposure", 0.0},
            {"exposureMode", 1},
            {"highlights", 0.0},
            {"shadows", 0.0},
            {"contrast", 1.0},
            {"toneCurve", 0.0},
            {"saturation", 1.0},
            {"sharpening", 0.0},
            {"customWb", false},
            {"temperature", 6500.0},
            {"tint", 0.0},
            {"recipeID", nullptr},
            {"displayChromaDenoise", 0},
            {"hsl", std::vector<double>(24, 0.0)},
            {"tone", {{"blackPoint", 0.0}, {"whitePoint", 0.0}, {"vibrance", 0.0}}},
            {"denoise", {{"enabled", false}, {"luma", 0.0}, {"chroma", 46.0}, {"coarse", 50.0}}},
            {"effects", {{"vignetteAmount", 0.0}, {"vignetteMidpoint", 50.0}, {"vignetteRoundness", 0.0}, {"vignetteFeather", 50.0}, {"vignetteHighlights", 0.0}, {"grainAmount", 0.0}, {"grainSize", 25.0}, {"grainRoughness", 50.0}}},
            {"lens", {{"distortion", false}, {"tca", false}, {"autoCrop", true}, {"manual", false}, {"profileId", nullptr}}},
            {"geometry", {{"cropX", 0.0}, {"cropY", 0.0}, {"cropWidth", 1.0}, {"cropHeight", 1.0}, {"quarterTurns", 0}, {"flipHorizontal", false}, {"flipVertical", false}, {"straightenDegrees", 0.0}, {"perspectiveHorizontal", 0.0}, {"perspectiveVertical", 0.0}}},
            {"processing", {{"family", "rawlab"}, {"version", procVer}, {"quality", "standard"}}},
        };
        if (rawDetailVal != nullptr) s["rawDetail"] = *rawDetailVal;
        return Json{{"format", "photo_edit"}, {"version", 3}, {"settings", std::move(s)}};
    };

    const std::string idV4Off = "content://media/external/v4_off";
    const std::string idV3Stale = "content://media/external/v3_stale";
    const std::string idBadType = "content://media/external/bad_rawdetail";
    const std::string idOverflow = "content://media/external/v5_overflow";
    const Json jFalse = false;
    const Json jBad = "off";
    const std::string props = "format.version=1\n"
        "record." + base64UrlNoPad(idV4Off) + ".values=v3:" + makeEnvelope(4, &jFalse).dump() + "\n"
        "record." + base64UrlNoPad(idV3Stale) + ".values=v3:" + makeEnvelope(3, &jFalse).dump() + "\n"
        "record." + base64UrlNoPad(idBadType) + ".values=v3:" + makeEnvelope(4, &jBad).dump() + "\n"
        "record." + base64UrlNoPad(idOverflow) + ".values=v3:" + makeEnvelope(int64_t{4294967301LL}, nullptr).dump() + "\n";
    writeRaw(dataDir / "Edits" / "edits.properties", props);

    auto store = EditStoreSqlite::open(dataDir, StorePlatform::Android);
    EditRecordEntry e;
    assert(store->getEdit(idV4Off, false, e) && !e.isUnusable);
    const Json stOff = Json::parse(e.canonicalStateJson).at("settings");
    assert(stOff.contains("rawDetail") && stOff.at("rawDetail") == false);
    const Json unkOff = Json::parse(e.unknownSlicesJson);
    assert(!unkOff.contains("settings") || !unkOff.at("settings").contains("rawDetail"));

    assert(store->getEdit(idV3Stale, false, e) && !e.isUnusable);
    const Json stV3 = Json::parse(e.canonicalStateJson).at("settings");
    assert(!stV3.contains("rawDetail"));
    const Json unkV3 = Json::parse(e.unknownSlicesJson);
    assert(!unkV3.contains("settings") || !unkV3.at("settings").contains("rawDetail"));

    assert(store->getEdit(idBadType, false, e) && e.isUnusable);
    assert(store->getEdit(idOverflow, false, e) && e.isUnusable);
}

void testSnapshotSchemaV1ToV2MigrationIdempotent() {
    TempDirGuard guard("rawlab-sqlite-snap-v1-v2");
    const auto dataDir = guard.dir / "data";
    const auto dbPath = dataDir / "Edits" / "edits.db";
    std::filesystem::create_directories(dbPath.parent_path());

    {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
        const char* v1Ddl =
            "CREATE TABLE store_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
            "CREATE TABLE edit_records ("
            "  photo_key TEXT PRIMARY KEY, lookup_key TEXT NOT NULL, platform_kind TEXT NOT NULL,"
            "  identity_json TEXT NOT NULL, canonical_state_json TEXT NOT NULL, unknown_slices_json TEXT NOT NULL,"
            "  is_unusable INTEGER NOT NULL DEFAULT 0, deleted_tombstone INTEGER NOT NULL DEFAULT 0,"
            "  updated_at_ms INTEGER NOT NULL, raw_unusable_blob TEXT"
            ");"
            "CREATE TABLE processing_migrations (photo_key TEXT PRIMARY KEY, lookup_key TEXT NOT NULL, migration_json TEXT NOT NULL);"
            "INSERT INTO store_meta(key, value) VALUES('schema_version', '1');"
            "INSERT INTO store_meta(key, value) VALUES('notify_seq', '7');"
            "INSERT INTO store_meta(key, value) VALUES('legacy_migrated', '1');"
            "INSERT INTO store_meta(key, value) VALUES('root_unknown_json', '{\"customKeep\":123}');"
            "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, is_unusable, deleted_tombstone, updated_at_ms) "
            "  VALUES('/V1/A.ARW', '/V1/A.ARW', 'macos', '{\"path\":\"/V1/A.ARW\"}', '{\"filmID\":\"builtin:provia\",\"settings\":{\"settingsVersion\":2,\"exposure\":0.4}}', '{}', 0, 0, 1700000000000);"
            "INSERT INTO processing_migrations(photo_key, lookup_key, migration_json) "
            "  VALUES('/V1/A.ARW', '/V1/A.ARW', '{\"status\":\"migrated\"}');";
        char* err = nullptr;
        assert(sqlite3_exec(db, v1Ddl, nullptr, nullptr, &err) == SQLITE_OK);
        sqlite3_close(db);
    }

    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        assert(store->notifySequence(StoreDomain::Edits) == 8);
        assert(std::stoull(readRaw(dataDir / "Edits" / ".edits.notify")) == 8);

        EditRecordEntry rec;
        assert(store->getEdit("/V1/A.ARW", false, rec) && !rec.isUnusable);
        assert(Json::parse(rec.canonicalStateJson).at("settings").at("exposure") == 0.4);
        std::string mig;
        assert(store->getProcessingMigration("/V1/A.ARW", mig));
        assert(Json::parse(mig).at("status") == "migrated");

        const Json exported = Json::parse(store->exportEditsSnapshotJson());
        assert(exported.at("snapshot_count") == 0);
        assert(exported.at("root_unknown").at("customKeep") == 123);
    }

    {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
        auto queryText = [&](const char* sql) {
            sqlite3_stmt* st = nullptr;
            assert(sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK);
            assert(sqlite3_step(st) == SQLITE_ROW);
            std::string val(reinterpret_cast<const char*>(sqlite3_column_text(st, 0)));
            sqlite3_finalize(st);
            return val;
        };
        auto queryInt = [&](const char* sql) {
            sqlite3_stmt* st = nullptr;
            assert(sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK);
            assert(sqlite3_step(st) == SQLITE_ROW);
            int val = sqlite3_column_int(st, 0);
            sqlite3_finalize(st);
            return val;
        };
        assert(queryText("SELECT value FROM store_meta WHERE key='schema_version';") == "2");
        assert(queryInt("SELECT count(*) FROM sqlite_master WHERE type='table' AND name='edit_snapshots';") == 1);
        assert(queryInt("SELECT count(*) FROM sqlite_master WHERE type='index' AND name IN ('idx_edit_snapshots_photo_rendition','idx_edit_snapshots_unique_name');") == 2);
        sqlite3_close(db);
    }
    {
        auto store2 = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        assert(store2->notifySequence(StoreDomain::Edits) == 8);
    }

    {
        TempDirGuard badGuard("rawlab-sqlite-snap-v99");
        const auto badData = badGuard.dir / "data";
        {
            auto s = EditStoreSqlite::open(badData, StorePlatform::MacOS);
            (void)s;
        }
        const auto badDbPath = badData / "Edits" / "edits.db";
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(badDbPath).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        assert(sqlite3_exec(db, "UPDATE store_meta SET value='99' WHERE key='schema_version';", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);
        const std::string bytesBefore = readRaw(badDbPath);
        bool rejected = false;
        try {
            (void)EditStoreSqlite::open(badData, StorePlatform::MacOS);
        } catch (const StoreError& err) {
            rejected = std::string(err.what()).find("99") != std::string::npos;
        }
        assert(rejected && readRaw(badDbPath) == bytesBefore);
        for (const auto& entry : std::filesystem::directory_iterator(badData / "Edits")) {
            assert(pathToUtf8(entry.path().filename()).find(".corrupt-") == std::string::npos);
        }
    }
}

void testSnapshotSdrHdrIndependenceAndV4RawDetail() {
    TempDirGuard guard("rawlab-sqlite-snap-rendition");
    const auto dataDir = guard.dir / "data";
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);

    const Json sdrReq = {
        {"photo_key", "/Photos/Snap.ARW"},
        {"rendition", "sdr"},
        {"name", "  Look  A\xC2\xA0"},
        {"schema_version", 23},
        {"payload", {
            {"filmID", "builtin:classic_chrome"},
            {"masterRecipeID", nullptr},
            {"settings", {
                {"settingsVersion", 2},
                {"processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", 4}}},
                {"rawDetail", false},
                {"exposure", -0.0},
                {"hdr", {{"mode", "sdr"}, {"exposure_ev", -0.5}}},
            }},
        }},
    };
    const Json sdrCreated = Json::parse(store->createEditSnapshotJson(sdrReq.dump()));
    const std::string sdrId = sdrCreated.at("snapshot_id").get<std::string>();
    assert(sdrCreated.at("name") == "Look  A");
    assert(sdrCreated.at("rendition") == "sdr");
    assert(sdrCreated.at("payload").at("settings").at("processing").at("version") == 4);
    assert(sdrCreated.at("payload").at("settings").at("rawDetail") == false);
    assert(!sdrCreated.at("payload").at("settings").contains("hdr"));
    assert(!std::signbit(sdrCreated.at("payload").at("settings").at("exposure").get<double>()));

    const Json hdrReq = {
        {"photo_key", "/Photos/Snap.ARW"},
        {"rendition", "hdr"},
        {"name", "Look  A"},
        {"schema_version", 23},
        {"payload", {
            {"filmID", "builtin:velvia"},
            {"masterRecipeID", nullptr},
            {"settings", {
                {"settingsVersion", 2},
                {"processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", 4}}},
                {"hdr", {{"mode", "hdr"}, {"hdr_processing_version", 10}, {"exposure_ev", 0.75}}},
            }},
        }},
    };
    const Json hdrCreated = Json::parse(store->createEditSnapshotJson(hdrReq.dump()));
    const std::string hdrId = hdrCreated.at("snapshot_id").get<std::string>();
    assert(hdrId != sdrId);

    bool threwDup = false;
    try {
        (void)store->createEditSnapshotJson(sdrReq.dump());
    } catch (const StoreError& e) {
        threwDup = (e.status == 2);
    }
    assert(threwDup);

    const Json listSdr = Json::parse(store->listEditSnapshotsJson("/Photos/Snap.ARW", "sdr"));
    assert(listSdr.at("rendition") == "sdr");
    assert(listSdr.at("snapshots").size() == 1);
    assert(listSdr.at("snapshots")[0].at("snapshot_id") == sdrId);

    const Json listHdr = Json::parse(store->listEditSnapshotsJson("/Photos/Snap.ARW", "hdr"));
    assert(listHdr.at("rendition") == "hdr");
    assert(listHdr.at("snapshots").size() == 1);
    assert(listHdr.at("snapshots")[0].at("snapshot_id") == hdrId);

    const Json listBoth = Json::parse(store->listEditSnapshotsJson("/Photos/Snap.ARW", ""));
    assert(listBoth.at("rendition").is_null());
    assert(listBoth.at("snapshots").size() == 2);

    const Json v5SnapReq = {
        {"photo_key", "/Photos/Snap.ARW"}, {"rendition", "sdr"}, {"name", "GoodV5"},
        {"payload", {{"settings", {{"settingsVersion", 2}, {"processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", 5}}}}}}}
    };
    const Json v5Created = Json::parse(store->createEditSnapshotJson(v5SnapReq.dump()));
    assert(store->deleteEditSnapshot(v5Created.at("snapshot_id").get<std::string>()));

    for (const Json& badReq : {
        Json{{"photo_key", "/Photos/Snap.ARW"}, {"rendition", "sdr"}, {"name", "BadV6"},
             {"payload", {{"settings", {{"settingsVersion", 2}, {"processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", 6}}}}}}}},
        Json{{"photo_key", "/Photos/Snap.ARW"}, {"rendition", "sdr"}, {"name", "BadV5Overflow"},
             {"payload", {{"settings", {{"settingsVersion", 2}, {"processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", int64_t{4294967301LL}}}}}}}}},
        Json{{"photo_key", "/Photos/Snap.ARW"}, {"rendition", "sdr"}, {"name", "BadSdrActiveHdr"},
             {"payload", {{"settings", {{"settingsVersion", 2}, {"hdr", {{"mode", "hdr"}}}}}}}},
        Json{{"photo_key", "/Photos/Snap.ARW"}, {"rendition", "hdr"}, {"name", "BadHdrNoObj"},
             {"payload", {{"settings", {{"settingsVersion", 2}, {"exposure", 0.2}}}}}},
    }) {
        bool rejected = false;
        try {
            (void)store->createEditSnapshotJson(badReq.dump());
        } catch (const StoreError& e) {
            rejected = (e.status == 2);
        }
        assert(rejected);
    }

    const Json renamed = Json::parse(store->renameEditSnapshotJson(sdrId, "Renamed SDR"));
    assert(renamed.at("name") == "Renamed SDR");
    assert(store->deleteEditSnapshot(sdrId));
    assert(Json::parse(store->listEditSnapshotsJson("/Photos/Snap.ARW", "sdr")).at("snapshots").empty());
    assert(Json::parse(store->listEditSnapshotsJson("/Photos/Snap.ARW", "hdr")).at("snapshots").size() == 1);

    TempDirGuard winGuard("rawlab-sqlite-snap-win");
    auto winStore = EditStoreSqlite::open(winGuard.dir / "data", StorePlatform::Windows);
    const Json winReq = {
        {"photo_key", "C:\\Photos\\WinSnap.ARW"},
        {"rendition", "sdr"},
        {"name", "Win Look"},
        {"payload", {
            {"Look", "builtin:astia"},
            {"Settings", {
                {"SettingsVersion", 2},
                {"Values", Json::array({1.0, 0.25, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
                {"Processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", 4}}},
                {"RawDetail", false},
            }},
        }},
    };
    const Json winCreated = Json::parse(winStore->createEditSnapshotJson(winReq.dump()));
    assert(winCreated.at("payload").at("filmID") == "builtin:astia");
    assert(winCreated.at("payload").at("settings").at("processing").at("version") == 4);
    assert(winCreated.at("payload").at("settings").at("rawDetail") == false);
    assert(Json::parse(winStore->listEditSnapshotsJson("c:\\photos\\winsnap.arw", "sdr")).at("snapshots").size() == 1);
    bool winDup = false;
    try {
        Json dupWinReq = winReq;
        dupWinReq["photo_key"] = "c:\\photos\\winsnap.arw";
        (void)winStore->createEditSnapshotJson(dupWinReq.dump());
    } catch (const StoreError& e) {
        winDup = (e.status == 2);
    }
    assert(winDup);
}

void testReconcileExternalEditsJsonPreservesSnapshots() {
    for (bool isWindows : {false, true}) {
        TempDirGuard guard(isWindows ? "rawlab-sqlite-reconcile-win" : "rawlab-sqlite-reconcile-mac");
        const auto dataDir = guard.dir / "data";
        const auto editsJson = dataDir / "Edits" / "edits.json";
        const std::string photoKey = isWindows ? "C:\\Photos\\Sync.ARW" : "/Photos/Sync.ARW";

        if (isWindows) {
            writeRaw(editsJson, Json{
                {"Version", 1},
                {"Records", {{photoKey, {{"Identity", {{"Path", photoKey}, {"Length", 100}}}, {"Look", nullptr},
                                          {"Settings", {{"SettingsVersion", 2}, {"Values", Json::array({1, 0, 6500, 0, 1, 0, 0, 0, 1, 0})}}}}}}},
            }.dump());
        } else {
            writeRaw(editsJson, Json{
                {"version", 1},
                {"records", {{photoKey, {{"identity", {{"path", photoKey}, {"size", 100}}},
                                          {"state", {{"filmID", ""}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.1}}}}}}}}},
            }.dump());
        }

        auto store = EditStoreSqlite::open(dataDir, isWindows ? StorePlatform::Windows : StorePlatform::MacOS);
        const std::string sdrId = Json::parse(store->createEditSnapshotJson(Json{
            {"photo_key", photoKey},
            {"rendition", "sdr"},
            {"name", "Keep Me SDR"},
            {"payload", {{"settings", {{"settingsVersion", 2}, {"exposure", 0.5}}}}},
        }.dump())).at("snapshot_id").get<std::string>();
        const std::string hdrId = Json::parse(store->createEditSnapshotJson(Json{
            {"photo_key", photoKey},
            {"rendition", "hdr"},
            {"name", "Keep Me HDR"},
            {"payload", {{"settings", {{"settingsVersion", 2}, {"hdr", {{"mode", "hdr"}, {"exposure_ev", 0.6}}}}}}},
        }.dump())).at("snapshot_id").get<std::string>();

        if (isWindows) {
            writeRaw(editsJson, Json{
                {"Version", 1},
                {"Records", {{photoKey, {{"Identity", {{"Path", photoKey}, {"Length", 100}}}, {"Look", "builtin:velvia"},
                                          {"Settings", {{"SettingsVersion", 2}, {"Values", Json::array({1, 0.9, 6500, 0, 1, 0, 0, 0, 1, 0})}}}}}}},
            }.dump());
        } else {
            writeRaw(editsJson, Json{
                {"version", 1},
                {"records", {{photoKey, {{"identity", {{"path", photoKey}, {"size", 100}}},
                                          {"state", {{"filmID", "builtin:velvia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.9}}}}}}}}},
            }.dump());
        }

        store->syncEditWithJsonBridge(isWindows, photoKey, [&](const EditStoreSqlite::EditSyncBridgeContext& ctx) {
            assert(ctx.existingRecordJson.has_value());
            const Json existing = Json::parse(*ctx.existingRecordJson);
            EditStoreSqlite::EditSyncBridgeUpdate upd;
            if (isWindows) {
                assert(existing.at("Look") == "builtin:velvia");
                upd.identityJson = existing.at("Identity").dump();
                upd.canonicalStateJson = R"({"filmID":"builtin:velvia","settings":{"settingsVersion":2,"exposure":0.95}})";
                Json modified = existing;
                modified["Settings"]["Values"][1] = 0.95;
                upd.rawRecordSlice = modified.dump();
            } else {
                assert(existing.at("state").at("filmID") == "builtin:velvia");
                upd.identityJson = existing.at("identity").dump();
                upd.canonicalStateJson = R"({"filmID":"builtin:velvia","settings":{"settingsVersion":2,"exposure":0.95}})";
                Json modified = existing;
                modified["state"]["settings"]["exposure"] = 0.95;
                upd.rawRecordSlice = modified.dump();
            }
            upd.updatedAtMs = 1700000005000LL;
            return upd;
        });

        EditRecordEntry rec;
        assert(store->getEdit(photoKey, false, rec));
        assert(std::abs(Json::parse(rec.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.95) < 1e-9);
        std::string gotSdr, gotHdr;
        assert(store->getEditSnapshotJson(sdrId, gotSdr));
        assert(store->getEditSnapshotJson(hdrId, gotHdr));
        assert(Json::parse(gotSdr).at("name") == "Keep Me SDR");
        assert(Json::parse(gotHdr).at("name") == "Keep Me HDR");
    }
}

void testCorruptSnapshotIsolationAndRecovery() {
    TempDirGuard guard("rawlab-sqlite-snap-corrupt");
    const auto dataDir = guard.dir / "data";
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    const std::string photoKey = "/Photos/CorruptMix.ARW";

    store->upsertEdit(photoKey, R"({"identity":{"path":"/Photos/CorruptMix.ARW"},"state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.3}}})");
    const std::string healthyId = Json::parse(store->createEditSnapshotJson(Json{
        {"photo_key", photoKey},
        {"rendition", "sdr"},
        {"name", "Healthy Look"},
        {"payload", {{"settings", {{"settingsVersion", 2}, {"exposure", 0.5}}}}},
    }.dump())).at("snapshot_id").get<std::string>();

    const std::string badJsonId = "11111111-1111-4111-8111-111111111111";
    const std::string dupKeyId  = "22222222-2222-4222-8222-222222222222";
    const std::string arrayId   = "33333333-3333-4333-8333-333333333333";
    const std::string nanId     = "44444444-4444-4444-8444-444444444444";
    const std::string utf8Id    = "55555555-5555-4555-8555-555555555555";
    const std::string nfdId     = "66666666-6666-4666-8666-666666666666";
    const std::string hdrBadId  = "77777777-7777-4777-8777-777777777777";
    const std::string getBadId  = "88888888-8888-4888-8888-888888888888";

    {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dataDir / "Edits" / "edits.db").c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        auto insertBad = [&](const std::string& sid, const std::string& rend, const std::string& name, const std::string& payload) {
            sqlite3_stmt* st = nullptr;
            assert(sqlite3_prepare_v2(db,
                "INSERT INTO edit_snapshots(snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, created_at, updated_at, is_unusable, raw_unusable_blob) "
                "VALUES(?1, ?2, ?2, ?3, ?4, 23, ?5, 1000, 1000, 0, NULL);",
                -1, &st, nullptr) == SQLITE_OK);
            sqlite3_bind_text(st, 1, sid.c_str(), static_cast<int>(sid.size()), SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, photoKey.c_str(), static_cast<int>(photoKey.size()), SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, rend.c_str(), static_cast<int>(rend.size()), SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, name.c_str(), static_cast<int>(name.size()), SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 5, payload.c_str(), static_cast<int>(payload.size()), SQLITE_TRANSIENT);
            assert(sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        };
        insertBad(badJsonId, "sdr", "BrokenJson", "{not valid json");
        insertBad(dupKeyId,  "sdr", "DupKey",     R"({"settings":{"settingsVersion":2,"exposure":0.1,"exposure":0.2}})");
        insertBad(arrayId,   "sdr", "NonObj",     "[]");
        insertBad(nanId,     "sdr", "NanToken",   R"({"settings":{"settingsVersion":2,"exposure":NaN}})");
        insertBad(utf8Id,    "sdr", "Bad\xffName", std::string("{\"settings\":\xff}", 14));
        insertBad(nfdId,     "sdr", "Cafe\xCC\x81", R"({"settings":{"settingsVersion":2,"exposure":0.1}})");
        insertBad(hdrBadId,  "hdr", "HdrBroken",  "{bad hdr");
        sqlite3_close(db);
    }

    const uint64_t seqBeforeList = store->notifySequence(StoreDomain::Edits);
    const Json sdrList = Json::parse(store->listEditSnapshotsJson(photoKey, "sdr"));
    const uint64_t seqAfterList = store->notifySequence(StoreDomain::Edits);
    assert(seqAfterList == seqBeforeList + 1);
    assert(std::stoull(readRaw(dataDir / "Edits" / ".edits.notify")) == seqAfterList);
    assert(sdrList.at("snapshots").size() == 1);
    assert(sdrList.at("snapshots")[0].at("snapshot_id") == healthyId);
    assert(sdrList.at("quarantined").size() == 6);

    const Json sdrList2 = Json::parse(store->listEditSnapshotsJson(photoKey, "sdr"));
    assert(sdrList2.at("quarantined").size() == 6);
    assert(store->notifySequence(StoreDomain::Edits) == seqAfterList);

    {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dataDir / "Edits" / "edits.db").c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
        sqlite3_stmt* st = nullptr;
        assert(sqlite3_prepare_v2(db, "SELECT is_unusable FROM edit_snapshots WHERE snapshot_id = ?1;", -1, &st, nullptr) == SQLITE_OK);
        sqlite3_bind_text(st, 1, hdrBadId.c_str(), static_cast<int>(hdrBadId.size()), SQLITE_TRANSIENT);
        assert(sqlite3_step(st) == SQLITE_ROW);
        assert(sqlite3_column_int(st, 0) == 0);
        sqlite3_finalize(st);
        sqlite3_close(db);
    }

    bool threwIo = false;
    try {
        std::string tmp;
        (void)store->getEditSnapshotJson(hdrBadId, tmp);
    } catch (const StoreError& e) {
        threwIo = (e.status == 3 && e.code == "io_error");
    }
    assert(threwIo);
    const uint64_t seqAfterGetBad = store->notifySequence(StoreDomain::Edits);
    assert(seqAfterGetBad == seqAfterList + 1);
    assert(std::stoull(readRaw(dataDir / "Edits" / ".edits.notify")) == seqAfterGetBad);

    {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dataDir / "Edits" / "edits.db").c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        sqlite3_stmt* st = nullptr;
        assert(sqlite3_prepare_v2(db,
            "INSERT INTO edit_snapshots(snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, created_at, updated_at, is_unusable) "
            "VALUES(?1, ?2, ?2, 'sdr', 'RenameCorrupt', 23, '{bad', 1000, 1000, 0);",
            -1, &st, nullptr) == SQLITE_OK);
        sqlite3_bind_text(st, 1, getBadId.c_str(), static_cast<int>(getBadId.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, photoKey.c_str(), static_cast<int>(photoKey.size()), SQLITE_TRANSIENT);
        assert(sqlite3_step(st) == SQLITE_DONE);
        sqlite3_finalize(st);
        sqlite3_close(db);
    }
    bool renameThrewIo = false;
    try {
        (void)store->renameEditSnapshotJson(getBadId, "FixedName");
    } catch (const StoreError& e) {
        renameThrewIo = (e.status == 3 && e.code == "io_error");
    }
    assert(renameThrewIo);

    const std::string mismatchListId   = "91111111-1111-4111-8111-111111111111";
    const std::string mismatchGetId    = "92222222-2222-4222-8222-222222222222";
    const std::string mismatchRenameId = "93333333-3333-4333-8333-333333333333";
    {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dataDir / "Edits" / "edits.db").c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        auto insertMismatch = [&](const std::string& sid, const std::string& name) {
            sqlite3_stmt* st = nullptr;
            assert(sqlite3_prepare_v2(db,
                "INSERT INTO edit_snapshots(snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, created_at, updated_at, is_unusable) "
                "VALUES(?1, '/Photos/OtherMismatched.ARW', ?2, 'sdr', ?3, 23, '{\"settings\":{\"settingsVersion\":2,\"exposure\":0.25}}', 1000, 1000, 0);",
                -1, &st, nullptr) == SQLITE_OK);
            sqlite3_bind_text(st, 1, sid.c_str(), static_cast<int>(sid.size()), SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, photoKey.c_str(), static_cast<int>(photoKey.size()), SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, name.c_str(), static_cast<int>(name.size()), SQLITE_TRANSIENT);
            assert(sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        };
        insertMismatch(mismatchListId, "MismatchList");
        insertMismatch(mismatchGetId, "MismatchGet");
        insertMismatch(mismatchRenameId, "MismatchRename");
        sqlite3_close(db);
    }

    bool getMismatchThrew = false;
    try {
        std::string tmp;
        (void)store->getEditSnapshotJson(mismatchGetId, tmp);
    } catch (const StoreError& e) {
        getMismatchThrew = (e.status == 3 && e.code == "io_error");
    }
    assert(getMismatchThrew);

    bool renameMismatchThrew = false;
    try {
        (void)store->renameEditSnapshotJson(mismatchRenameId, "RenamedMismatch");
    } catch (const StoreError& e) {
        renameMismatchThrew = (e.status == 3 && e.code == "io_error");
    }
    assert(renameMismatchThrew);

    const Json listWithMismatch = Json::parse(store->listEditSnapshotsJson(photoKey, "sdr"));
    int mismatchQuarantinedCount = 0;
    for (const auto& q : listWithMismatch.at("quarantined")) {
        const std::string qid = q.at("snapshot_id").get<std::string>();
        if (qid == mismatchListId || qid == mismatchGetId || qid == mismatchRenameId) {
            assert(q.at("reason") == "mismatched_lookup_key");
            ++mismatchQuarantinedCount;
        }
    }
    assert(mismatchQuarantinedCount == 3);
    assert(store->deleteEditSnapshot(mismatchListId));
    assert(store->deleteEditSnapshot(mismatchGetId));
    assert(store->deleteEditSnapshot(mismatchRenameId));

    const Json recreated = Json::parse(store->createEditSnapshotJson(Json{
        {"photo_key", photoKey},
        {"rendition", "sdr"},
        {"name", "BrokenJson"},
        {"payload", {{"settings", {{"settingsVersion", 2}, {"exposure", 0.2}}}}},
    }.dump()));
    assert(recreated.at("name") == "BrokenJson");

    assert(Json::parse(store->exportEditsSnapshotJson()).at("snapshot_count") == 10);

    assert(store->deleteEditSnapshot(badJsonId));
    assert(Json::parse(store->exportEditsSnapshotJson()).at("snapshot_count") == 9);

    EditRecordEntry healthyEdit;
    assert(store->getEdit(photoKey, false, healthyEdit) && !healthyEdit.isUnusable);
    assert(std::abs(Json::parse(healthyEdit.canonicalStateJson).at("settings").at("exposure").get<double>() - 0.3) < 1e-9);
}

void testSnapshotConcurrencyNotifyAndCApi() {
    TempDirGuard guard("rawlab-sqlite-snap-capi");
    const auto dataDir = guard.dir / "data";
    const std::string dataDirStr = pathToUtf8(dataDir);

    {
        auto initStore = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        const uint64_t seq0 = initStore->notifySequence(StoreDomain::Edits);
        constexpr int kThreads = 4;
        constexpr int kPerThread = 10;
        std::atomic<int> failures{0};
        std::vector<std::thread> workers;
        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&, t]() {
                try {
                    auto local = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
                    for (int i = 0; i < kPerThread; ++i) {
                        const Json req = {
                            {"photo_key", "/Concurrent/Photo.ARW"},
                            {"rendition", (i % 2 == 0) ? "sdr" : "hdr"},
                            {"name", "Snap_" + std::to_string(t) + "_" + std::to_string(i)},
                            {"payload", {
                                {"settings", (i % 2 == 0)
                                    ? Json{{"settingsVersion", 2}, {"exposure", 0.05 * i}}
                                    : Json{{"settingsVersion", 2}, {"hdr", {{"mode", "hdr"}, {"exposure_ev", 0.05 * i}}}}},
                            }},
                        };
                        (void)local->createEditSnapshotJson(req.dump());
                    }
                } catch (...) {
                    failures.fetch_add(1);
                }
            });
        }
        for (auto& w : workers) w.join();
        assert(failures.load() == 0);
        const uint64_t seq1 = initStore->notifySequence(StoreDomain::Edits);
        assert(seq1 == seq0 + static_cast<uint64_t>(kThreads * kPerThread));
        assert(std::stoull(readRaw(dataDir / "Edits" / ".edits.notify")) == seq1);
        assert(Json::parse(initStore->exportEditsSnapshotJson()).at("snapshot_count") == kThreads * kPerThread);
    }

    sony2fuji_store* store = nullptr;
    assert(sony2fuji_store_open(dataDirStr.c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK);

    sony2fuji_blob blob{};
    int32_t found = 0;
    int32_t deleted = 0;

    assert(sony2fuji_edits_snapshots_list(store, "", "sdr", &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_snapshots_list(store, "/P.ARW", "bogus", &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_snapshots_create(store, "{bad", &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_snapshots_get(store, "", &found, &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_snapshots_get(store, "not-a-uuid", &found, &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_snapshots_rename(store, "00000000-0000-4000-8000-000000000001", "New", &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_edits_snapshots_delete(store, "not-a-uuid", &deleted) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

    const Json createReq = {
        {"photo_key", "/Cabi/Photo.ARW"},
        {"rendition", "sdr"},
        {"name", "Cabi Snap"},
        {"payload", {
            {"filmID", "builtin:astia"},
            {"settings", {
                {"settingsVersion", 2},
                {"processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", 4}}},
                {"rawDetail", false},
                {"exposure", 0.5},
            }},
        }},
    };
    assert(sony2fuji_edits_snapshots_create(store, createReq.dump().c_str(), &blob) == SONY2FUJI_STATUS_OK);
    const Json created = Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes));
    sony2fuji_release_blob(&blob);
    const std::string sid = created.at("snapshot_id").get<std::string>();

    assert(sony2fuji_edits_snapshots_create(store, createReq.dump().c_str(), &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(std::string(sony2fuji_store_last_error(store)).size() > 0);

    assert(sony2fuji_edits_snapshots_list(store, "/Cabi/Photo.ARW", nullptr, &blob) == SONY2FUJI_STATUS_OK);
    const Json listed = Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes));
    sony2fuji_release_blob(&blob);
    assert(listed.at("snapshots").size() == 1);

    assert(sony2fuji_edits_snapshots_get(store, sid.c_str(), &found, &blob) == SONY2FUJI_STATUS_OK);
    assert(found == 1);
    assert(Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes)).at("name") == "Cabi Snap");
    sony2fuji_release_blob(&blob);

    assert(sony2fuji_edits_snapshots_get(store, "99999999-9999-4999-8999-999999999999", &found, &blob) == SONY2FUJI_STATUS_OK);
    assert(found == 0);

    assert(sony2fuji_edits_snapshots_rename(store, sid.c_str(), "Cabi Renamed", &blob) == SONY2FUJI_STATUS_OK);
    assert(Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes)).at("name") == "Cabi Renamed");
    sony2fuji_release_blob(&blob);

    assert(sony2fuji_edits_snapshots_delete(store, sid.c_str(), &deleted) == SONY2FUJI_STATUS_OK);
    assert(deleted == 1);
    assert(sony2fuji_edits_snapshots_delete(store, sid.c_str(), &deleted) == SONY2FUJI_STATUS_OK);
    assert(deleted == 0);

    const std::string cabiCorruptId = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
    {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dataDir / "Edits" / "edits.db").c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        sqlite3_stmt* st = nullptr;
        assert(sqlite3_prepare_v2(db,
            "INSERT INTO edit_snapshots(snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, created_at, updated_at, is_unusable) "
            "VALUES(?1, '/Cabi/Photo.ARW', '/Cabi/Photo.ARW', 'sdr', 'CorruptCabi', 23, '{bad', 1000, 1000, 0);",
            -1, &st, nullptr) == SQLITE_OK);
        sqlite3_bind_text(st, 1, cabiCorruptId.c_str(), static_cast<int>(cabiCorruptId.size()), SQLITE_TRANSIENT);
        assert(sqlite3_step(st) == SQLITE_DONE);
        sqlite3_finalize(st);
        sqlite3_close(db);
    }
    assert(sony2fuji_edits_snapshots_get(store, cabiCorruptId.c_str(), &found, &blob) == SONY2FUJI_STATUS_IO_ERROR);
    assert(found == 0);
    assert(std::string(sony2fuji_store_last_error(store)).size() > 0);
    assert(sony2fuji_edits_snapshots_rename(store, cabiCorruptId.c_str(), "NewName", &blob) == SONY2FUJI_STATUS_IO_ERROR);
    assert(sony2fuji_edits_snapshots_delete(store, cabiCorruptId.c_str(), &deleted) == SONY2FUJI_STATUS_OK);
    assert(deleted == 1);

    sony2fuji_store_close(store);
}

void testWp4InputProfilePersistenceAndUnknownSlices() {
    const Json sampleProfile = {
        {"source", "dcp_file"},
        {"sha256", std::string(64, 'a')},
        {"profileName", "Camera Standard"},
        {"uniqueCameraModel", "SONY ILCE-7RM5"},
        {"hueSatMap", true},
        {"lookTable", true},
        {"toneCurve", false},
    };

    for (StorePlatform plat : {StorePlatform::MacOS, StorePlatform::IOS, StorePlatform::Android}) {
        TempDirGuard guard("rawlab-sqlite-wp4-apple-android");
        const auto dataDir = guard.dir / "data";
        auto store = EditStoreSqlite::open(dataDir, plat);
        const std::string key = (plat == StorePlatform::Android)
            ? "content://media/external/wp4_1"
            : "/Photos/WP4.ARW";

        const Json initialRec = {
            {"identity", {{"path", key}, {"size", 2048}}},
            {"state", {
                {"filmID", "builtin:provia"},
                {"masterRecipeID", nullptr},
                {"settings", {
                    {"settingsVersion", 2},
                    {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
                    {"exposure", 0.1},
                    {"inputProfile", sampleProfile},
                }},
            }},
            {"unknown_slices", {
                {"settings", {
                    {"futureV26Key", "keep-me"},
                    {"inputProfile", {{"source", "dcp_file"}, {"sha256", std::string(64, 'f')}}},
                }},
            }},
        };
        store->upsertEdit(key, initialRec.dump());

        EditRecordEntry e1;
        assert(store->getEdit(key, false, e1));
        const Json st1 = Json::parse(e1.canonicalStateJson).at("settings");
        assert(st1.at("inputProfile") == sampleProfile);
        const Json unk1 = Json::parse(e1.unknownSlicesJson);
        assert(unk1.at("settings").at("futureV26Key") == "keep-me");
        assert(!unk1.at("settings").contains("inputProfile"));

        const Json clearedRec = {
            {"identity", {{"path", key}, {"size", 2048}}},
            {"state", {
                {"filmID", "builtin:provia"},
                {"masterRecipeID", nullptr},
                {"settings", {
                    {"settingsVersion", 2},
                    {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
                    {"exposure", 0.1},
                }},
            }},
            {"unknown_slices", {
                {"settings", {
                    {"futureV26Key", "keep-me"},
                    {"inputProfile", sampleProfile},
                }},
            }},
        };
        store->upsertEdit(key, clearedRec.dump());
        EditRecordEntry e2;
        assert(store->getEdit(key, false, e2));
        const Json st2 = Json::parse(e2.canonicalStateJson).at("settings");
        assert(!st2.contains("inputProfile"));
        const Json unk2 = Json::parse(e2.unknownSlicesJson);
        assert(unk2.at("settings").at("futureV26Key") == "keep-me");
        assert(!unk2.at("settings").contains("inputProfile"));
    }

    {
        TempDirGuard guard("rawlab-sqlite-wp4-windows");
        const auto dataDir = guard.dir / "data";
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::Windows);
        const std::string key = "C:\\Photos\\WP4.ARW";
        const Json winRec = {
            {"Identity", {{"Path", key}, {"Length", 4096}}},
            {"Look", "builtin:provia"},
            {"Settings", {
                {"SettingsVersion", 2},
                {"Values", Json::array({1.0, 0.0, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
                {"ExposureMode", 1},
                {"CameraWhiteBalance", true},
                {"Processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
                {"InputProfile", sampleProfile},
            }},
            {"unknown_slices", {
                {"settings", {
                    {"FutureWinV26Key", 7},
                    {"InputProfile", {{"source", "dcp_file"}, {"sha256", std::string(64, 'e')}}},
                }},
            }},
        };
        store->upsertEdit(key, winRec.dump());
        EditRecordEntry e1;
        assert(store->getEdit(key, false, e1));
        const Json st1 = Json::parse(e1.canonicalStateJson).at("settings");
        assert(st1.at("inputProfile") == sampleProfile);
        const Json unk1 = Json::parse(e1.unknownSlicesJson);
        assert(unk1.at("settings").at("FutureWinV26Key") == 7);
        assert(!unk1.at("settings").contains("InputProfile"));

        const Json winCleared = {
            {"Identity", {{"Path", key}, {"Length", 4096}}},
            {"Look", "builtin:provia"},
            {"Settings", {
                {"SettingsVersion", 2},
                {"Values", Json::array({1.0, 0.0, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
                {"ExposureMode", 1},
                {"CameraWhiteBalance", true},
                {"Processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
            }},
            {"unknown_slices", {
                {"settings", {
                    {"FutureWinV26Key", 7},
                    {"InputProfile", sampleProfile},
                }},
            }},
        };
        store->upsertEdit(key, winCleared.dump());
        EditRecordEntry e2;
        assert(store->getEdit(key, false, e2));
        const Json st2 = Json::parse(e2.canonicalStateJson).at("settings");
        assert(!st2.contains("inputProfile"));
        const Json unk2 = Json::parse(e2.unknownSlicesJson);
        assert(!unk2.contains("settings") || !unk2.at("settings").contains("InputProfile"));
    }
}

void testProvenanceAdditiveMigrationValidationAndCApiRoundTrip() {
    TempDirGuard guard("rawlab-sqlite-provenance-mig");
    const auto dataDir = guard.dir / "data";
    const auto dbPath = dataDir / "Edits" / "edits.db";
    std::filesystem::create_directories(dbPath.parent_path());

    {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dbPath).c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
        const char* preProvDdl =
            "CREATE TABLE store_meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);"
            "CREATE TABLE edit_records("
            "  photo_key TEXT PRIMARY KEY, lookup_key TEXT NOT NULL, platform_kind TEXT NOT NULL,"
            "  identity_json TEXT NOT NULL DEFAULT '{}', canonical_state_json TEXT NOT NULL DEFAULT '{}',"
            "  unknown_slices_json TEXT NOT NULL DEFAULT '{}', raw_unusable_blob TEXT,"
            "  is_unusable INTEGER NOT NULL DEFAULT 0, deleted_tombstone INTEGER NOT NULL DEFAULT 0,"
            "  updated_at_ms INTEGER NOT NULL DEFAULT 0);"
            "CREATE INDEX idx_edit_records_lookup ON edit_records(lookup_key);"
            "CREATE TABLE processing_migrations(photo_key TEXT PRIMARY KEY, lookup_key TEXT NOT NULL, migration_json TEXT NOT NULL);"
            "CREATE INDEX idx_processing_migrations_lookup ON processing_migrations(lookup_key);"
            "CREATE TABLE edit_snapshots("
            "  snapshot_id TEXT PRIMARY KEY, photo_key TEXT NOT NULL, lookup_key TEXT NOT NULL,"
            "  rendition TEXT NOT NULL, name TEXT NOT NULL, schema_version INTEGER NOT NULL,"
            "  payload_json TEXT NOT NULL, created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL,"
            "  is_unusable INTEGER NOT NULL DEFAULT 0, raw_unusable_blob TEXT);"
            "INSERT INTO store_meta(key, value) VALUES('schema_version', '2');"
            "INSERT INTO store_meta(key, value) VALUES('notify_seq', '7');"
            "INSERT INTO store_meta(key, value) VALUES('legacy_migrated', '1');"
            "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, is_unusable, deleted_tombstone, updated_at_ms)"
            "  VALUES('/Prov/Keep.ARW', '/Prov/Keep.ARW', 'macos', '{\"path\":\"/Prov/Keep.ARW\"}',"
            "  '{\"filmID\":\"builtin:provia\",\"settings\":{\"settingsVersion\":2,\"exposure\":0.35}}',"
            "  '{\"futureField\":42}', 0, 0, 1700000001000);";
        char* err = nullptr;
        assert(sqlite3_exec(db, preProvDdl, nullptr, nullptr, &err) == SQLITE_OK);
        sqlite3_close(db);
    }

    {
        auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        assert(store->notifySequence(StoreDomain::Edits) == 8);
        EditRecordEntry kept;
        assert(store->getEdit("/Prov/Keep.ARW", false, kept));
        assert(kept.sourceKind == "user");
        assert(kept.sourceNote.empty());
        assert(kept.sourceTimestampMs == 0);
        assert(Json::parse(kept.unknownSlicesJson).at("futureField") == 42);
    }
    {
        auto store2 = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
        assert(store2->notifySequence(StoreDomain::Edits) == 8);
    }

    sony2fuji_store* cStore = nullptr;
    assert(sony2fuji_store_open(pathToUtf8(dataDir).c_str(), SONY2FUJI_STORE_PLATFORM_MACOS, &cStore) == SONY2FUJI_STATUS_OK);

    std::string note512;
    for (int i = 0; i < 512; ++i) {
        note512 += (i % 2 == 0) ? "\xE8\xB0\x83" : "a";
    }
    const Json validRec = {
        {"identity", {{"path", "/Prov/Agent.ARW"}, {"size", 1234}}},
        {"state", {{"filmID", "builtin:classic_chrome"}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.65}}}}},
        {"source_kind", "agent_mcp"},
        {"source_note", note512},
        {"source_timestamp_ms", 1734200001234LL},
        {"future_record_key", "preserve_me"},
    };
    assert(sony2fuji_edits_upsert(cStore, "/Prov/Agent.ARW", validRec.dump().c_str()) == SONY2FUJI_STATUS_OK);

    int32_t found = 0;
    sony2fuji_blob blob{};
    assert(sony2fuji_edits_get(cStore, "/Prov/Agent.ARW", 0, &found, &blob) == SONY2FUJI_STATUS_OK && found == 1);
    const Json got = Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes));
    sony2fuji_release_blob(&blob);
    assert(got.at("source_kind") == "agent_mcp");
    assert(got.at("source_note") == note512);
    assert(got.at("source_timestamp_ms") == 1734200001234LL);
    assert(got.at("unknown_slices").at("record_future_record_key") == "preserve_me");
    assert(!got.at("unknown_slices").contains("record_source_kind"));
    assert(!got.at("unknown_slices").contains("record_source_note"));
    assert(!got.at("unknown_slices").contains("record_source_timestamp_ms"));

    sony2fuji_store* winCStore = nullptr;
    const auto winDataDir = guard.dir / "win-data";
    assert(sony2fuji_store_open(pathToUtf8(winDataDir).c_str(), SONY2FUJI_STORE_PLATFORM_WINDOWS, &winCStore) == SONY2FUJI_STATUS_OK);
    const Json winRecWithProv = {
        {"Identity", {{"Path", "C:\\Photos\\WinProv.ARW"}, {"Length", 4096}}},
        {"Look", "builtin:provia"},
        {"Settings", {
            {"SettingsVersion", 2},
            {"Values", Json::array({1.0, 0.25, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
            {"ExposureMode", 1},
            {"CameraWhiteBalance", true},
        }},
        {"source_kind", "agent_cli"},
        {"source_note", "Windows direct C ABI upsert"},
        {"source_timestamp_ms", 1734200009999LL},
        {"FutureWinRecordField", "keep_win"},
    };
    assert(sony2fuji_edits_upsert(winCStore, "C:\\Photos\\WinProv.ARW", winRecWithProv.dump().c_str()) == SONY2FUJI_STATUS_OK);
    int32_t winFound = 0;
    sony2fuji_blob winBlob{};
    assert(sony2fuji_edits_get(winCStore, "c:\\photos\\winprov.arw", 0, &winFound, &winBlob) == SONY2FUJI_STATUS_OK && winFound == 1);
    const Json winGot = Json::parse(std::string(static_cast<const char*>(winBlob.data), winBlob.size_bytes));
    sony2fuji_release_blob(&winBlob);
    assert(winGot.at("source_kind") == "agent_cli");
    assert(winGot.at("source_note") == "Windows direct C ABI upsert");
    assert(winGot.at("source_timestamp_ms") == 1734200009999LL);
    assert(winGot.at("unknown_slices").at("record").at("FutureWinRecordField") == "keep_win");
    assert(!winGot.at("unknown_slices").at("record").contains("source_kind"));
    assert(!winGot.at("unknown_slices").at("record").contains("source_note"));
    assert(!winGot.at("unknown_slices").at("record").contains("source_timestamp_ms"));
    sony2fuji_store_close(winCStore);

    Json badKind = validRec;
    badKind["source_kind"] = "unknown_actor";
    assert(sony2fuji_edits_upsert(cStore, "/Prov/Agent.ARW", badKind.dump().c_str()) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

    Json badLen = validRec;
    badLen["source_note"] = note512 + "x";
    assert(sony2fuji_edits_upsert(cStore, "/Prov/Agent.ARW", badLen.dump().c_str()) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

    Json badTs = validRec;
    badTs["source_timestamp_ms"] = -5;
    assert(sony2fuji_edits_upsert(cStore, "/Prov/Agent.ARW", badTs.dump().c_str()) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

    sony2fuji_store_close(cStore);
}

void testPreAgentAutoSnapshotSessionAndStandalone() {
    TempDirGuard guard("rawlab-sqlite-auto-snap");
    const auto dataDir = guard.dir / "data";
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);

    const std::string existingPhoto = "/Auto/Existing.ARW";
    store->upsertEdit(existingPhoto, R"({
        "identity":{"path":"/Auto/Existing.ARW"},
        "state":{"filmID":"builtin:provia","settings":{"settingsVersion":2,"exposure":0.45}},
        "source_kind":"user",
        "source_timestamp_ms":1000
    })");

    for (int step = 1; step <= 3; ++step) {
        std::string sid;
        AutoSnapshotOptions snapOpts;
        snapOpts.enabled = true;
        snapOpts.sessionId = "takeover-win-1";
        snapOpts.createdAtMs = 2000 + step;
        snapOpts.outSnapshotId = &sid;

        store->syncEditWithJsonBridge(false, existingPhoto, [&](const EditStoreSqlite::EditSyncBridgeContext& ctx) {
            assert(!ctx.existingSourceKind.empty());
            EditStoreSqlite::EditSyncBridgeUpdate upd;
            upd.identityJson = R"({"path":"/Auto/Existing.ARW"})";
            upd.canonicalStateJson = Json{{"filmID", "builtin:provia"}, {"settings", {{"settingsVersion", 2}, {"exposure", 0.45 + 0.1 * step}}}}.dump();
            upd.unknownSlicesJson = "{}";
            upd.rawRecordSlice = Json{{"identity", {{"path", existingPhoto}}}, {"state", Json::parse(upd.canonicalStateJson)}}.dump();
            upd.updatedAtMs = 2000 + step;
            upd.provenance = EditProvenance{"agent_assistant", "step " + std::to_string(step), 2000 + step};
            return upd;
        }, snapOpts);
        assert(!sid.empty());
    }

    Json snaps1 = Json::parse(store->listEditSnapshotsJson(existingPhoto, "sdr"));
    assert(snaps1.at("snapshots").size() == 1);
    assert(snaps1.at("snapshots").at(0).at("name") == "Before agent edit");
    assert(snaps1.at("snapshots").at(0).at("payload").at("settings").at("exposure") == 0.45);

    EditRecordEntry afterSess;
    assert(store->getEdit(existingPhoto, false, afterSess));
    assert(afterSess.sourceKind == "agent_assistant");
    assert(afterSess.sourceNote == "step 3");

    AutoSnapshotOptions standaloneOpts;
    standaloneOpts.enabled = true;
    const std::string standSid = store->ensurePreAgentAutoSnapshot(existingPhoto, standaloneOpts);
    assert(!standSid.empty());
    Json snaps2 = Json::parse(store->listEditSnapshotsJson(existingPhoto, "sdr"));
    assert(snaps2.at("snapshots").size() == 2);
    assert(snaps2.at("snapshots").at(1).at("name") == "Before agent edit (2)");
    assert(std::abs(snaps2.at("snapshots").at(1).at("payload").at("settings").at("exposure").get<double>() - 0.75) < 1e-6);

    const std::string untouched = "/Auto/Untouched.ARW";
    AutoSnapshotOptions neutralOpts;
    neutralOpts.enabled = true;
    neutralOpts.sessionId = "takeover-neutral";
    const std::string neutralSid = store->ensurePreAgentAutoSnapshot(untouched, neutralOpts);
    assert(!neutralSid.empty());
    const Json neutralSnaps = Json::parse(store->listEditSnapshotsJson(untouched, "sdr"));
    assert(neutralSnaps.at("snapshots").size() == 1);
}

void testLegacyQuarantinedV5SnapshotAutoRecovery() {
    TempDirGuard guard("rawlab-sqlite-snapshot-auto-recover");
    const auto dataDir = guard.dir / "data";
    auto store = EditStoreSqlite::open(dataDir, StorePlatform::MacOS);
    const std::string photoKey = "/Photos/V5Recover.ARW";
    const Json v5Payload = {
        {"filmID", ""},
        {"masterRecipeID", "hamada_daylight_v2"},
        {"settings", {
            {"settingsVersion", 2},
            {"schemaVersion", 29},
            {"processing", {{"family", "rawlab"}, {"version", 5}, {"quality", "standard"}}},
            {"exposureMode", "preview_display"},
            {"exposure", 0.35},
            {"masterRecipeSettingsVersion", 6},
            {"recipeOverlay", {
                {"id", "hamada_daylight_v2"},
                {"exposure", 0.1},
                {"temperatureDelta", 0.0},
                {"tintDelta", 0.0},
                {"highlightsDelta", -5.0},
                {"shadowsDelta", 10.0}
            }}
        }}
    };

    const Json snapList = Json::parse(store->createEditSnapshotJson(Json{
        {"photo_key", photoKey}, {"rendition", "sdr"}, {"name", "V5ForList"}, {"payload", v5Payload},
    }.dump()));
    const Json snapGet = Json::parse(store->createEditSnapshotJson(Json{
        {"photo_key", photoKey}, {"rendition", "sdr"}, {"name", "V5ForGet"}, {"payload", v5Payload},
    }.dump()));
    const std::string listId = snapList.at("snapshot_id").get<std::string>();
    const std::string getId = snapGet.at("snapshot_id").get<std::string>();
    const std::string corruptId = "bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb";

    // Simulate 0.19.2 reading both 0.20.0 snapshots and marking them is_unusable = 1 with raw_unusable_blob,
    // alongside one genuinely corrupt quarantined row.
    {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dataDir / "Edits" / "edits.db").c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        const char* markSql = "UPDATE edit_snapshots SET is_unusable = 1, raw_unusable_blob = '{\"reason\":\"unsupported_settings\"}' WHERE snapshot_id = ?1;";
        for (const std::string& sid : {listId, getId}) {
            sqlite3_stmt* st = nullptr;
            assert(sqlite3_prepare_v2(db, markSql, -1, &st, nullptr) == SQLITE_OK);
            sqlite3_bind_text(st, 1, sid.c_str(), static_cast<int>(sid.size()), SQLITE_TRANSIENT);
            assert(sqlite3_step(st) == SQLITE_DONE);
            sqlite3_finalize(st);
        }
        sqlite3_stmt* ins = nullptr;
        assert(sqlite3_prepare_v2(db,
            "INSERT INTO edit_snapshots(snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, created_at, updated_at, is_unusable, raw_unusable_blob) "
            "VALUES(?1, ?2, ?2, 'sdr', 'CorruptStays', 29, '{bad json', 1000, 1000, 1, '{bad json');",
            -1, &ins, nullptr) == SQLITE_OK);
        sqlite3_bind_text(ins, 1, corruptId.c_str(), static_cast<int>(corruptId.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, photoKey.c_str(), static_cast<int>(photoKey.size()), SQLITE_TRANSIENT);
        assert(sqlite3_step(ins) == SQLITE_DONE);
        sqlite3_finalize(ins);
        sqlite3_close(db);
    }

    auto readFlagAndBlob = [&](const std::string& sid) -> std::pair<int, bool> {
        sqlite3* db = nullptr;
        assert(sqlite3_open_v2(pathToUtf8(dataDir / "Edits" / "edits.db").c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
        sqlite3_stmt* st = nullptr;
        assert(sqlite3_prepare_v2(db, "SELECT is_unusable, raw_unusable_blob IS NULL FROM edit_snapshots WHERE snapshot_id = ?1;", -1, &st, nullptr) == SQLITE_OK);
        sqlite3_bind_text(st, 1, sid.c_str(), static_cast<int>(sid.size()), SQLITE_TRANSIENT);
        assert(sqlite3_step(st) == SQLITE_ROW);
        const int flag = sqlite3_column_int(st, 0);
        const bool blobNull = sqlite3_column_int(st, 1) != 0;
        sqlite3_finalize(st);
        sqlite3_close(db);
        return {flag, blobNull};
    };

    // 1. Single get recovers valid row and clears is_unusable + raw_unusable_blob.
    std::string gotJson;
    assert(store->getEditSnapshotJson(getId, gotJson));
    const Json got = Json::parse(gotJson);
    assert(got.at("snapshot_id") == getId);
    assert(got.at("payload").at("settings").at("processing").at("version") == 5);
    assert(readFlagAndBlob(getId) == std::make_pair(0, true));

    // 2. List recovers remaining valid row, clears its flag, and keeps genuinely corrupt row quarantined.
    const Json listed = Json::parse(store->listEditSnapshotsJson(photoKey, "sdr"));
    assert(listed.at("snapshots").size() == 2);
    assert(listed.at("quarantined").size() == 1);
    assert(listed.at("quarantined")[0].at("snapshot_id") == corruptId);
    assert(readFlagAndBlob(listId) == std::make_pair(0, true));
    assert(readFlagAndBlob(corruptId) == std::make_pair(1, false));

    // 3. Second list is idempotent (no further notify bump) and corrupt get still throws.
    const uint64_t seqAfter = store->notifySequence(StoreDomain::Edits);
    const Json listedAgain = Json::parse(store->listEditSnapshotsJson(photoKey, "sdr"));
    assert(listedAgain.at("snapshots").size() == 2 && listedAgain.at("quarantined").size() == 1);
    assert(store->notifySequence(StoreDomain::Edits) == seqAfter);
    bool corruptThrew = false;
    try {
        std::string tmp;
        (void)store->getEditSnapshotJson(corruptId, tmp);
    } catch (const StoreError& e) {
        corruptThrew = (e.status == 3 && e.code == "io_error");
    }
    assert(corruptThrew);
}

}

int main(int argc, char** argv) {
    const std::filesystem::path exeDir = (argc > 0 && argv && argv[0])
        ? std::filesystem::path(argv[0]).parent_path()
        : std::filesystem::current_path();
    testPortableUtf8NfcParity();
    testMacLegacyMigrationAndX1Isolation();
    testProcessingV4RawDetailRecords();
    testWindowsProcessingV4RawDetailRecords();
    testIosLegacyMigrationWithTombstones();
    testWindowsLegacyMigration();
    testAndroidLegacyPropertiesMigration();
    testPresetsMigrationCollisionMonotonicAndRetire();
    testCorruptDbQuarantineAndRecovery();
    testConcurrencyWalAndNotifySeq();
    testCApiRoundTripAndStatusMapping();
    testO1ScalingBenchmark10kRecords();
    testMultiProcessOpenCloseWalShmRace(exeDir);
    testTrueO1ScalingCurve10kAnd30k();
    testWindowsMixedCaseDeleteAndMigration();
    testAndroidLegacy5FieldLensAndStrictCsv();
    testAndroidPropertiesCorruptEscapeIsolation();
    testWindowsBridgeFallbackFormat();
    testInvalidUtf8InputRejectedWithoutPoisoning();
    testMacV1EnglishSceneAndNegZeroIdentityRootUnknown();
    testMidSessionSqliteCorruptRecoveryAllOperations();
    testWindowsTombstoneThenMixedCaseBridgeSync();
    testLargeStoreBridgeO1IncrementalSyncAndBackup();
    testWave2LocalMasksSpotHealPersistenceAndUnknownSlices();
    testAndroidStructuredRawDetailMigration();
    testSnapshotSchemaV1ToV2MigrationIdempotent();
    testSnapshotSdrHdrIndependenceAndV4RawDetail();
    testReconcileExternalEditsJsonPreservesSnapshots();
    testCorruptSnapshotIsolationAndRecovery();
    testSnapshotConcurrencyNotifyAndCApi();
    testWp4InputProfilePersistenceAndUnknownSlices();
    testProvenanceAdditiveMigrationValidationAndCApiRoundTrip();
    testPreAgentAutoSnapshotSessionAndStandalone();
    testLegacyQuarantinedV5SnapshotAutoRecovery();
    std::cout << "edit_store_sqlite_tests passed\n";
    return 0;
}
