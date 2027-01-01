#include "sony2fuji/gui_store.h"
#include "domain/effects/wavelet_denoise.h"
#include "domain/store/edit_store_sqlite.h"
#include "platform/file_lock.h"
#include "nlohmann/json.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using Json = nlohmann::json;
using namespace sony2fuji::gui_store;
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

void testPresetLifecycleAndUnreadablePreservation() {
    TempDirGuard guard("rawlab-gui-store-presets");
    const auto dataDir = guard.dir / "data";
    const auto presetsFile = dataDir / "Presets" / "presets.json";

    int64_t fakeClock = 1700000000000LL;
    int uuidSeq = 1;
    GuiStoreOptions opts;
    opts.clockMillis = [&]() { return fakeClock; };
    opts.generateUuid = [&]() {
        char buf[37];
        std::snprintf(buf, sizeof(buf), "00000000-0000-4000-8000-%012d", uuidSeq++);
        return std::string(buf);
    };

    const std::string decomposedE = "e\xCC\x81";
    const std::string nfcE = "\xC3\xA9";
    const Json createReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "\u3000  Caf" + decomposedE + " Look \u00A0"},
        {"is_raw", true},
        {"processing_version", 3},
        {"values", {
            {"light.exposure", 0.75},
            {"looks.reference", {{"kind", "builtin"}, {"id", "classic_chrome"}}},
            {"looks.strength", 0.8},
            {"color.white_balance.mode", "camera"},
            {"color.white_balance.temperature_kelvin", nullptr},
            {"color.white_balance.tint", nullptr},
        }},
    };
    const auto r1 = savePresetFromRequestJson(createReq.dump(), opts);
    assert(r1.ok);
    const Json j1 = Json::parse(r1.resultJson);
    assert(j1.at("action") == "created");
    assert(j1.at("id") == "00000000-0000-4000-8000-000000000001");
    assert(j1.at("name") == ("Caf" + nfcE + " Look"));

    const auto rDup = savePresetFromRequestJson(createReq.dump(), opts);
    assert(!rDup.ok);
    assert(rDup.status == GuiStoreStatus::InvalidArgument);

    const std::string unreadableRaw = R"({"id":"99999999-9999-4999-8999-999999999999","name":"FuturePreset","future_only":{"nested":[1,2,3],"emoji":"🎨"}})";
    const std::string retiredUuid = "11111111-1111-4111-8111-111111111111";
    const Json currentStore = Json::parse(readRaw(presetsFile));
    const std::string withBomAndFuture =
        std::string("\xEF\xBB\xBF") +
        "{\"presets\":[" + currentStore.at("presets")[0].dump() + "," + unreadableRaw +
        "],\"registry_version\":1,\"retired_ids\":[\"" + retiredUuid + "\"]}";
    writeRaw(presetsFile, withBomAndFuture);

    Json futureNameCollision = createReq;
    futureNameCollision["name"] = "FuturePreset";
    futureNameCollision["overwrite"] = true;
    const auto rColl = savePresetFromRequestJson(futureNameCollision.dump(), opts);
    assert(!rColl.ok);
    assert(rColl.status == GuiStoreStatus::InvalidArgument);

    fakeClock = 1600000000000LL;
    Json updateReq = createReq;
    updateReq["name"] = "Caf" + nfcE + " Look";
    updateReq["overwrite"] = true;
    updateReq["values"]["light.exposure"] = 1.25;
    const auto r2 = savePresetFromRequestJson(updateReq.dump(), opts);
    assert(r2.ok);
    const Json j2 = Json::parse(r2.resultJson);
    assert(j2.at("action") == "updated");
    assert(j2.at("id") == "00000000-0000-4000-8000-000000000001");

    const std::string finalBytes = readRaw(presetsFile);
    assert(finalBytes.find(unreadableRaw) != std::string::npos);
    const Json finalStore = Json::parse(finalBytes);
    assert(finalStore.at("presets").size() == 2);
    assert(finalStore.at("presets")[1].at("name") == "FuturePreset");
    assert(finalStore.at("presets")[0].at("updated_at") == 1700000000001LL);
    assert(finalStore.at("retired_ids").size() == 1);
    assert(finalStore.at("retired_ids")[0] == retiredUuid);

    writeRaw(presetsFile, "\xEF\xBB\xBF");
    assert(!savePresetFromRequestJson(createReq.dump(), opts).ok);

    writeRaw(presetsFile, "\xEF\xBB\xBF\xEF\xBB\xBF{\"registry_version\":1,\"presets\":[]}");
    assert(!savePresetFromRequestJson(createReq.dump(), opts).ok);

    writeRaw(presetsFile, " \xEF\xBB\xBF{\"registry_version\":1,\"presets\":[]}");
    assert(!savePresetFromRequestJson(createReq.dump(), opts).ok);

    writeRaw(presetsFile, "{\"registry_version\":1,\"registry_version\":1,\"presets\":[]}");
    assert(!savePresetFromRequestJson(createReq.dump(), opts).ok);
}

void testHdrVersionsAndValidation() {
    TempDirGuard guard("rawlab-gui-store-hdr");
    const auto dataDir = guard.dir / "data";

    const Json hdrV1Bad = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "HDR v1 bad"},
        {"is_raw", false},
        {"hdr_processing_version", 1},
        {"values", {
            {"light.exposure", 0.5},
            {"light.curve", {{"mode", "legacy"}, {"points", Json::array()}}},
        }},
    };
    assert(!savePresetFromRequestJson(hdrV1Bad.dump()).ok);

    const Json hdrV8Bad = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "HDR v8 bad"},
        {"is_raw", false},
        {"hdr_processing_version", 8},
        {"values", {
            {"color.grading.shadows", {{"hue", 120.0}, {"saturation", 30.0}, {"luminance", 5.0}}},
        }},
    };
    assert(!savePresetFromRequestJson(hdrV8Bad.dump()).ok);

    const Json hdrV9Ok = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "HDR v9 ok"},
        {"is_raw", false},
        {"hdr_processing_version", 9},
        {"values", {
            {"light.exposure", 0.4},
            {"light.curve", {
                {"mode", "custom"},
                {"points", Json::array({{0.0, 0.05}, {0.5, 0.52}, {1.0, 0.95}})},
                {"channels", {{"red", {{"mode", "custom"}, {"points", Json::array({{0.0, 0.02}, {1.0, 0.98}})}}}}},
            }},
            {"light.curve.apply_to_luminosity", true},
            {"light.curve.parametric", {
                {"highlights", 10.0}, {"lights", 5.0}, {"darks", -5.0}, {"shadows", -10.0},
                {"split_shadow", 0.25}, {"split_midtone", 0.5}, {"split_highlight", 0.75},
            }},
            {"color.grading.global", {{"hue", 45.0}, {"saturation", 20.0}, {"luminance", -5.0}}},
            {"color.grading.blending", 65.0},
            {"color.grading.balance", -15.0},
            {"hdr.look", {{"sha256", std::string(64, 'a')}, {"name", "Fuji HDR"}, {"strength", 1.0}}},
            {"hdr.camera_development", {
                {"version", 1}, {"white_balance_mode", "as_shot"},
                {"temperature", 0.0}, {"tint", 0.0},
                {"exposure_reference", "sensor"}, {"fbdd_level", 1},
            }},
        }},
    };
    const auto res = savePresetFromRequestJson(hdrV9Ok.dump());
    assert(res.ok);

    auto freeXMaster = hdrV9Ok;
    freeXMaster["name"] = "HDR free X master";
    freeXMaster["values"]["light.curve"]["points"] = Json::array({{0.15, 0.0}, {0.5, 0.52}, {0.85, 1.0}});
    assert(!savePresetFromRequestJson(freeXMaster.dump()).ok);
    auto freeXChannel = hdrV9Ok;
    freeXChannel["name"] = "HDR free X channel";
    freeXChannel["values"]["light.curve"]["channels"]["red"]["points"] = Json::array({{0.1, 0.0}, {0.9, 1.0}});
    assert(!savePresetFromRequestJson(freeXChannel.dump()).ok);
    freeXMaster["hdr_processing_version"] = 10;
    assert(savePresetFromRequestJson(freeXMaster.dump()).ok);
    freeXChannel["hdr_processing_version"] = 10;
    assert(savePresetFromRequestJson(freeXChannel.dump()).ok);
    auto hdrV11 = freeXMaster;
    hdrV11["name"] = "HDR v11";
    hdrV11["hdr_processing_version"] = 11;
    assert(!savePresetFromRequestJson(hdrV11.dump()).ok);

    const Json sdrFreeX = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "SDR free X"},
        {"is_raw", false},
        {"values", {{"light.curve", {{"mode", "custom"}, {"points", Json::array({{0.15, 0.0}, {0.85, 1.0}})}}}}},
    };
    assert(savePresetFromRequestJson(sdrFreeX.dump()).ok);
    auto sdrOutOfRange = sdrFreeX;
    sdrOutOfRange["name"] = "SDR out of range";
    sdrOutOfRange["values"]["light.curve"]["points"] = Json::array({{-0.05, 0.0}, {1.0, 1.0}});
    assert(!savePresetFromRequestJson(sdrOutOfRange.dump()).ok);

    const Json recipeBad = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "Recipe mismatch"},
        {"is_raw", true},
        {"recipe_context", {{"id", "classic-neg"}, {"strength", 1.0}, {"settings_version", 4}}},
        {"values", {
            {"looks.reference", {{"kind", "recipe"}, {"id", "other"}}},
            {"looks.strength", 1.0},
        }},
    };
    assert(!savePresetFromRequestJson(recipeBad.dump()).ok);
}

void testMacEditSyncCanonicalV2MergeAndMigrations() {
    TempDirGuard guard("rawlab-gui-store-mac");
    const auto dataDir = guard.dir / "data";
    const auto photo = guard.dir / "IMG_0001.ARW";
    const auto sibling = guard.dir / "IMG_0002.JPG";
    writeRaw(photo, "RAWDATA");
    writeRaw(sibling, "JPGDATA");

    GuiStoreOptions opts;
    opts.targetPlatform = GuiStorePlatform::MacOS;
    opts.readIdentity = [&](const std::string& path, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = path;
        id.size = 7;
        id.macModified = 750000000.25;
        id.macFileNumber = 123456;
        return id;
    };

    const std::string photoPathStr = pathToUtf8(photo);
    const std::string siblingPathStr = pathToUtf8(sibling);

    const std::string siblingSlice = std::string(R"({  "state": { "customSiblingKey" : 42, "filmID":"builtin:velvia", "settings":{"exposure":0.200} }, "identity":{"fileNumber":99,"modified":1,"path":)") + Json(siblingPathStr).dump() + R"(,"size":7} })";
    const Json photoInitialRec = {
        {"identity", {{"fileNumber", 123456}, {"modified", 750000000.25}, {"path", photoPathStr}, {"size", 7}}},
        {"customRecordTag", "preserve-me"},
        {"state", {
            {"filmID", "builtin:astia"},
            {"masterRecipeID", nullptr},
            {"settings", {
                {"settingsVersion", 2},
                {"processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", 2}}},
                {"exposureMode", "scene"},
                {"whiteBalanceMode", "camera"},
                {"lutID", "builtin:astia"},
                {"lutStrength", 1.0},
                {"denoise", {{"enabled", false}}},
                {"displayChromaDenoise", 0},
                {"contrast", 1.25},
                {"highlights", -0.2},
                {"shadows", 0.3},
                {"saturation", 1.1},
                {"sharpening", 0.4},
                {"toneCurve", 0.15},
                {"unknownSetting", "preserve-setting"},
            }},
        }},
    };
    const std::string initialRaw =
        "{\"version\":1,\"customTier1Flag\":true,\"records\":{" +
        Json(photoPathStr).dump() + ":" + photoInitialRec.dump() + "," +
        Json(siblingPathStr).dump() + ":" + siblingSlice +
        "},\"processingMigrations\":{" +
        Json(photoPathStr).dump() + ":{\"receipt\":\"keep-if-same-ver\"}," +
        Json(siblingPathStr).dump() + ":{\"receipt\":\"sibling-mig\"}}}";
    writeRaw(dataDir / "Edits" / "edits.json", initialRaw);

    const Json reqSameVer = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"adjustments", {{"exposure", 0.5}, {"processing_version", 2}}},
    };
    const auto res1 = syncPhotoEditFromRequestJson(reqSameVer.dump(), opts);
    assert(res1.ok);
    const Json r1 = Json::parse(res1.resultJson);
    assert(r1.at("action") == "updated");
    assert(r1.at("filmID") == "builtin:astia");

    const std::string after1Raw = readRaw(dataDir / "Edits" / "edits.json");
    assert(after1Raw.find(siblingSlice) != std::string::npos);
    const Json after1 = Json::parse(after1Raw);
    assert(after1.at("customTier1Flag") == true);
    assert(after1.at("processingMigrations").contains(photoPathStr));
    const Json& st1 = after1.at("records").at(photoPathStr).at("state").at("settings");
    assert(!st1.contains("settingsVersion"));
    assert(!st1.contains("lutID"));
    assert(!st1.contains("lutStrength"));
    assert(!st1.contains("denoise"));
    assert(!st1.contains("displayChromaDenoise"));
    assert(st1.at("exposure") == 0.5);
    assert(st1.at("contrast") == 25.0);
    assert(st1.at("highlights") == 20.0);
    assert(st1.at("shadows") == 30.0);
    assert(st1.at("saturation") == 10.0);
    assert(st1.at("sharpening") == 40.0);
    assert(st1.at("toneCurve") == 15.0);
    assert(st1.at("exposureMode") == "标准显影");
    assert(st1.at("whiteBalanceMode") == "拍摄时设置");
    assert(st1.at("supportsRawNoiseReduction") == true);
    assert(st1.at("unknownSetting") == "preserve-setting");
    assert(after1.at("records").at(photoPathStr).at("customRecordTag") == "preserve-me");

    const Json reqBump = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"adjustments", {{"processing_version", 3}}},
    };
    const auto res2 = syncPhotoEditFromRequestJson(reqBump.dump(), opts);
    assert(res2.ok);
    const Json after2 = Json::parse(readRaw(dataDir / "Edits" / "edits.json"));
    assert(!after2.at("processingMigrations").contains(photoPathStr));
    assert(after2.at("processingMigrations").contains(siblingPathStr));
}

void testWindowsEditSyncSchemaMergeAndOrdinalIgnoreCase() {
    TempDirGuard guard("rawlab-gui-store-win");
    const auto dataDir = guard.dir / "data";
    const std::string winPhoto = "C:\\Photos\\IMG_0010.ARW";
    const std::string winPhotoLower = "c:\\photos\\img_0010.arw";
    const std::string winSibling = "C:\\Photos\\Sibling.JPG";

    GuiStoreOptions opts;
    opts.targetPlatform = GuiStorePlatform::Windows;
    opts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 4096;
        id.winModifiedTicks = 638500000000000000LL;
        id.winCreatedTicks = 638400000000000000LL;
        id.winFileId = "abcd1234-00000001-00000002";
        return id;
    };

    const std::string siblingSlice = R"({"Identity":{"Created":1,"FileID":"1-2-3","Length":10,"Modified":2,"Path":"C:\\Photos\\Sibling.JPG"},"Look":null,"Settings":{"SettingsVersion":2,"Values":[1,0,6500,0,1,0,0,0,1,0]}})";
    const std::string initialEdits =
        "{\"Version\":1,\"CustomRoot\":\"keep\",\"Records\":{\"" +
        std::string("c:\\\\photos\\\\img_0010.arw") +
        "\":{\"Identity\":{\"Path\":\"c:\\\\photos\\\\img_0010.arw\",\"Length\":4096,\"Modified\":638500000000000000,\"Created\":638400000000000000},\"Settings\":{\"SettingsVersion\":1,\"Values\":[100,0.25,6500,0,20,-30,40,10,15,50],\"ExposureMode\":1,\"CameraWhiteBalance\":true,\"Processing\":{\"family\":\"rawlab\",\"version\":1,\"quality\":\"standard\"},\"CustomSetting\":\"keep-setting\"},\"Look\":\"builtin:provia\"},\"C:\\\\Photos\\\\Sibling.JPG\":" +
        siblingSlice +
        "},\"MigrationReceipts\":{\"" +
        std::string("c:\\\\photos\\\\img_0010.arw") +
        "\":{\"Status\":\"migrated\"}}}";
    writeRaw(dataDir / "Edits" / "edits.json", initialEdits);

    const Json winReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"adjustments", {
            {"processing_version", 3},
            {"exposure", 0.75},
            {"exposure_mode", "scene"},
            {"black_point", -12.0},
            {"clarity", 20.0},
            {"tone_curve", {
                {"mode", "custom"},
                {"points", Json::array({{0.0, 0.0}, {0.5, 0.6}, {1.0, 1.0}})},
                {"apply_to_luminosity", true},
            }},
            {"color_grading", {
                {"shadows", {{"hue", 210.0}, {"saturation", 15.0}, {"luminance", 0.0}}},
                {"midtones", {{"hue", 0.0}, {"saturation", 0.0}}},
                {"highlights", {{"hue", 35.0}, {"saturation", 10.0}, {"luminance", 4.0}}},
                {"blending", 70.0},
            }},
            {"hsl", {
                {"hue", {1, 0, 0, 0, 0, 0, 0, 0}},
                {"saturation", {0, 2, 0, 0, 0, 0, 0, 0}},
                {"lightness", {0, 0, -3, 0, 0, 0, 0, 0}},
            }},
            {"wavelet", {{"enabled", true}, {"luma", 12.0}, {"chroma", 50.0}, {"coarse", 40.0}, {"preset", "custom"}}},
        }},
    };
    const auto res = syncPhotoEditFromRequestJson(winReq.dump(), opts);
    assert(res.ok);
    const Json r = Json::parse(res.resultJson);
    assert(r.at("action") == "updated");
    assert(r.at("filmID") == "builtin:provia");

    const std::string outRaw = readRaw(dataDir / "Edits" / "edits.json");
    assert(outRaw.find(siblingSlice) != std::string::npos);
    const Json root = Json::parse(outRaw);
    assert(root.at("Version") == 1);
    assert(root.at("CustomRoot") == "keep");
    assert(!root.contains("MigrationReceipts"));
    assert(root.at("Records").size() == 2);
    assert(root.at("Records").contains(winSibling));

    const Json& rec = root.at("Records").at(winPhotoLower);
    assert(rec.at("Identity").at("FileID") == "abcd1234-00000001-00000002");
    assert(rec.at("Identity").at("Modified") == 638500000000000000LL);
    assert(rec.at("Look") == "builtin:provia");

    const Json& st = rec.at("Settings");
    assert(st.at("SettingsVersion") == 2);
    assert(st.at("ExposureMode") == 0);
    assert(st.at("CameraWhiteBalance") == true);
    assert(st.at("Processing").at("version") == 3);
    assert(st.at("CustomSetting") == "keep-setting");
    assert(std::abs(st.at("Values")[0].get<double>() - 1.0) < 1e-6);
    assert(std::abs(st.at("Values")[1].get<double>() - 0.75) < 1e-6);
    assert(std::abs(st.at("Values")[4].get<double>() - 1.2) < 1e-6);
    assert(std::abs(st.at("Values")[5].get<double>() - 0.3) < 1e-6);
    assert(std::abs(st.at("Values")[6].get<double>() - 0.4) < 1e-6);
    assert(std::abs(st.at("Values")[7].get<double>() - 0.0) < 1e-6);
    assert(std::abs(st.at("Values")[8].get<double>() - 1.15) < 1e-6);
    assert(std::abs(st.at("Values")[9].get<double>() - 0.5) < 1e-6);

    assert(st.at("ToneControls").at("BlackPoint") == -12.0);
    assert(st.at("Atmosphere").at("Clarity") == 20.0);
    assert(st.at("Curve").at("mode") == "custom");
    assert(st.at("Curve").at("apply_to_luminosity") == true);
    assert(st.at("ColorGrading").at("Shadows").at("Hue") == 210.0);
    assert(!st.at("ColorGrading").at("Shadows").contains("Luminance"));
    assert(st.at("ColorGrading").at("Highlights").at("Luminance") == 4.0);
    assert(st.at("ColorGrading").at("Blending") == 70.0);
    assert(st.at("Hsl").at("Values").size() == 24);
    assert(st.at("Hsl").at("Values")[0] == 1.0);
    assert(st.at("Hsl").at("Values")[9] == 2.0);
    assert(st.at("Hsl").at("Values")[18] == -3.0);
    assert(st.at("Denoise").at("Enabled") == true);
    assert(st.at("Denoise").at("Luma") == 12.0);
    (void)winPhoto;
}

void testSymlinkRejections() {
#if !defined(_WIN32)
    TempDirGuard guard("rawlab-gui-store-symlink");
    const auto dataDir = guard.dir / "data";
    const auto outside = guard.dir / "outside";
    std::filesystem::create_directories(dataDir / "Presets");
    std::filesystem::create_directories(outside);
    writeRaw(outside / "evil.json", "{}");

    std::filesystem::create_symlink(outside / "evil.json", dataDir / "Presets" / "presets.json");
    const Json req = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "SafeName"},
        {"values", {{"light.exposure", 0.5}}},
    };
    const auto r1 = savePresetFromRequestJson(req.dump());
    assert(!r1.ok);
    assert(r1.status == GuiStoreStatus::InvalidArgument);

    std::filesystem::remove(dataDir / "Presets" / "presets.json");
    std::filesystem::create_symlink(outside / "evil.json", dataDir / "Presets" / ".presets.lock");
    const auto r2 = savePresetFromRequestJson(req.dump());
    assert(!r2.ok);
    assert(r2.status == GuiStoreStatus::InvalidArgument);
#endif
}

void testMacPartialMergeAndZeroResets() {
    TempDirGuard guard("rawlab-gui-store-mac-partial");
    const auto dataDir = guard.dir / "data";
    const auto photo = guard.dir / "IMG_0003.ARW";
    writeRaw(photo, "RAWDATA");

    GuiStoreOptions opts;
    opts.targetPlatform = GuiStorePlatform::MacOS;
    opts.readIdentity = [&](const std::string& path, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = path;
        id.size = 7;
        id.macModified = 750000000.25;
        id.macFileNumber = 654321;
        return id;
    };

    const std::string photoPathStr = pathToUtf8(photo);
    const Json initialRec = {
        {"identity", {{"fileNumber", 654321}, {"modified", 750000000.25}, {"path", photoPathStr}, {"size", 7}}},
        {"state", {
            {"filmID", ""},
            {"masterRecipeID", nullptr},
            {"settings", {
                {"processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", 3}}},
                {"exposureMode", "标准显影"},
                {"whiteBalanceMode", "拍摄时设置"},
                {"chromaNoiseReduction", 2.0},
                {"toneControls", {{"blackPoint", -10.0}, {"whitePoint", 15.0}, {"vibrance", 20.0}}},
                {"atmosphere", {{"clarity", 30.0}, {"dehaze", -10.0}}},
            }},
        }},
    };
    const std::string initialRaw =
        "{\"version\":1,\"records\":{" + Json(photoPathStr).dump() + ":" + initialRec.dump() + "}}";
    writeRaw(dataDir / "Edits" / "edits.json", initialRaw);

    const Json partialReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"adjustments", {{"black_point", -5.0}, {"clarity", 12.0}}},
    };
    const auto res1 = syncPhotoEditFromRequestJson(partialReq.dump(), opts);
    assert(res1.ok);
    const Json st1 = Json::parse(readRaw(dataDir / "Edits" / "edits.json"))
        .at("records").at(photoPathStr).at("state").at("settings");
    assert(st1.at("chromaNoiseReduction") == 2.0);
    assert(st1.at("toneControls").at("blackPoint") == -5.0);
    assert(st1.at("toneControls").at("whitePoint") == 15.0);
    assert(st1.at("toneControls").at("vibrance") == 20.0);
    assert(st1.at("atmosphere").at("clarity") == 12.0);
    assert(st1.at("atmosphere").at("dehaze") == -10.0);

    const Json zeroPartialReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"adjustments", {{"chroma_noise_reduction", 0}, {"black_point", 0.0}, {"clarity", 0.0}}},
    };
    const auto res2 = syncPhotoEditFromRequestJson(zeroPartialReq.dump(), opts);
    assert(res2.ok);
    const Json st2 = Json::parse(readRaw(dataDir / "Edits" / "edits.json"))
        .at("records").at(photoPathStr).at("state").at("settings");
    assert(!st2.contains("chromaNoiseReduction"));
    assert(st2.at("toneControls").at("blackPoint") == 0.0);
    assert(st2.at("toneControls").at("whitePoint") == 15.0);
    assert(st2.at("toneControls").at("vibrance") == 20.0);
    assert(st2.at("atmosphere").at("clarity") == 0.0);
    assert(st2.at("atmosphere").at("dehaze") == -10.0);

    const Json zeroAllReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"adjustments", {{"white_point", 0.0}, {"vibrance", 0.0}, {"dehaze", 0.0}}},
    };
    const auto res3 = syncPhotoEditFromRequestJson(zeroAllReq.dump(), opts);
    assert(res3.ok);
    const Json st3 = Json::parse(readRaw(dataDir / "Edits" / "edits.json"))
        .at("records").at(photoPathStr).at("state").at("settings");
    assert(!st3.contains("toneControls"));
    assert(!st3.contains("atmosphere"));
}

// 旧记录没写曝光基准时按标准显影读，改别的参数不能顺带换成新照片的默认值。
void testPartialSyncKeepsMissingExposureMode() {
    TempDirGuard guard("rawlab-gui-store-missing-mode");
    const auto photo = guard.dir / "IMG_0004.ARW";
    writeRaw(photo, "RAWDATA");
    const std::string photoPath = pathToUtf8(photo);
    for (const bool windows : {false, true}) {
        const auto dataDir = guard.dir / (windows ? "win" : "mac");
        const char* const records = windows ? "Records" : "records";
        const char* const mode = windows ? "ExposureMode" : "exposureMode";
        GuiStoreOptions opts;
        opts.targetPlatform = windows ? GuiStorePlatform::Windows : GuiStorePlatform::MacOS;
        opts.readIdentity = [](const std::string& path, GuiStorePlatform) {
            GuiStoreFileIdentity id;
            id.path = path;
            id.size = 7;
            id.macModified = 750000000.25;
            id.macFileNumber = 654321;
            id.winModifiedTicks = 638500000000000000LL;
            id.winCreatedTicks = 638400000000000000LL;
            id.winFileId = "abcd1234-00000001-00000002";
            return id;
        };
        const Json record = windows
            ? Json{{"Identity", {{"Path", photoPath}, {"Length", 7}, {"Modified", 638500000000000000LL}, {"Created", 638400000000000000LL}}},
                   {"Settings", {{"SettingsVersion", 1}, {"Values", {100, 0.25, 6500, 0, 0, 0, 0, 0, 0, 0}}}}, {"Look", nullptr}}
            : Json{{"identity", {{"fileNumber", 654321}, {"modified", 750000000.25}, {"path", photoPath}, {"size", 7}}},
                   {"state", {{"filmID", ""}, {"masterRecipeID", nullptr}, {"settings", {{"exposure", 0.25}}}}}};
        const Json file = {{windows ? "Version" : "version", 1}, {records, {{photoPath, record}}}};
        writeRaw(dataDir / "Edits" / "edits.json", file.dump());
        const auto settingsAfter = [&](const Json& adjustments) {
            const Json request = {{"data_dir", pathToUtf8(dataDir)}, {"photo_path", photoPath},
                {"is_raster", false}, {"adjustments", adjustments}};
            assert(syncPhotoEditFromRequestJson(request.dump(), opts).ok);
            const Json saved = Json::parse(readRaw(dataDir / "Edits" / "edits.json")).at(records).at(photoPath);
            return windows ? saved.at("Settings") : saved.at("state").at("settings");
        };
        const Json partial = settingsAfter({{"contrast", 10.0}});
        assert(!partial.contains(mode) || partial.at(mode) == (windows ? Json(0) : Json("标准显影")));
        const Json chosen = settingsAfter({{"exposure_mode", "preview_display"}});
        assert(chosen.at(mode) == (windows ? Json(3) : Json("preview_display")));
    }
}

void testOverflowVersionAndNormalizedUnreadablePresetCollision() {
    TempDirGuard guard("rawlab-gui-store-overflow");
    const auto dataDir = guard.dir / "data";
    const auto photo = guard.dir / "IMG_0004.ARW";
    writeRaw(photo, "RAWDATA");

    writeRaw(dataDir / "Presets" / "presets.json",
        R"({"registry_version":999999999999999999999999999,"presets":[]})");
    const Json presetReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "ValidName"},
        {"values", {{"light.exposure", 0.2}}},
    };
    const auto pr = savePresetFromRequestJson(presetReq.dump());
    assert(!pr.ok);
    assert(pr.status == GuiStoreStatus::OutputIoError);

    GuiStoreOptions macOpts;
    macOpts.targetPlatform = GuiStorePlatform::MacOS;
    macOpts.readIdentity = [&](const std::string& path, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = path;
        id.size = 7;
        return id;
    };
    writeRaw(dataDir / "Edits" / "edits.json",
        R"({"version":999999999999999999999999999,"records":{}})");
    const Json editReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", pathToUtf8(photo)},
        {"is_raster", false},
        {"adjustments", {{"exposure", 0.2}}},
    };
    const auto mr = syncPhotoEditFromRequestJson(editReq.dump(), macOpts);
    assert(!mr.ok);
    assert(mr.status == GuiStoreStatus::OutputIoError);

    GuiStoreOptions winOpts;
    winOpts.targetPlatform = GuiStorePlatform::Windows;
    winOpts.readIdentity = macOpts.readIdentity;
    writeRaw(dataDir / "Edits" / "edits.json",
        R"({"Version":999999999999999999999999999,"Records":{}})");
    const auto wr = syncPhotoEditFromRequestJson(editReq.dump(), winOpts);
    assert(!wr.ok);
    assert(wr.status == GuiStoreStatus::OutputIoError);

    writeRaw(dataDir / "Presets" / "presets.json",
        "{\"registry_version\":1,\"presets\":[{\"name\":\"Cafe\\u0301\",\"future\":true},{\"name\":\"  SpacedName  \",\"future\":true}]}");
    const Json nfcReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "Caf\xC3\xA9"},
        {"values", {{"light.exposure", 0.2}}},
    };
    const auto nr = savePresetFromRequestJson(nfcReq.dump());
    assert(!nr.ok);
    assert(nr.status == GuiStoreStatus::InvalidArgument);

    const Json spaceReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "SpacedName"},
        {"values", {{"light.exposure", 0.2}}},
    };
    const auto sr = savePresetFromRequestJson(spaceReq.dump());
    assert(!sr.ok);
    assert(sr.status == GuiStoreStatus::InvalidArgument);
}

void testV014MacAndWindowsRoundTripExplicitResetsAndOrthogonalPreservation() {
    TempDirGuard guard("rawlab-gui-store-v014");
    const auto macDir = guard.dir / "mac-data";
    const auto winDir = guard.dir / "win-data";
    const auto photo = guard.dir / "IMG_V014.ARW";
    writeRaw(photo, "RAWDATA");
    const std::string photoPathStr = pathToUtf8(photo);

    const Json selBands = {
        {"reds", {{"cyan", -15.0}, {"magenta", 8.0}, {"yellow", 6.0}, {"black", -2.0}}},
        {"yellows", {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}}},
        {"greens", {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}}},
        {"cyans", {{"cyan", 12.0}, {"magenta", -4.0}, {"yellow", -8.0}, {"black", 2.0}}},
        {"blues", {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}}},
        {"magentas", {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}}},
        {"whites", {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}}},
        {"neutrals", {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}}},
        {"blacks", {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}}},
    };
    const Json bwMixer = {
        {"red", 25.5}, {"orange", 18.25}, {"yellow", 12.0}, {"green", -15.5},
        {"aqua", -28.0}, {"blue", -35.25}, {"purple", 10.5}, {"magenta", 6.25},
    };
    const Json swatches = Json::array({
        {
            {"src_hue", 20.5}, {"src_saturation", 0.3}, {"src_luminance", 0.72},
            {"hue_shift", 2.0}, {"saturation_shift", -8.0}, {"luminance_shift", 1.5},
            {"variance", -35.0}, {"range", 50.0}, {"hue_range", 45.0},
            {"sat_range", 50.0}, {"lum_range", 50.0}, {"enabled", true},
        },
    });
    const Json allV014Adj = {
        {"processing_version", 3},
        {"clarity", 15.0},
        {"texture", 32.5},
        {"ai_denoise_enabled", true},
        {"ai_denoise_blend", 65.0},
        {"calibration", {
            {"shadow_tint", -12.0}, {"red_hue", 8.5}, {"red_saturation", 14.0},
            {"green_hue", -6.0}, {"green_saturation", 5.5}, {"blue_hue", -10.5}, {"blue_saturation", 18.0},
        }},
        {"point_color", {{"swatches", swatches}}},
        {"selective_color", {{"method", "absolute"}, {"bands", selBands}}},
        {"bw", {{"enabled", true}, {"mixer", bwMixer}}},
        {"sharpen_v2", {{"luminance_v2", true}, {"radius", 1.4}, {"detail", 42.5}, {"masking", 62.0}}},
        {"film_optics", {
            {"halation_amount", 28.5}, {"halation_threshold", 82.0}, {"halation_radius", 45.5}, {"halation_hue", -14.0},
            {"bloom_amount", 22.25}, {"bloom_threshold", 68.0}, {"bloom_radius", 52.5},
        }},
        {"photo_effects", {{"grain_tone_curve", "negative_asymmetric"}, {"grain_format_preset", "135"}}},
        {"lens_correction", {
            {"defringe_purple_amount", 6.5}, {"defringe_purple_hue", 35.0},
            {"defringe_green_amount", 4.25}, {"defringe_green_hue", 65.0},
        }},
    };

    GuiStoreOptions macOpts;
    macOpts.targetPlatform = GuiStorePlatform::MacOS;
    macOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.macModified = 750000000.25;
        id.macFileNumber = 777;
        return id;
    };
    const Json badSwatchKeyReq = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"adjustments", {{"point_color", {{"swatches", Json::array({{{"src_hue", 20.0}, {"src_saturation", 0.3}, {"src_luminance", 0.7}, {"typo", 1}}})}}}}},
    };
    const auto badSwatchRes = syncPhotoEditFromRequestJson(badSwatchKeyReq.dump(), macOpts);
    assert(!badSwatchRes.ok && badSwatchRes.status == GuiStoreStatus::InvalidArgument);

    const Json macCreateReq = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"film_id", "builtin:astia"},
        {"adjustments", allV014Adj},
    };
    const auto m1 = syncPhotoEditFromRequestJson(macCreateReq.dump(), macOpts);
    assert(m1.ok);

    const std::string macSiblingSlice = R"({"identity":{"fileNumber":888,"modified":1,"path":"/Sibling.ARW","size":5},"state":{"filmID":"","settings":{"exposure":0.1}}})";
    Json macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    Json& mSt = macDoc.at("records").at(photoPathStr).at("state").at("settings");
    assert(mSt.at("atmosphere").at("clarity") == 15.0);
    assert(mSt.at("atmosphere").at("texture") == 32.5);
    assert(mSt.at("cameraCalibration").at("shadowTint") == -12.0);
    assert(mSt.at("pointColor").at("swatches").size() == 1);
    assert(mSt.at("selectiveColor").at("method") == "absolute");
    assert(mSt.at("bwMixer").at("enabled") == true);
    assert(mSt.at("sharpenV2").at("masking") == 62.0);
    assert(mSt.at("filmOptics").at("halationAmount") == 28.5);
    assert(mSt.at("photoEffects").at("grainToneCurve") == "negative_asymmetric");
    assert(mSt.at("photoEffects").at("grainFormatPreset") == "135");
    assert(mSt.at("lensCorrection").at("defringePurpleAmount") == 6.5);
    assert(mSt.at("aiDenoiseEnabled") == true);
    assert(mSt.at("aiDenoiseBlend") == 65.0);

    mSt["hdr"] = {{"mode", "hdr"}, {"peakLimit", 3.0}};
    mSt["hdrCameraAI"] = false;
    mSt["proRAWDecodeVersion"] = 2;
    mSt["aiDenoiseStrength"] = 70.0;
    mSt["lutID"] = "builtin:astia";
    mSt["futureExtension"] = {{"k", "keep"}};
    const std::string macSeeded = "{\"version\":1,\"records\":{" + Json(photoPathStr).dump() + ":" +
        macDoc.at("records").at(photoPathStr).dump() + ",\"/Sibling.ARW\":" + macSiblingSlice + "}}";
    writeRaw(macDir / "Edits" / "edits.json", macSeeded);

    const Json macTextureOnly = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"adjustments", {{"texture", -20.0}}},
    };
    assert(syncPhotoEditFromRequestJson(macTextureOnly.dump(), macOpts).ok);
    const Json mStMid = Json::parse(readRaw(macDir / "Edits" / "edits.json")).at("records").at(photoPathStr).at("state").at("settings");
    assert(mStMid.at("atmosphere").at("clarity") == 15.0);
    assert(mStMid.at("atmosphere").at("texture") == -20.0);

    const Json macResetReq = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"adjustments", {
            {"texture", 0.0},
            {"calibration", {{"shadow_tint", 0.0}}},
            {"point_color", {{"swatches", Json::array()}}},
            {"selective_color", nullptr},
            {"bw", {{"enabled", false}}},
            {"sharpen_v2", nullptr},
            {"film_optics", {{"halation_amount", 0.0}}},
            {"photo_effects", {{"vignette_amount", 0.0}}},
            {"lens_correction", nullptr},
        }},
    };
    assert(syncPhotoEditFromRequestJson(macResetReq.dump(), macOpts).ok);
    const std::string macFinalRaw = readRaw(macDir / "Edits" / "edits.json");
    assert(macFinalRaw.find(macSiblingSlice) != std::string::npos);
    const Json mStEnd = Json::parse(macFinalRaw).at("records").at(photoPathStr).at("state").at("settings");
    assert(mStEnd.at("atmosphere").at("clarity") == 15.0);
    assert(!mStEnd.at("atmosphere").contains("texture"));
    for (const char* erased : {"cameraCalibration", "pointColor", "selectiveColor", "bwMixer", "sharpenV2", "filmOptics", "photoEffects", "lensCorrection"}) {
        assert(!mStEnd.contains(erased));
    }
    assert(mStEnd.at("hdr").at("peakLimit") == 3.0);
    assert(mStEnd.at("aiDenoiseEnabled") == true);
    assert(mStEnd.at("aiDenoiseBlend") == 65.0);
    assert(mStEnd.at("aiDenoiseStrength") == 70.0);
    assert(mStEnd.at("lutID") == "builtin:astia");
    assert(mStEnd.at("proRAWDecodeVersion") == 2);
    assert(mStEnd.at("futureExtension").at("k") == "keep");

    GuiStoreOptions winOpts;
    winOpts.targetPlatform = GuiStorePlatform::Windows;
    winOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.winModifiedTicks = 638500000000000000LL;
        id.winCreatedTicks = 638400000000000000LL;
        id.winFileId = "v014-win-id";
        return id;
    };
    const std::string winPhoto = "C:\\Photos\\V014_Portrait.ARW";
    const Json winCreateReq = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"film_id", "builtin:classic_chrome"},
        {"adjustments", allV014Adj},
    };
    const auto w1 = syncPhotoEditFromRequestJson(winCreateReq.dump(), winOpts);
    assert(w1.ok);

    Json winDoc = Json::parse(readRaw(winDir / "Edits" / "edits.json"));
    Json& wSt = winDoc.at("Records").at(winPhoto).at("Settings");
    assert(wSt.at("Atmosphere").at("Texture") == 32.5);
    assert(wSt.at("Effects").at("GrainToneCurve") == "negative_asymmetric");
    assert(wSt.at("Effects").at("GrainFormatPreset") == "135");
    assert(wSt.at("Lens").at("DefringePurpleAmount") == 6.5);
    assert(wSt.at("Lens").at("DefringePurpleHue") == 35.0);
    assert(wSt.at("Lens").at("DefringeGreenAmount") == 4.25);
    assert(wSt.at("Lens").at("DefringeGreenHue") == 65.0);
    assert(wSt.at("CameraCalibration").at("shadowTint") == -12.0);
    assert(wSt.at("PointColor").at("swatches").size() == 1);
    assert(wSt.at("SelectiveColor").at("method") == "absolute");
    assert(wSt.at("BwMixer").at("enabled") == true);
    assert(wSt.at("SharpenV2").at("luminanceV2") == true);
    assert(wSt.at("FilmOptics").at("bloomAmount") == 22.25);

    wSt["HDR"] = {{"Mode", "hdr"}, {"PeakLimit", 2.5}};
    wSt["ProRAWDecodeVersion"] = 2;
    wSt["aiDenoiseStrength"] = 70.0;
    wSt["lutID"] = "builtin:classic_chrome";
    wSt["FutureWin"] = 99;
    writeRaw(winDir / "Edits" / "edits.json", winDoc.dump());

    const Json winResetReq = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"adjustments", {
            {"clarity", 0.0},
            {"texture", nullptr},
            {"calibration", nullptr},
            {"point_color", nullptr},
            {"selective_color", {{"method", "relative"}}},
            {"bw", nullptr},
            {"sharpen_v2", nullptr},
            {"film_optics", nullptr},
            {"photo_effects", nullptr},
            {"lens_correction", nullptr},
            {"ai_denoise_blend", 100.0},
        }},
    };
    assert(syncPhotoEditFromRequestJson(winResetReq.dump(), winOpts).ok);
    const Json wStEnd = Json::parse(readRaw(winDir / "Edits" / "edits.json")).at("Records").at(winPhoto).at("Settings");
    for (const char* erased : {"Atmosphere", "CameraCalibration", "PointColor", "SelectiveColor", "BwMixer", "SharpenV2", "FilmOptics", "AIDenoiseBlend"}) {
        assert(!wStEnd.contains(erased));
    }
    assert(!wStEnd.at("Effects").contains("GrainToneCurve"));
    assert(!wStEnd.at("Effects").contains("GrainFormatPreset"));
    assert(!wStEnd.at("Lens").contains("DefringePurpleAmount"));
    assert(wStEnd.at("HDR").at("PeakLimit") == 2.5);
    assert(wStEnd.at("AIDenoiseEnabled") == true);
    assert(wStEnd.at("aiDenoiseStrength") == 70.0);
    assert(wStEnd.at("lutID") == "builtin:classic_chrome");
    assert(wStEnd.at("ProRAWDecodeVersion") == 2);
    assert(wStEnd.at("FutureWin") == 99);
}

void testAnalogPresetValidationAndDesktopEditSync() {
    TempDirGuard guard("rawlab-gui-store-analog");
    const auto macDir = guard.dir / "mac";
    const auto winDir = guard.dir / "win";
    std::filesystem::create_directories(macDir);
    std::filesystem::create_directories(winDir);

    const Json diffObj = {
        {"enabled", true},
        {"family", "Black Pro-Mist"},
        {"preset", "Quarter"},
        {"intensity", 1.25},
        {"focal_mm", 50.0},
        {"edge_mode", "repeated"},
        {"edge_gain", 1.15},
        {"highlight_boost_ev", 0.5},
        {"highlight_recovery", {{"enabled", true}, {"radius", 10.0}, {"saturation", 1.75}, {"clip_start", 1.0}}},
    };
    const Json filmObj = {
        {"enabled", true},
        {"stock", "Portra 400"},
        {"print_profile", "Kodak 2383"},
        {"format", "35mm"},
        {"strength", 0.85},
        {"exposure_ev", 0.25},
        {"halation", {{"enabled", true}, {"amount", 0.75}, {"threshold_ev", 1.4}, {"radius_scale", 1.2}, {"amber_ratio", 0.3}}},
        {"grain", {{"enabled", true}, {"amount", 0.8}, {"iso", 400.0}, {"chroma_coupling", 0.5}, {"exposure_coupling", 1.1}, {"seed", 42}}},
        {"lab", {{"vibrance", 0.15}, {"density", -0.1}, {"separation", 0.2}}},
        {"acutance", {{"enabled", true}, {"amount", 0.4}, {"radius", 1.5}, {"ringing", 0.2}}},
    };

    GuiStoreOptions macOpts;
    macOpts.targetPlatform = GuiStorePlatform::MacOS;
    macOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.macModified = 750000000.25;
        id.macFileNumber = 777;
        return id;
    };
    const Json validPreset = {
        {"data_dir", pathToUtf8(macDir)},
        {"name", "Analog Portra"},
        {"values", {{"looks.optical_diffusion", diffObj}, {"looks.film_emulsion", filmObj}}},
    };
    assert(savePresetFromRequestJson(validPreset.dump(), macOpts).ok);

    const Json nullPreset = {
        {"data_dir", pathToUtf8(macDir)},
        {"name", "Analog Clear"},
        {"values", {{"looks.optical_diffusion", nullptr}, {"looks.film_emulsion", nullptr}}},
    };
    assert(savePresetFromRequestJson(nullPreset.dump(), macOpts).ok);

    auto expectPresetReject = [&](const Json& values) {
        const Json req = {{"data_dir", pathToUtf8(macDir)}, {"name", "Bad"}, {"values", values}};
        const auto res = savePresetFromRequestJson(req.dump(), macOpts);
        assert(!res.ok);
    };
    expectPresetReject({{"looks.optical_diffusion", {{"enabled", true}, {"intensity", 5.0}}}});
    expectPresetReject({{"looks.optical_diffusion", {{"enabled", true}, {"unknown_key", 1}}}});
    expectPresetReject({{"looks.optical_diffusion", {{"family", "Black Pro-Mist"}}}});
    expectPresetReject({{"looks.film_emulsion", {{"enabled", true}, {"format", "999mm"}}}});
    expectPresetReject({{"looks.film_emulsion", {{"enabled", true}, {"grain", {{"seed", -1}}}}}});
    expectPresetReject({{"looks.film_emulsion", {{"enabled", true}, {"lab", {{"vibrance", 2.0}}}}}});

    const auto photo = guard.dir / "analog_sample.ARW";
    writeRaw(photo, "rawbytes");
    const Json macSync = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", pathToUtf8(photo)},
        {"is_raster", false},
        {"adjustments", {{"optical_diffusion", diffObj}, {"film_emulsion", filmObj}}},
    };
    assert(syncPhotoEditFromRequestJson(macSync.dump(), macOpts).ok);
    Json macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    const auto& macRec = macDoc.at("records").begin().value().at("state").at("settings");
    assert(macRec.at("opticalDiffusion").at("preset") == "Quarter");
    assert(macRec.at("filmEmulsion").at("stock") == "Portra 400");

    const Json macTouchExp = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", pathToUtf8(photo)},
        {"is_raster", false},
        {"adjustments", {{"exposure", 0.5}}},
    };
    assert(syncPhotoEditFromRequestJson(macTouchExp.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    assert(macDoc.at("records").begin().value().at("state").at("settings").contains("opticalDiffusion"));
    assert(macDoc.at("records").begin().value().at("state").at("settings").contains("filmEmulsion"));

    const Json macClear = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", pathToUtf8(photo)},
        {"is_raster", false},
        {"adjustments", {{"optical_diffusion", nullptr}, {"film_emulsion", nullptr}}},
    };
    assert(syncPhotoEditFromRequestJson(macClear.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    assert(!macDoc.at("records").begin().value().at("state").at("settings").contains("opticalDiffusion"));
    assert(!macDoc.at("records").begin().value().at("state").at("settings").contains("filmEmulsion"));

    GuiStoreOptions winOpts;
    winOpts.targetPlatform = GuiStorePlatform::Windows;
    winOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 8;
        id.winModifiedTicks = 638500000000000000LL;
        id.winCreatedTicks = 638400000000000000LL;
        id.winFileId = "analog-win-id";
        return id;
    };
    const std::string winPhoto = "C:\\Photos\\Analog.ARW";
    const Json winSync = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"adjustments", {{"optical_diffusion", diffObj}, {"film_emulsion", filmObj}}},
    };
    assert(syncPhotoEditFromRequestJson(winSync.dump(), winOpts).ok);
    Json winDoc = Json::parse(readRaw(winDir / "Edits" / "edits.json"));
    const auto& winSt = winDoc.at("Records").at(winPhoto).at("Settings");
    assert(winSt.at("OpticalDiffusion").at("preset") == "Quarter");
    assert(winSt.at("FilmEmulsion").at("stock") == "Portra 400");

    const Json winClear = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"adjustments", {{"optical_diffusion", nullptr}, {"film_emulsion", nullptr}}},
    };
    assert(syncPhotoEditFromRequestJson(winClear.dump(), winOpts).ok);
    winDoc = Json::parse(readRaw(winDir / "Edits" / "edits.json"));
    assert(!winDoc.at("Records").at(winPhoto).at("Settings").contains("OpticalDiffusion"));
    assert(!winDoc.at("Records").at(winPhoto).at("Settings").contains("FilmEmulsion"));
}

void testMasterRecipeSettingsVersionDefaultsAndPreservation() {
    TempDirGuard guard("rawlab-gui-store-v5");
    const auto macDir = guard.dir / "mac";
    const auto winDir = guard.dir / "win";
    const auto photo = guard.dir / "recipe_sync.ARW";
    writeRaw(photo, "RAWDATA");
    const std::string photoPathStr = pathToUtf8(photo);

    GuiStoreOptions macOpts;
    macOpts.targetPlatform = GuiStorePlatform::MacOS;
    macOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.macFileNumber = 9001;
        id.macModified = 1710000000.0;
        return id;
    };

    const Json ovHamada = {{"id", "hamada_daylight_v2"}, {"exposure", 0.16}, {"highlights", 0.42}, {"shadows", 0.20}, {"tint", -3.0}};
    const Json ovIwona = {{"id", "iwona_fairy_tale"}, {"exposure", 0.06}, {"highlights", 0.20}, {"shadows", 0.10}, {"tint", 0.0}};

    // Creating a new v6 recipe record without recipe_overlay or with recipe_overlay=null must fail cleanly
    const Json macCreateMissingOv = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.25}}},
    };
    assert(!syncPhotoEditFromRequestJson(macCreateMissingOv.dump(), macOpts).ok);
    const Json macCreateNullOv = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.25}, {"recipe_overlay", nullptr}}},
    };
    assert(!syncPhotoEditFromRequestJson(macCreateNullOv.dump(), macOpts).ok);
    assert(!std::filesystem::exists(macDir / "Edits" / "edits.json"));

    const Json macCreate = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.25}, {"recipe_overlay", ovHamada}}},
    };
    assert(syncPhotoEditFromRequestJson(macCreate.dump(), macOpts).ok);
    Json macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    assert(macDoc.at("records").at(photoPathStr).at("state").at("masterRecipeID") == "hamada_daylight_v2");
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("masterRecipeSettingsVersion") == 6);
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("recipeOverlay") == ovHamada);

    // Tweaking unrelated params without touching master_recipe_id succeeds and keeps v6 overlay intact
    const Json macTweakNoRecipe = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"adjustments", {{"exposure", 0.30}}},
    };
    assert(syncPhotoEditFromRequestJson(macTweakNoRecipe.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("exposure") == 0.30);
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("recipeOverlay") == ovHamada);

    // Passing recipe_overlay=null on an active v6 photo must fail without mutating the record
    const Json macNullOvOnV6 = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"recipe_overlay", nullptr}}},
    };
    assert(!syncPhotoEditFromRequestJson(macNullOvOnV6.dump(), macOpts).ok);

    const Json macTweakV5 = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.35}}},
    };
    assert(syncPhotoEditFromRequestJson(macTweakV5.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("masterRecipeSettingsVersion") == 6);
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("exposure") == 0.35);
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("recipeOverlay") == ovHamada);

    const Json macExplicitV4 = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"master_recipe_settings_version", 4}, {"exposure", 0.1}}},
    };
    assert(syncPhotoEditFromRequestJson(macExplicitV4.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("masterRecipeSettingsVersion") == 4);
    assert(!macDoc.at("records").at(photoPathStr).at("state").at("settings").contains("recipeOverlay"));

    const Json macKeepV4 = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.2}}},
    };
    assert(syncPhotoEditFromRequestJson(macKeepV4.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("masterRecipeSettingsVersion") == 4);

    // Switching to another v6 recipe without recipe_overlay must fail and leave existing v4 record untouched
    const Json macSwitchMissingOv = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"master_recipe_id", "iwona_fairy_tale"},
        {"adjustments", {{"exposure", 0.0}}},
    };
    assert(!syncPhotoEditFromRequestJson(macSwitchMissingOv.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    assert(macDoc.at("records").at(photoPathStr).at("state").at("masterRecipeID") == "hamada_daylight_v2");
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("masterRecipeSettingsVersion") == 4);

    const Json macSwitchRecipe = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"master_recipe_id", "iwona_fairy_tale"},
        {"adjustments", {{"exposure", 0.0}, {"recipe_overlay", ovIwona}}},
    };
    assert(syncPhotoEditFromRequestJson(macSwitchRecipe.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    assert(macDoc.at("records").at(photoPathStr).at("state").at("masterRecipeID") == "iwona_fairy_tale");
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("masterRecipeSettingsVersion") == 6);
    assert(macDoc.at("records").at(photoPathStr).at("state").at("settings").at("recipeOverlay") == ovIwona);

    GuiStoreOptions winOpts;
    winOpts.targetPlatform = GuiStorePlatform::Windows;
    winOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.winModifiedTicks = 638500000000000000LL;
        id.winCreatedTicks = 638400000000000000LL;
        id.winFileId = "v5-recipe-win-id";
        return id;
    };
    const std::string winPhoto = "C:\\Photos\\V5_Recipe.ARW";
    const Json winCreateMissingOv = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.25}}},
    };
    assert(!syncPhotoEditFromRequestJson(winCreateMissingOv.dump(), winOpts).ok);
    assert(!std::filesystem::exists(winDir / "Edits" / "edits.json"));

    const Json winCreate = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.25}, {"recipe_overlay", ovHamada}}},
    };
    assert(syncPhotoEditFromRequestJson(winCreate.dump(), winOpts).ok);
    Json winDoc = Json::parse(readRaw(winDir / "Edits" / "edits.json"));
    assert(winDoc.at("Records").at(winPhoto).at("Settings").at("MasterRecipeID") == "hamada_daylight_v2");
    assert(winDoc.at("Records").at(winPhoto).at("Settings").at("MasterRecipeSettingsVersion") == 6);
    assert(winDoc.at("Records").at(winPhoto).at("Settings").at("RecipeOverlay").at("Id") == "hamada_daylight_v2");

    const Json winTweakV5 = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.4}}},
    };
    assert(syncPhotoEditFromRequestJson(winTweakV5.dump(), winOpts).ok);
    winDoc = Json::parse(readRaw(winDir / "Edits" / "edits.json"));
    assert(winDoc.at("Records").at(winPhoto).at("Settings").at("MasterRecipeSettingsVersion") == 6);
    assert(winDoc.at("Records").at(winPhoto).at("Settings").at("RecipeOverlay").at("Id") == "hamada_daylight_v2");

    const Json winExplicitV4 = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"master_recipe_settings_version", 4}}},
    };
    assert(syncPhotoEditFromRequestJson(winExplicitV4.dump(), winOpts).ok);
    const Json winKeepV4 = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.15}}},
    };
    assert(syncPhotoEditFromRequestJson(winKeepV4.dump(), winOpts).ok);
    winDoc = Json::parse(readRaw(winDir / "Edits" / "edits.json"));
    assert(winDoc.at("Records").at(winPhoto).at("Settings").at("MasterRecipeSettingsVersion") == 4);

    const Json winSwitchMissingOv = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"master_recipe_id", "iwona_fairy_tale"},
        {"adjustments", {{"exposure", 0.0}}},
    };
    assert(!syncPhotoEditFromRequestJson(winSwitchMissingOv.dump(), winOpts).ok);

    const Json winSwitchRecipe = {
        {"data_dir", pathToUtf8(winDir)},
        {"photo_path", winPhoto},
        {"is_raster", false},
        {"master_recipe_id", "iwona_fairy_tale"},
        {"adjustments", {{"exposure", 0.0}, {"recipe_overlay", ovIwona}}},
    };
    assert(syncPhotoEditFromRequestJson(winSwitchRecipe.dump(), winOpts).ok);
    winDoc = Json::parse(readRaw(winDir / "Edits" / "edits.json"));
    assert(winDoc.at("Records").at(winPhoto).at("Settings").at("MasterRecipeID") == "iwona_fairy_tale");
    assert(winDoc.at("Records").at(winPhoto).at("Settings").at("MasterRecipeSettingsVersion") == 6);
    assert(winDoc.at("Records").at(winPhoto).at("Settings").at("RecipeOverlay").at("Id") == "iwona_fairy_tale");
}

void testMasterRecipeV6OverlaySwitchFromOriginalAndUnknownRoundTrip() {
    TempDirGuard guard("rawlab-gui-store-v6");
    const auto macDir = guard.dir / "mac";
    const auto winDir = guard.dir / "win";
    const auto rawPhoto = guard.dir / "v6.ARW";
    const auto jpgPhoto = guard.dir / "v6.JPG";
    writeRaw(rawPhoto, "RAWDATA");
    writeRaw(jpgPhoto, "JPGDATA");
    const std::string rawStr = pathToUtf8(rawPhoto);
    const std::string jpgStr = pathToUtf8(jpgPhoto);

    GuiStoreOptions macOpts;
    macOpts.targetPlatform = GuiStorePlatform::MacOS;
    macOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.macFileNumber = 9101;
        id.macModified = 1710000100.0;
        return id;
    };

    // 1. Base edits -> apply v6 recipe A -> switch to v6 recipe B: no accumulation, base preserved!
    const Json ovA = {{"id", "hamada_daylight_v2"}, {"exposure", 0.16}, {"highlights", 0.42}, {"shadows", 0.20}, {"tint", 3.0}};
    const Json ovB = {{"id", "iwona_fairy_tale"}, {"exposure", -0.10}, {"highlights", 0.25}, {"shadows", 0.12}, {"tint", 0.0}};
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", rawStr}, {"is_raster", false},
        {"adjustments", {{"exposure", 0.4}, {"highlights", -20.0}, {"shadows", 15.0},
                         {"white_balance_mode", "temperature"}, {"temperature", 5600.0}, {"tint", 5.0}}},
    }.dump(), macOpts).ok);
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", rawStr}, {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"contrast", -6.0}, {"recipe_overlay", ovA}}},
    }.dump(), macOpts).ok);
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", rawStr}, {"is_raster", false},
        {"master_recipe_id", "iwona_fairy_tale"},
        {"adjustments", {{"contrast", 8.0}, {"recipe_overlay", ovB}}},
    }.dump(), macOpts).ok);

    Json macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    const Json& ms = macDoc.at("records").at(rawStr).at("state").at("settings");
    assert(ms.at("exposure") == 0.4 && ms.at("highlights") == -20.0 && ms.at("shadows") == 15.0);
    assert(ms.at("whiteBalanceMode") == "自定义" && ms.at("temperature") == 5600.0 && ms.at("tint") == 5.0);
    assert(ms.at("masterRecipeSettingsVersion") == 6 && ms.at("recipeOverlay") == ovB);

    // 2. from_original=true resets all 5 base values while applying recipe
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", rawStr}, {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"}, {"from_original", true},
        {"adjustments", {{"contrast", -6.0}, {"recipe_overlay", ovA}}},
    }.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    const Json& msOrig = macDoc.at("records").at(rawStr).at("state").at("settings");
    assert(msOrig.at("exposure") == 0.0 && msOrig.at("highlights") == 0.0 && msOrig.at("shadows") == 0.0);
    assert(msOrig.at("whiteBalanceMode") == "拍摄时设置" && msOrig.at("temperature") == 6500.0 && msOrig.at("tint") == 0.0);
    assert(msOrig.at("recipeOverlay") == ovA);

    // 3. Legacy recipe (no recipeOverlay) -> v6 switch resets exposure/highlights/shadows/tint, keeps custom temp
    const auto legacyPhoto = guard.dir / "legacy_v5.ARW";
    writeRaw(legacyPhoto, "RAWDATA");
    const std::string legacyStr = pathToUtf8(legacyPhoto);
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", legacyStr}, {"is_raster", false},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"master_recipe_settings_version", 5}, {"exposure", 0.18}, {"highlights", -35.0}, {"shadows", 12.0},
                         {"white_balance_mode", "temperature"}, {"temperature", 5200.0}, {"tint", 4.0}}},
    }.dump(), macOpts).ok);
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", legacyStr}, {"is_raster", false},
        {"master_recipe_id", "iwona_fairy_tale"},
        {"adjustments", {{"contrast", 8.0}, {"recipe_overlay", ovB}}},
    }.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    const Json& msLeg = macDoc.at("records").at(legacyStr).at("state").at("settings");
    assert(msLeg.at("exposure") == 0.0 && msLeg.at("highlights") == 0.0 && msLeg.at("shadows") == 0.0);
    assert(msLeg.at("whiteBalanceMode") == "自定义" && msLeg.at("temperature") == 5200.0 && msLeg.at("tint") == 0.0);
    assert(msLeg.at("recipeOverlay") == ovB);

    // 4. Raster relative WB survives recipe apply on macOS & unknown field round-trip
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", jpgStr}, {"is_raster", true},
        {"adjustments", {{"exposure", 0.25}, {"white_balance_mode", "relative"}, {"temperature", 6100.0}, {"tint", -7.0}}},
    }.dump(), macOpts).ok);
    {
        Json doc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
        doc["records"][jpgStr]["state"]["settings"]["futureCustomFlag"] = "keep-v6";
        writeRaw(macDir / "Edits" / "edits.json", doc.dump());
    }
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", jpgStr}, {"is_raster", true},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"contrast", -6.0}, {"recipe_overlay", ovA}}},
    }.dump(), macOpts).ok);
    macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    const Json& msJpg = macDoc.at("records").at(jpgStr).at("state").at("settings");
    assert(msJpg.at("whiteBalanceMode") == "拍摄时设置" && msJpg.at("temperature") == 6100.0 && msJpg.at("tint") == -7.0);
    assert(msJpg.at("exposure") == 0.25 && msJpg.at("recipeOverlay") == ovA && msJpg.at("futureCustomFlag") == "keep-v6");

    // 5. Windows RecipeOverlay, from_original, legacy->v6 switch & raster relative WB
    GuiStoreOptions winOpts;
    winOpts.targetPlatform = GuiStorePlatform::Windows;
    winOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.winModifiedTicks = 638500000000000000LL;
        id.winCreatedTicks = 638400000000000000LL;
        id.winFileId = "v6-win-id";
        return id;
    };
    const std::string winJpg = "C:\\Photos\\V6_Test.JPG";
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(winDir)}, {"photo_path", winJpg}, {"is_raster", true},
        {"adjustments", {{"exposure", 0.3}, {"white_balance_mode", "relative"}, {"temperature", 5900.0}, {"tint", 6.0}}},
    }.dump(), winOpts).ok);
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(winDir)}, {"photo_path", winJpg}, {"is_raster", true},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"contrast", -6.0}, {"recipe_overlay", ovA}}},
    }.dump(), winOpts).ok);
    Json winDoc = Json::parse(readRaw(winDir / "Edits" / "edits.json"));
    const Json& ws = winDoc.at("Records").at(winJpg).at("Settings");
    assert(ws.at("CameraWhiteBalance") == true && ws.at("Values")[2] == 5900.0 && ws.at("Values")[3] == 6.0);
    assert(ws.at("RecipeOverlay").at("Id") == "hamada_daylight_v2" && ws.at("RecipeOverlay").at("Exposure") == 0.16);

    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(winDir)}, {"photo_path", winJpg}, {"is_raster", true},
        {"master_recipe_id", "iwona_fairy_tale"}, {"from_original", true},
        {"adjustments", {{"contrast", 8.0}, {"recipe_overlay", ovB}}},
    }.dump(), winOpts).ok);
    winDoc = Json::parse(readRaw(winDir / "Edits" / "edits.json"));
    const Json& wsOrig = winDoc.at("Records").at(winJpg).at("Settings");
    assert(wsOrig.at("CameraWhiteBalance") == true && wsOrig.at("Values")[1] == 0.0 && wsOrig.at("Values")[2] == 6500.0 && wsOrig.at("Values")[3] == 0.0);
    assert(wsOrig.at("RecipeOverlay").at("Id") == "iwona_fairy_tale");

    // 6. save_preset with v6 recipe_context (Looks-only, no base fields) and rejection of missing/mismatched overlay
    assert(savePresetFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)},
        {"name", "V6 Looks Only"},
        {"is_raw", true},
        {"processing_version", 5},
        {"recipe_context", {{"id", "hamada_daylight_v2"}, {"strength", 1.0}, {"settings_version", 6}, {"recipe_overlay", ovA}}},
        {"values", {{"looks.reference", {{"kind", "recipe"}, {"id", "hamada_daylight_v2"}}}, {"looks.strength", 1.0}, {"light.contrast", 0.94}}},
    }.dump(), macOpts).ok);
    assert(!savePresetFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)},
        {"name", "V6 Missing Overlay"},
        {"is_raw", true},
        {"recipe_context", {{"id", "hamada_daylight_v2"}, {"strength", 1.0}, {"settings_version", 6}}},
        {"values", {{"looks.reference", {{"kind", "recipe"}, {"id", "hamada_daylight_v2"}}}, {"looks.strength", 1.0}}},
    }.dump(), macOpts).ok);
    // Reject mismatched recipe_overlay.id in sync_photo_edit
    assert(!syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", rawStr}, {"is_raster", false},
        {"master_recipe_id", "iwona_fairy_tale"},
        {"adjustments", {{"recipe_overlay", ovA}}},
    }.dump(), macOpts).ok);
}

}

void testProcessingV4AndRawDetailSync() {
    TempDirGuard guard("rawlab-gui-store-v4");
    const auto dataDir = guard.dir / "data";
    const auto photo = guard.dir / "IMG_0400.ARW";
    writeRaw(photo, "RAWDATA");
    GuiStoreOptions macOpts;
    macOpts.targetPlatform = GuiStorePlatform::MacOS;
    macOpts.readIdentity = [&](const std::string& path, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = path;
        id.size = 7;
        id.macModified = 750000000.25;
        id.macFileNumber = 4;
        return id;
    };
    const std::string photoPath = pathToUtf8(photo);
    auto sync = [&](const Json& adjustments, bool isRaster = false, const GuiStoreOptions* opts = nullptr) {
        const Json req = {
            {"data_dir", pathToUtf8(dataDir)},
            {"photo_path", photoPath},
            {"is_raster", isRaster},
            {"adjustments", adjustments},
        };
        return syncPhotoEditFromRequestJson(req.dump(), opts ? *opts : macOpts);
    };
    auto settings = [&]() {
        return Json::parse(readRaw(dataDir / "Edits" / "edits.json")).at("records").at(photoPath).at("state").at("settings");
    };

    auto r = sync({{"processing_version", 3}, {"raw_detail", "off"}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    assert(!std::filesystem::exists(dataDir / "Edits" / "edits.json"));
    r = sync({{"processing_version", 6}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    r = sync({{"processing_version", int64_t{4294967301LL}}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    r = sync({{"processing_version", 5}, {"raw_detail", "off"}});
    assert(r.ok);
    assert(settings().at("processing").at("version") == 5 && settings().at("rawDetail") == false);
    r = sync({{"processing_version", 4}, {"raw_detail", true}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    r = sync({{"processing_version", 4}, {"raw_detail", "maybe"}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    r = sync({{"processing_version", 4}, {"raw_detail", "off"}}, true);
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);

    r = sync({{"processing_version", 4}, {"raw_detail", "off"}});
    assert(r.ok);
    Json st = settings();
    assert(st.at("processing").at("version") == 4);
    assert(st.at("rawDetail") == false);

    r = sync({{"exposure", 0.3}});
    assert(r.ok);
    st = settings();
    assert(st.at("processing").at("version") == 4 && st.at("rawDetail") == false);

    r = sync({{"raw_detail", "on"}});
    assert(r.ok);
    st = settings();
    assert(st.at("processing").at("version") == 4 && !st.contains("rawDetail"));

    r = sync({{"raw_detail", "off"}});
    assert(r.ok && settings().at("rawDetail") == false);
    r = sync({{"processing_version", 3}, {"raw_detail", "off"}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    assert(settings().at("rawDetail") == false);

    r = sync({{"processing_version", 3}});
    assert(r.ok);
    st = settings();
    assert(st.at("processing").at("version") == 3 && !st.contains("rawDetail"));
    r = sync({{"raw_detail", "off"}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    r = sync({{"raw_detail", "on"}});
    assert(r.ok && !settings().contains("rawDetail"));

    GuiStoreOptions winOpts = macOpts;
    winOpts.targetPlatform = GuiStorePlatform::Windows;
    const auto winData = guard.dir / "win";
    auto winSync = [&](const Json& adj, bool isRaster = false) {
        const Json req = {
            {"data_dir", pathToUtf8(winData)},
            {"photo_path", photoPath},
            {"is_raster", isRaster},
            {"adjustments", adj},
        };
        return syncPhotoEditFromRequestJson(req.dump(), winOpts);
    };
    auto winSettings = [&]() {
        const Json snap = Json::parse(readRaw(winData / "Edits" / "edits.json"));
        return snap.at("Records").at(photoPath).at("Settings");
    };
    r = winSync({{"processing_version", 4}, {"raw_detail", "off"}});
    assert(r.ok);
    Json wst = winSettings();
    assert(wst.at("Processing").at("version") == 4 && wst.at("RawDetail") == false);
    r = winSync({{"exposure", 0.5}});
    assert(r.ok);
    wst = winSettings();
    assert(wst.at("Processing").at("version") == 4 && wst.at("RawDetail") == false);
    r = winSync({{"raw_detail", "on"}});
    assert(r.ok && !winSettings().contains("RawDetail"));
    r = winSync({{"raw_detail", "off"}});
    assert(r.ok && winSettings().at("RawDetail") == false);
    r = winSync({{"processing_version", 3}});
    assert(r.ok);
    wst = winSettings();
    assert(wst.at("Processing").at("version") == 3 && !wst.contains("RawDetail"));
    r = winSync({{"raw_detail", "off"}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    r = winSync({{"processing_version", 4}, {"raw_detail", "off"}}, true);
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);

    // Capture Sharpening v2 (macOS & Windows GUI store round-trip, validation, merge, downgrade)
    const Json customCs = {
        {"enabled", true}, {"radius_mode", "manual"}, {"radius", 1.15},
        {"threshold_mode", "manual"}, {"threshold", 32.0},
        {"iterations", 5}, {"anti_ringing", false}, {"corner_boost", 0.25},
    };
    r = sync({{"processing_version", 3}, {"capture_sharpening", customCs}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    r = sync({{"processing_version", 4}, {"capture_sharpening", customCs}}, true);
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    r = sync({{"processing_version", 4}, {"raw_detail", "off"}, {"capture_sharpening", customCs}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);
    r = sync({{"processing_version", 4}, {"capture_sharpening", {{"radius", 9.0}}}});
    assert(!r.ok && r.status == GuiStoreStatus::InvalidArgument);

    r = sync({{"processing_version", 4}, {"capture_sharpening", customCs}});
    assert(r.ok);
    st = settings();
    assert(!st.contains("rawDetail") && st.contains("captureSharpening"));
    assert(st.at("captureSharpening").at("radiusMode") == "manual");
    assert(st.at("captureSharpening").at("iterations") == 5);
    assert(st.at("captureSharpening").at("antiRinging") == false);

    r = sync({{"exposure", 0.4}});
    assert(r.ok && settings().contains("captureSharpening"));
    assert(settings().at("captureSharpening").at("radiusMode") == "manual");

    r = sync({{"raw_detail", "off"}});
    assert(r.ok && settings().contains("captureSharpening"));
    assert(settings().at("captureSharpening").at("enabled") == false);
    assert(settings().at("captureSharpening").at("radiusMode") == "manual");

    r = sync({{"capture_sharpening", nullptr}});
    assert(r.ok && !settings().contains("captureSharpening") && !settings().contains("rawDetail"));

    r = sync({{"capture_sharpening", {{"enabled", false}}}});
    assert(r.ok && !settings().contains("captureSharpening") && settings().at("rawDetail") == false);

    r = sync({{"capture_sharpening", customCs}});
    assert(r.ok && settings().contains("captureSharpening"));
    r = sync({{"processing_version", 3}});
    assert(r.ok && !settings().contains("captureSharpening") && !settings().contains("rawDetail"));

    r = winSync({{"processing_version", 4}, {"capture_sharpening", customCs}});
    assert(r.ok);
    wst = winSettings();
    assert(!wst.contains("RawDetail") && wst.contains("CaptureSharpening"));
    assert(wst.at("CaptureSharpening").at("RadiusMode") == "manual");
    assert(wst.at("CaptureSharpening").at("Iterations") == 5);
    r = winSync({{"exposure", 0.25}});
    assert(r.ok && winSettings().contains("CaptureSharpening"));
    r = winSync({{"processing_version", 3}});
    assert(r.ok && !winSettings().contains("CaptureSharpening") && !winSettings().contains("RawDetail"));

    {
        const auto macStaleDir = guard.dir / "mac-stale-v3";
        const auto winStaleDir = guard.dir / "win-stale-v3";
        const Json macSeed = {
            {"version", 1},
            {"records", {{photoPath, {
                {"identity", {{"path", photoPath}, {"size", 7}, {"modified", 750000000.25}, {"fileNumber", 4}}},
                {"state", {
                    {"filmID", ""},
                    {"masterRecipeID", nullptr},
                    {"settings", {
                        {"settingsVersion", 2},
                        {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
                        {"rawDetail", false},
                    }},
                }},
            }}}},
        };
        writeRaw(macStaleDir / "Edits" / "edits.json", macSeed.dump());
        const Json macUpgradeReq = {
            {"data_dir", pathToUtf8(macStaleDir)},
            {"photo_path", photoPath},
            {"is_raster", false},
            {"adjustments", {{"processing_version", 4}}},
        };
        assert(syncPhotoEditFromRequestJson(macUpgradeReq.dump(), macOpts).ok);
        const Json macUpgraded = Json::parse(readRaw(macStaleDir / "Edits" / "edits.json"))
            .at("records").at(photoPath).at("state").at("settings");
        assert(macUpgraded.at("processing").at("version") == 4);
        assert(!macUpgraded.contains("rawDetail"));

        const Json winSeed = {
            {"Version", 1},
            {"Records", {{photoPath, {
                {"Identity", {{"Path", photoPath}, {"Size", 7}, {"LastWriteUtcTicks", 100}}},
                {"Look", nullptr},
                {"Settings", {
                    {"SettingsVersion", 2},
                    {"Values", Json::array({1.0, 0.0, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
                    {"Processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
                    {"RawDetail", false},
                }},
            }}}},
        };
        writeRaw(winStaleDir / "Edits" / "edits.json", winSeed.dump());
        const Json winUpgradeReq = {
            {"data_dir", pathToUtf8(winStaleDir)},
            {"photo_path", photoPath},
            {"is_raster", false},
            {"adjustments", {{"processing_version", 4}}},
        };
        assert(syncPhotoEditFromRequestJson(winUpgradeReq.dump(), winOpts).ok);
        const Json winUpgraded = Json::parse(readRaw(winStaleDir / "Edits" / "edits.json"))
            .at("Records").at(photoPath).at("Settings");
        assert(winUpgraded.at("Processing").at("version") == 4);
        assert(!winUpgraded.contains("RawDetail"));
    }

    const Json presetV4 = {
        {"data_dir", pathToUtf8(guard.dir / "presets")},
        {"name", "V4 look"},
        {"is_raw", true},
        {"processing_version", 4},
        {"values", {{"light.exposure", 0.25}}},
    };
    assert(savePresetFromRequestJson(presetV4.dump()).ok);
    Json presetV5 = presetV4;
    presetV5["name"] = "V5 look";
    presetV5["processing_version"] = 5;
    assert(savePresetFromRequestJson(presetV5.dump()).ok);
    Json presetV6 = presetV4;
    presetV6["name"] = "V6 look";
    presetV6["processing_version"] = 6;
    const auto p6 = savePresetFromRequestJson(presetV6.dump());
    assert(!p6.ok && p6.status == GuiStoreStatus::InvalidArgument);
    Json presetOverflow = presetV4;
    presetOverflow["name"] = "V5 overflow look";
    presetOverflow["processing_version"] = int64_t{4294967301LL};
    const auto pOverflow = savePresetFromRequestJson(presetOverflow.dump());
    assert(!pOverflow.ok && pOverflow.status == GuiStoreStatus::InvalidArgument);

    GuiStoreOptions winPresetOpts;
    winPresetOpts.targetPlatform = GuiStorePlatform::Windows;
    Json winPreset = presetV4;
    winPreset["data_dir"] = pathToUtf8(guard.dir / "win-presets");
    winPreset["name"] = "Windows v4 look";
    assert(savePresetFromRequestJson(winPreset.dump(), winPresetOpts).ok);
    winPreset["name"] = "Windows v5 look";
    winPreset["processing_version"] = 5;
    assert(savePresetFromRequestJson(winPreset.dump(), winPresetOpts).ok);
    winPreset["name"] = "Windows v6 look";
    winPreset["processing_version"] = 6;
    const auto w6 = savePresetFromRequestJson(winPreset.dump(), winPresetOpts);
    assert(!w6.ok && w6.status == GuiStoreStatus::InvalidArgument);
    winPreset["name"] = "Windows v3 look";
    winPreset["processing_version"] = 3;
    assert(savePresetFromRequestJson(winPreset.dump(), winPresetOpts).ok);
}

void testWp4InputProfileV4Hygiene() {
    TempDirGuard guard("rawlab-gui-store-wp4-ip");
    const auto photo = guard.dir / "wp4_input.ARW";
    writeRaw(photo, "RAWDATA");
    const std::string photoPath = pathToUtf8(photo);
    const Json sampleProfile = {
        {"source", "dcp_file"},
        {"sha256", std::string(64, 'a')},
        {"profileName", "Camera Neutral Custom"},
        {"uniqueCameraModel", "Sony ILCE-7M4"},
        {"hueSatMap", true},
        {"lookTable", false},
        {"toneCurve", true},
    };

    GuiStoreOptions macOpts;
    macOpts.targetPlatform = GuiStorePlatform::MacOS;
    macOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.macModified = 750000000.25;
        id.macFileNumber = 14;
        return id;
    };

    GuiStoreOptions winOpts;
    winOpts.targetPlatform = GuiStorePlatform::Windows;
    winOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.winModifiedTicks = 100;
        id.winCreatedTicks = 50;
        id.winFileId = "wp4-win-id";
        return id;
    };

    {
        const auto macDir = guard.dir / "mac-v4";
        const Json macSeed = {
            {"version", 1},
            {"records", {{photoPath, {
                {"identity", {{"path", photoPath}, {"size", 7}, {"modified", 750000000.25}, {"fileNumber", 14}}},
                {"state", {
                    {"filmID", ""},
                    {"masterRecipeID", nullptr},
                    {"settings", {
                        {"settingsVersion", 2},
                        {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
                        {"inputProfile", sampleProfile},
                    }},
                }},
            }}}},
        };
        writeRaw(macDir / "Edits" / "edits.json", macSeed.dump());

        const Json tweakReq = {
            {"data_dir", pathToUtf8(macDir)},
            {"photo_path", photoPath},
            {"is_raster", false},
            {"adjustments", {{"exposure", 0.25}}},
        };
        assert(syncPhotoEditFromRequestJson(tweakReq.dump(), macOpts).ok);
        Json st = Json::parse(readRaw(macDir / "Edits" / "edits.json"))
            .at("records").at(photoPath).at("state").at("settings");
        assert(st.at("processing").at("version") == 4);
        assert(st.at("exposure") == 0.25);
        assert(st.at("inputProfile") == sampleProfile);

        const Json downgradeReq = {
            {"data_dir", pathToUtf8(macDir)},
            {"photo_path", photoPath},
            {"is_raster", false},
            {"adjustments", {{"processing_version", 3}}},
        };
        assert(syncPhotoEditFromRequestJson(downgradeReq.dump(), macOpts).ok);
        st = Json::parse(readRaw(macDir / "Edits" / "edits.json"))
            .at("records").at(photoPath).at("state").at("settings");
        assert(st.at("processing").at("version") == 3);
        assert(!st.contains("inputProfile"));
    }

    {
        const auto macStaleDir = guard.dir / "mac-stale-v3";
        const Json macSeed = {
            {"version", 1},
            {"records", {{photoPath, {
                {"identity", {{"path", photoPath}, {"size", 7}, {"modified", 750000000.25}, {"fileNumber", 14}}},
                {"state", {
                    {"filmID", ""},
                    {"masterRecipeID", nullptr},
                    {"settings", {
                        {"settingsVersion", 2},
                        {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
                        {"inputProfile", sampleProfile},
                    }},
                }},
            }}}},
        };
        writeRaw(macStaleDir / "Edits" / "edits.json", macSeed.dump());
        const Json upgradeReq = {
            {"data_dir", pathToUtf8(macStaleDir)},
            {"photo_path", photoPath},
            {"is_raster", false},
            {"adjustments", {{"processing_version", 4}}},
        };
        assert(syncPhotoEditFromRequestJson(upgradeReq.dump(), macOpts).ok);
        const Json st = Json::parse(readRaw(macStaleDir / "Edits" / "edits.json"))
            .at("records").at(photoPath).at("state").at("settings");
        assert(st.at("processing").at("version") == 4);
        assert(!st.contains("inputProfile"));
    }

    {
        const auto winDir = guard.dir / "win-v4";
        const Json winSeed = {
            {"Version", 1},
            {"Records", {{photoPath, {
                {"Identity", {{"Path", photoPath}, {"Size", 7}, {"LastWriteUtcTicks", 100}}},
                {"Look", nullptr},
                {"Settings", {
                    {"SettingsVersion", 2},
                    {"Values", Json::array({1.0, 0.0, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
                    {"Processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
                    {"InputProfile", sampleProfile},
                }},
            }}}},
        };
        writeRaw(winDir / "Edits" / "edits.json", winSeed.dump());

        const Json tweakReq = {
            {"data_dir", pathToUtf8(winDir)},
            {"photo_path", photoPath},
            {"is_raster", false},
            {"adjustments", {{"exposure", 0.3}}},
        };
        assert(syncPhotoEditFromRequestJson(tweakReq.dump(), winOpts).ok);
        Json st = Json::parse(readRaw(winDir / "Edits" / "edits.json"))
            .at("Records").at(photoPath).at("Settings");
        assert(st.at("Processing").at("version") == 4);
        assert(st.at("InputProfile") == sampleProfile);

        const Json downgradeReq = {
            {"data_dir", pathToUtf8(winDir)},
            {"photo_path", photoPath},
            {"is_raster", false},
            {"adjustments", {{"processing_version", 3}}},
        };
        assert(syncPhotoEditFromRequestJson(downgradeReq.dump(), winOpts).ok);
        st = Json::parse(readRaw(winDir / "Edits" / "edits.json"))
            .at("Records").at(photoPath).at("Settings");
        assert(st.at("Processing").at("version") == 3);
        assert(!st.contains("InputProfile"));
    }

    {
        const auto winStaleDir = guard.dir / "win-stale-v3";
        const Json winSeed = {
            {"Version", 1},
            {"Records", {{photoPath, {
                {"Identity", {{"Path", photoPath}, {"Size", 7}, {"LastWriteUtcTicks", 100}}},
                {"Look", nullptr},
                {"Settings", {
                    {"SettingsVersion", 2},
                    {"Values", Json::array({1.0, 0.0, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0})},
                    {"Processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
                    {"InputProfile", sampleProfile},
                }},
            }}}},
        };
        writeRaw(winStaleDir / "Edits" / "edits.json", winSeed.dump());
        const Json upgradeReq = {
            {"data_dir", pathToUtf8(winStaleDir)},
            {"photo_path", photoPath},
            {"is_raster", false},
            {"adjustments", {{"processing_version", 4}}},
        };
        assert(syncPhotoEditFromRequestJson(upgradeReq.dump(), winOpts).ok);
        const Json st = Json::parse(readRaw(winStaleDir / "Edits" / "edits.json"))
            .at("Records").at(photoPath).at("Settings");
        assert(st.at("Processing").at("version") == 4);
        assert(!st.contains("InputProfile"));
    }
}

void testAgentProvenanceAndPreApplyAutoSnapshot() {
    TempDirGuard guard("rawlab-gui-store-prov-snap");
    const auto macDir = guard.dir / "mac-data";
    const auto photoPath = "/Photos/Agent/IMG_0001.ARW";

    GuiStoreOptions macOpts;
    macOpts.targetPlatform = GuiStorePlatform::MacOS;
    macOpts.readIdentity = [](const std::string& path, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = path;
        id.size = 4096;
        id.macModified = 1700000000.0;
        id.macFileNumber = 101;
        return id;
    };

    const Json userReq = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPath},
        {"is_raster", false},
        {"source_kind", "user"},
        {"source_note", "Manual baseline"},
        {"source_timestamp_ms", 10000},
        {"adjustments", {{"exposure", 0.3}}},
    };
    const auto rUser = syncPhotoEditFromRequestJson(userReq.dump(), macOpts);
    assert(rUser.ok);
    const Json jUser = Json::parse(rUser.resultJson);
    assert(jUser.at("source_kind") == "user");
    assert(jUser.at("auto_snapshot_id").is_null());

    std::string firstSnapId;
    for (int i = 1; i <= 2; ++i) {
        const Json agentReq = {
            {"data_dir", pathToUtf8(macDir)},
            {"photo_path", photoPath},
            {"is_raster", false},
            {"source_kind", "agent_cli"},
            {"source_note", "Iteration " + std::to_string(i)},
            {"source_timestamp_ms", 20000 + i},
            {"snapshot_session_id", "ipc-takeover-42"},
            {"adjustments", {{"exposure", 0.3 + 0.2 * i}}},
        };
        const auto rAgent = syncPhotoEditFromRequestJson(agentReq.dump(), macOpts);
        assert(rAgent.ok);
        const Json jAgent = Json::parse(rAgent.resultJson);
        assert(jAgent.at("source_kind") == "agent_cli");
        assert(jAgent.at("auto_snapshot_id").is_string());
        if (i == 1) firstSnapId = jAgent.at("auto_snapshot_id").get<std::string>();
        else assert(jAgent.at("auto_snapshot_id").get<std::string>() == firstSnapId);
    }

    const Json mcpReq = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPath},
        {"is_raster", false},
        {"adjustments", {{"exposure", 1.1}}},
    };
    const auto rMcp = syncPhotoEditFromRequestJson(mcpReq.dump(), macOpts);
    assert(rMcp.ok);
    const Json jMcp = Json::parse(rMcp.resultJson);
    assert(jMcp.at("source_kind") == "agent_mcp");
    assert(jMcp.at("auto_snapshot_id").is_string());
    assert(jMcp.at("auto_snapshot_id").get<std::string>() != firstSnapId);

    const Json badReq = {
        {"data_dir", pathToUtf8(macDir)},
        {"photo_path", photoPath},
        {"is_raster", false},
        {"source_kind", "invalid_actor"},
        {"adjustments", {{"exposure", 0.0}}},
    };
    const auto rBad = syncPhotoEditFromRequestJson(badReq.dump(), macOpts);
    assert(!rBad.ok && rBad.status == GuiStoreStatus::InvalidArgument);
}

// 没有记录的照片与编辑器里的新照片同一起点；已有记录（包括没写版本的旧记录）不受新默认影响。
void testSyncWithoutRecordStartsLikeANewPhoto() {
    TempDirGuard guard("rawlab-gui-store-new-photo");
    const bool denoise = sony2fuji::waveletDenoiseAvailable();
    for (const bool windows : {false, true}) {
        const auto dataDir = guard.dir / (windows ? "win" : "mac");
        const auto editsFile = dataDir / "Edits" / "edits.json";
        const char* versionKey = windows ? "Processing" : "processing";
        const char* waveletKey = windows ? "Denoise" : "waveletNoiseReduction";
        GuiStoreOptions opts;
        opts.targetPlatform = windows ? GuiStorePlatform::Windows : GuiStorePlatform::MacOS;
        opts.readIdentity = [](const std::string& path, GuiStorePlatform) {
            GuiStoreFileIdentity id;
            id.path = path;
            id.size = 7;
            return id;
        };
        auto sync = [&](const std::string& photo, const Json& adjustments, bool isRaster = false) {
            const auto r = syncPhotoEditFromRequestJson(Json{{"data_dir", pathToUtf8(dataDir)}, {"photo_path", photo},
                {"is_raster", isRaster}, {"adjustments", adjustments}}.dump(), opts);
            if (!r.ok) std::cerr << photo << ": " << r.message << "\n";
            assert(r.ok);
            const Json saved = Json::parse(readRaw(editsFile));
            return windows ? saved.at("Records").at(photo).at("Settings")
                           : saved.at("records").at(photo).at("state").at("settings");
        };
        auto denoiseOn = [&](const Json& st) {
            return st.contains(waveletKey) && st.at(waveletKey).at(windows ? "Enabled" : "enabled") == true;
        };

        // 旧记录没写版本：仍按原来的方式补成 3，不能变成新照片的版本，也不能多出降噪。
        const std::string oldPhoto = "/P/Old.ARW";
        const Json oldRecord = windows
            ? Json{{"Version", 1}, {"Records", {{oldPhoto, {{"Identity", {{"Path", oldPhoto}, {"Length", 7}, {"Modified", 0}, {"Created", 0}}},
                {"Settings", {{"SettingsVersion", 2}, {"Values", {1.0, 0.2, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0}}}}, {"Look", nullptr}}}}}}
            : Json{{"version", 1}, {"records", {{oldPhoto, {{"identity", {{"path", oldPhoto}, {"size", 7}, {"modified", 0.0}, {"fileNumber", 0}}},
                {"state", {{"filmID", ""}, {"masterRecipeID", nullptr}, {"settings", {{"exposure", 0.2}}}}}}}}}};
        writeRaw(editsFile, oldRecord.dump());
        Json st = sync(oldPhoto, {{"contrast", 10}});
        assert(st.at(versionKey).at("version") == 3 && !denoiseOn(st));

        const std::string raw = "/P/New.ARW";
        st = sync(raw, {{"exposure", 0.3}});
        assert(st.at(versionKey).at("version") == 5 && denoiseOn(st) == denoise);
        if (denoise) {
            const Json& w = st.at(waveletKey);
            assert(w.at(windows ? "Luma" : "luma") == 0.0 && w.at(windows ? "Chroma" : "chroma") == 10.0 &&
                w.at(windows ? "Coarse" : "coarse") == 0.0);
        }
        auto db = sony2fuji::store::EditStoreSqlite::openEditsOnly(dataDir,
            windows ? sony2fuji::store::StorePlatform::Windows : sony2fuji::store::StorePlatform::MacOS);
        const Json snaps = Json::parse(db->listEditSnapshotsJson(raw, "sdr")).at("snapshots");
        assert(snaps.size() == 1);
        const Json& before = snaps.at(0).at("payload").at("settings");
        assert(before.at("processing").at("version") == 5 && before.at("exposure") == 0.0);
        assert(before.at("exposureMode") == "preview_display");
        assert((before.contains("waveletNoiseReduction") &&
            before.at("waveletNoiseReduction").at("enabled") == true) == denoise);

        st = sync("/P/New.jpg", {{"exposure", 0.3}}, true);
        assert(st.at(versionKey).at("version") == 5 && !denoiseOn(st));
        st = sync("/P/New.X3f", {{"exposure", 0.3}});
        assert(st.at(versionKey).at("version") == 5 && !denoiseOn(st));

        // 调用方写明的照用，之后的编辑沿用记录自己的版本。
        st = sync("/P/Four.ARW", {{"processing_version", 4}});
        assert(st.at(versionKey).at("version") == 4 && !denoiseOn(st));
        st = sync("/P/Four.ARW", {{"exposure", 0.3}});
        assert(st.at(versionKey).at("version") == 4 && !denoiseOn(st));
        st = sync("/P/Off.ARW", {{"wavelet", {{"enabled", false}}}});
        assert(st.at(versionKey).at("version") == 5 && !denoiseOn(st));
        st = sync("/P/Detail.ARW", {{"raw_detail", "off"}});
        assert(st.at(versionKey).at("version") == 5 && st.at(windows ? "RawDetail" : "rawDetail") == false);

        const auto preset = savePresetFromRequestJson(Json{{"data_dir", pathToUtf8(dataDir)}, {"name", "New"},
            {"values", {{"light.exposure", 0.5}}}}.dump(), opts);
        assert(preset.ok);
        const Json presets = Json::parse(readRaw(dataDir / "Presets" / "presets.json")).at("presets");
        assert(presets.at(0).at("payload").at("source").at("processing_version") == 5);
    }
}

void testLinuxDesktopPresetAndPhotoEditSync() {
#if defined(__linux__) && !defined(__ANDROID__)
    assert(currentHostPlatform() == GuiStorePlatform::Linux);
#endif
    TempDirGuard guard("rawlab-gui-store-linux");
    const auto dataDir = guard.dir / "data";
    const auto photo = guard.dir / "IMG_LINUX_0001.ARW";
    const auto sibling = guard.dir / "IMG_LINUX_0002.ARW";
    writeRaw(photo, "LINUXRAWDATA");
    writeRaw(sibling, "SIBLINGDATA");

    GuiStoreOptions linuxOpts;
    linuxOpts.targetPlatform = GuiStorePlatform::Linux;
#if defined(_WIN32)
    linuxOpts.readIdentity = [](const std::string& path, GuiStorePlatform platform) {
        assert(platform == GuiStorePlatform::Linux);
        GuiStoreFileIdentity id;
        id.path = path;
        id.size = 12;
        id.macModified = 750000123.5;
        id.macFileNumber = 777001;
        return id;
    };
#endif

    const Json presetReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"name", "Linux Portra"},
        {"is_raw", true},
        {"processing_version", 3},
        {"values", {
            {"light.exposure", 0.4},
            {"looks.reference", {{"kind", "builtin"}, {"id", "classic_chrome"}}},
            {"looks.strength", 0.75},
        }},
    };
    const auto presetRes = savePresetFromRequestJson(presetReq.dump(), linuxOpts);
    assert(presetRes.ok);
    const Json presetOut = Json::parse(presetRes.resultJson);
    assert(presetOut.at("action") == "created");
    assert(std::filesystem::is_regular_file(dataDir / "Presets" / "presets.json"));
    assert(std::filesystem::is_regular_file(dataDir / "Presets" / "presets.db"));

    const std::string photoPathStr = pathToUtf8(photo);
    const std::string siblingPathStr = pathToUtf8(sibling);

    const Json createEditReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"film_id", "builtin:classic_chrome"},
        {"adjustments", {{"exposure", 0.55}, {"processing_version", 2}}},
    };
    const auto sync1 = syncPhotoEditFromRequestJson(createEditReq.dump(), linuxOpts);
    assert(sync1.ok);
    const Json j1 = Json::parse(sync1.resultJson);
    assert(j1.at("action") == "created");
    assert(j1.at("filmID") == "builtin:classic_chrome");
    assert(j1.at("source_kind") == "agent_mcp");
    assert(j1.at("auto_snapshot_id").is_string() && !j1.at("auto_snapshot_id").get<std::string>().empty());

    const auto editsJsonPath = dataDir / "Edits" / "edits.json";
    assert(std::filesystem::is_regular_file(editsJsonPath));
    assert(std::filesystem::is_regular_file(dataDir / "Edits" / "edits.db"));
    assert(std::filesystem::is_regular_file(dataDir / "Edits" / ".edits.notify"));

    const std::string photoKey = j1.at("photo_path").get<std::string>();
    Json doc1 = Json::parse(readRaw(editsJsonPath));
    assert(doc1.contains("records"));
    assert(doc1.at("records").contains(photoKey));
    assert(doc1.at("records").at(photoKey).at("identity").at("size") == 12);
    assert(doc1.at("records").at(photoKey).at("identity").at("fileNumber").get<uint64_t>() > 0);
    assert(doc1.at("records").at(photoKey).at("state").at("settings").at("exposure") == 0.55);

    const std::string siblingSlice =
        std::string(R"({"identity":{"fileNumber":42,"modified":1,"path":)") +
        Json(siblingPathStr).dump() + R"(,"size":11},"state":{"filmID":"builtin:velvia","settings":{"exposure":0.2}}})";
    doc1["records"][photoKey]["state"]["settings"]["customLinuxUntouched"] = "preserve-me";
    const std::string seededRaw =
        "{\"records\":{" +
        Json(photoKey).dump() + ":" + doc1.at("records").at(photoKey).dump() + "," +
        Json(siblingPathStr).dump() + ":" + siblingSlice +
        "},\"version\":1}";
    writeRaw(editsJsonPath, seededRaw);

    const Json updateEditReq = {
        {"data_dir", pathToUtf8(dataDir)},
        {"photo_path", photoPathStr},
        {"is_raster", false},
        {"adjustments", {{"exposure", 1.05}, {"processing_version", 3}}},
    };
    const auto sync2 = syncPhotoEditFromRequestJson(updateEditReq.dump(), linuxOpts);
    assert(sync2.ok);
    const Json j2 = Json::parse(sync2.resultJson);
    assert(j2.at("action") == "updated");

    const std::string afterRaw = readRaw(editsJsonPath);
    assert(afterRaw.find(siblingSlice) != std::string::npos);
    const Json doc2 = Json::parse(afterRaw);
    const Json& st2 = doc2.at("records").at(photoKey).at("state").at("settings");
    assert(st2.at("exposure") == 1.05);
    assert(st2.at("customLinuxUntouched") == "preserve-me");
}

void testV27SnapshotAndWindowsSnakeCaseCaptureSharpeningStore() {
    TempDirGuard guard("rawlab-gui-store-v27-cs");
    const auto dataDir = guard.dir / "data";
    std::filesystem::create_directories(dataDir);
    const std::string photoPath = "C:\\Photos\\V27_Auto.ARW";
    const Json winPayload = {
        {"Look", "builtin:provia"},
        {"Settings", {
            {"SchemaVersion", 27},
            {"Processing", {{"version", 4}}},
            {"CaptureSharpening", {
                {"enabled", true},
                {"radius_mode", "auto"},
                {"radius", 0.80},
                {"threshold_mode", "auto"},
                {"threshold", 50.0},
                {"iterations", 5},
                {"anti_ringing", true},
                {"corner_boost", 0.15},
            }},
        }},
    };
    auto db = sony2fuji::store::EditStoreSqlite::openEditsOnly(
        dataDir, sony2fuji::store::StorePlatform::Windows);
    const Json winEditRecord = {
        {"Identity", {{"Path", photoPath}, {"Size", 1024}, {"ModifiedTicks", 638500000000000000LL}}},
        {"Look", "builtin:provia"},
        {"Settings", winPayload.at("Settings")},
    };
    db->upsertEdit(photoPath, winEditRecord.dump());

    const Json createReq = {
        {"photo_key", photoPath},
        {"rendition", "sdr"},
        {"name", "Auto CS v27"},
        {"schema_version", 27},
        {"payload", winPayload},
    };
    const std::string createdJson = db->createEditSnapshotJson(createReq.dump());
    const Json created = Json::parse(createdJson);
    assert(created.at("schema_version") == 27);
    assert(created.at("payload").at("settings").at("captureSharpening").at("radiusMode") == "auto");
    assert(created.at("payload").at("settings").at("captureSharpening").at("iterations") == 5);

    const std::string listJson = db->listEditSnapshotsJson(photoPath, "sdr");
    const Json listed = Json::parse(listJson);
    assert(listed.at("snapshots").size() == 1);
    assert(listed.at("snapshots").at(0).at("schema_version") == 27);
    assert(!listed.contains("unusable") || listed.at("unusable").empty());
}

void testV28RasterMaskSyncAndSnapshots() {
    const Json raster = {{"width", 2}, {"height", 2}, {"encoding", "zlib-r8"}, {"data", "eNpj+N/gAAAEQQHA"},
                         {"source", "apple-vision/subject/1"}, {"rect", {0.25, 0.5, 0.75, 1.0}}};
    const auto masksWith = [](Json component) {
        return Json{{"layers", Json::array({Json{{"id", "subject"}, {"components", Json::array({std::move(component)})},
                                                 {"adjustments", {{"exposure_ev", 0.5}}}}})}};
    };
    const Json rasterMasks = masksWith({{"kind", "raster"}, {"op", "add"}, {"raster", raster}});
    const Json plainMasks = masksWith({{"kind", "luminance_range"}, {"op", "add"},
        {"luminance_range", {{"low", 0.2}, {"high", 0.8}, {"low_feather", 0.1}, {"high_feather", 0.1}}}});
    const Json spotHeal = {{"items", Json::array({Json{{"id", "s1"}, {"mode", "heal"}, {"shape", "circle"},
        {"source_mode", "auto"}, {"radius", 0.03}, {"target", {{"x", 0.7}, {"y", 0.5}}}}})}};

    for (const auto platform : {GuiStorePlatform::MacOS, GuiStorePlatform::Windows, GuiStorePlatform::Linux}) {
        TempDirGuard guard("rawlab-gui-store-v28");
        const auto dataDir = guard.dir / "data";
        const bool windows = platform == GuiStorePlatform::Windows;
        const std::string photoPath = windows ? "C:\\Photos\\V28.ARW" : pathToUtf8(guard.dir / "V28.ARW");
        GuiStoreOptions opts;
        opts.targetPlatform = platform;
        // 在另一种系统上模拟目标平台时读不到它的文件身份，所以三个平台都注入。
        opts.readIdentity = [](const std::string& path, GuiStorePlatform) {
            GuiStoreFileIdentity id;
            id.path = path;
            id.size = 4096;
            id.macModified = 750000123.5;
            id.macFileNumber = 777028;
            id.winModifiedTicks = 638500000000000000LL;
            id.winCreatedTicks = 638400000000000000LL;
            return id;
        };
        const auto sync = [&](const Json& adjustments) {
            const auto result = syncPhotoEditFromRequestJson(Json{
                {"data_dir", pathToUtf8(dataDir)}, {"photo_path", photoPath}, {"is_raster", false},
                {"adjustments", adjustments}}.dump(), opts);
            assert(result.ok);
            const std::string key = Json::parse(result.resultJson).at("photo_path");
            const Json saved = Json::parse(readRaw(dataDir / "Edits" / "edits.json"));
            return windows ? saved.at("Records").at(key).at("Settings")
                           : saved.at("records").at(key).at("state").at("settings");
        };
        const char* versionKey = windows ? "SchemaVersion" : "schemaVersion";
        const char* masksKey = windows ? "LocalMasks" : "localMasks";
        const auto savedRaster = [&](const Json& settings) {
            return settings.at(masksKey).at("layers").at(0).at("components").at(0).at("raster");
        };

        Json settings = sync({{"local_masks", rasterMasks}});
        assert(settings.at(versionKey) == 28);
        assert(savedRaster(settings) == raster);
        settings = sync({{"spot_heal", spotHeal}});
        assert(settings.at(versionKey) == 28);
        assert(savedRaster(settings) == raster);
        settings = sync({{"exposure", 0.25}});
        assert(settings.at(versionKey) == 28);
        assert(savedRaster(settings) == raster);
        settings = sync({{"local_masks", plainMasks}});
        assert(settings.at(versionKey) == 27);
        settings = sync({{"local_masks", rasterMasks}, {"spot_heal", nullptr}});
        assert(settings.at(versionKey) == 28);

        auto db = sony2fuji::store::EditStoreSqlite::openEditsOnly(dataDir,
            windows ? sony2fuji::store::StorePlatform::Windows : sony2fuji::store::StorePlatform::MacOS);
        const Json payload = windows ? Json{{"Look", nullptr}, {"Settings", settings}} : Json{{"settings", settings}};
        const auto snapshot = [&](int version) {
            return db->createEditSnapshotJson(Json{{"photo_key", photoPath}, {"rendition", "sdr"}, {"name", "Subject"},
                {"schema_version", version}, {"payload", payload}}.dump());
        };
        const Json created = Json::parse(snapshot(28));
        assert(created.at("schema_version") == 28);
        const Json& snapshotSettings = created.at("payload").at("settings");
        assert(snapshotSettings.at("localMasks").at("layers").at(0).at("components").at(0).at("raster") == raster);
        bool rejected = false;
        try { (void)snapshot(29); } catch (const StoreError&) { rejected = true; }
        assert(rejected);
    }
}

void testRasterRelativeWbUnifiedCrossPlatformInterop() {
    TempDirGuard guard("rawlab-gui-store-raster-wb-interop");
    const auto fixturePath = std::filesystem::path(__FILE__).parent_path() / "store" / "raster-relative-wb-v6-interop.json";
    const Json fixture = Json::parse(readRaw(fixturePath));
    const Json& expected = fixture.at("expected");
    const double expTemp = expected.at("temperature").get<double>();
    const double expTint = expected.at("tint").get<double>();
    const Json& expOv = expected.at("recipeOverlay");

    const auto macDir = guard.dir / "mac";
    const auto winDir = guard.dir / "win";
    const auto fallbackWinDir = guard.dir / "win_fallback";
    const auto jpgPhoto = guard.dir / "sample.jpg";
    const auto plainJpg = guard.dir / "plain.jpg";
    const auto rawPhoto = guard.dir / "sample.arw";
    writeRaw(jpgPhoto, "JPGDATA");
    writeRaw(plainJpg, "JPGDATA");
    writeRaw(rawPhoto, "RAWDATA");
    const std::string jpgStr = pathToUtf8(jpgPhoto);
    const std::string plainJpgStr = pathToUtf8(plainJpg);
    const std::string rawStr = pathToUtf8(rawPhoto);

    GuiStoreOptions macOpts;
    macOpts.targetPlatform = GuiStorePlatform::MacOS;
    macOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.macFileNumber = 9102;
        id.macModified = 1710000100.0;
        return id;
    };

    GuiStoreOptions winOpts;
    winOpts.targetPlatform = GuiStorePlatform::Windows;
    winOpts.readIdentity = [&](const std::string& p, GuiStorePlatform) {
        GuiStoreFileIdentity id;
        id.path = p;
        id.size = 7;
        id.winModifiedTicks = 638500000000000000LL;
        id.winCreatedTicks = 638400000000000000LL;
        return id;
    };

    // 1. Mac format: JPG with v6 recipe and plain JPG both write "拍摄时设置" + temperature/tint; RAW still writes "自定义"
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", jpgStr}, {"is_raster", true},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.25}, {"contrast", -6.0}, {"white_balance_mode", "relative"},
                         {"temperature", expTemp}, {"tint", expTint}, {"recipe_overlay", expOv}}},
    }.dump(), macOpts).ok);
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", plainJpgStr}, {"is_raster", true},
        {"adjustments", {{"white_balance_mode", "relative"}, {"temperature", expTemp}, {"tint", expTint}}},
    }.dump(), macOpts).ok);
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(macDir)}, {"photo_path", rawStr}, {"is_raster", false},
        {"adjustments", {{"white_balance_mode", "temperature"}, {"temperature", 5400.0}, {"tint", 8.0}}},
    }.dump(), macOpts).ok);

    const Json macDoc = Json::parse(readRaw(macDir / "Edits" / "edits.json"));
    const Json& macJpg = macDoc.at("records").at(jpgStr).at("state").at("settings");
    assert(macJpg.at("whiteBalanceMode") == "拍摄时设置" && macJpg.at("temperature") == expTemp && macJpg.at("tint") == expTint);
    const Json& macPlain = macDoc.at("records").at(plainJpgStr).at("state").at("settings");
    assert(macPlain.at("whiteBalanceMode") == "拍摄时设置" && macPlain.at("temperature") == expTemp && macPlain.at("tint") == expTint);
    const Json& macRaw = macDoc.at("records").at(rawStr).at("state").at("settings");
    assert(macRaw.at("whiteBalanceMode") == "自定义" && macRaw.at("temperature") == 5400.0 && macRaw.at("tint") == 8.0);

    {
        auto macDb = sony2fuji::store::EditStoreSqlite::openEditsOnly(macDir, sony2fuji::store::StorePlatform::MacOS);
        sony2fuji::store::EditRecordEntry entry;
        assert(macDb->getEdit(jpgStr, false, entry));
        const Json dbSettings = Json::parse(entry.canonicalStateJson).at("settings");
        assert(dbSettings.at("whiteBalanceMode") == "拍摄时设置");
        assert(dbSettings.at("temperature") == expTemp && dbSettings.at("tint") == expTint);
    }

    // 2. Windows format: JPG with v6 recipe and plain JPG both write CameraWhiteBalance=true + Values[2..3]; RAW writes false
    const std::string winJpg = "C:\\Photos\\sample.jpg";
    const std::string winPlain = "C:\\Photos\\plain.jpg";
    const std::string winRaw = "C:\\Photos\\sample.arw";
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(winDir)}, {"photo_path", winJpg}, {"is_raster", true},
        {"master_recipe_id", "hamada_daylight_v2"},
        {"adjustments", {{"exposure", 0.25}, {"contrast", -6.0}, {"white_balance_mode", "relative"},
                         {"temperature", expTemp}, {"tint", expTint}, {"recipe_overlay", expOv}}},
    }.dump(), winOpts).ok);
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(winDir)}, {"photo_path", winPlain}, {"is_raster", true},
        {"adjustments", {{"white_balance_mode", "relative"}, {"temperature", expTemp}, {"tint", expTint}}},
    }.dump(), winOpts).ok);
    assert(syncPhotoEditFromRequestJson(Json{
        {"data_dir", pathToUtf8(winDir)}, {"photo_path", winRaw}, {"is_raster", false},
        {"adjustments", {{"white_balance_mode", "temperature"}, {"temperature", 5400.0}, {"tint", 8.0}}},
    }.dump(), winOpts).ok);

    const Json winDoc = Json::parse(readRaw(winDir / "Edits" / "edits.json"));
    const Json& winJpgS = winDoc.at("Records").at(winJpg).at("Settings");
    assert(winJpgS.at("CameraWhiteBalance") == true && winJpgS.at("Values")[2] == expTemp && winJpgS.at("Values")[3] == expTint);
    const Json& winPlainS = winDoc.at("Records").at(winPlain).at("Settings");
    assert(winPlainS.at("CameraWhiteBalance") == true && winPlainS.at("Values")[2] == expTemp && winPlainS.at("Values")[3] == expTint);
    const Json& winRawS = winDoc.at("Records").at(winRaw).at("Settings");
    assert(winRawS.at("CameraWhiteBalance") == false && winRawS.at("Values")[2] == 5400.0 && winRawS.at("Values")[3] == 8.0);

    {
        auto winDb = sony2fuji::store::EditStoreSqlite::openEditsOnly(winDir, sony2fuji::store::StorePlatform::Windows);
        sony2fuji::store::EditRecordEntry entry;
        assert(winDb->getEdit(winJpg, false, entry));
        const Json dbSettings = Json::parse(entry.canonicalStateJson).at("settings");
        assert(dbSettings.at("CameraWhiteBalance") == true);
        assert(dbSettings.at("Values")[2] == expTemp && dbSettings.at("Values")[3] == expTint);
    }

    // 3. Canonical-to-Windows fallback (edit_store_legacy_canon.cpp) treats "camera", "拍摄时设置", and legacy "relative" as CameraWhiteBalance=true
    for (const std::string& wbMode : std::vector<std::string>{"camera", "relative"}) {
        const auto subDir = fallbackWinDir / wbMode;
        Json canonState = fixture.at("canonical_record");
        canonState["settings"]["whiteBalanceMode"] = wbMode;
        {
            auto db = sony2fuji::store::EditStoreSqlite::openEditsOnly(subDir, sony2fuji::store::StorePlatform::Windows);
            db->upsertEdit(winJpg, Json{{"identity", fixture.at("windows_record").at("Identity")}, {"state", canonState}}.dump());
        }
        assert(syncPhotoEditFromRequestJson(Json{
            {"data_dir", pathToUtf8(subDir)}, {"photo_path", winJpg}, {"is_raster", true},
            {"adjustments", {{"exposure", 0.30}}},
        }.dump(), winOpts).ok);
        const Json fbDoc = Json::parse(readRaw(subDir / "Edits" / "edits.json"));
        const Json& fbS = fbDoc.at("Records").at(winJpg).at("Settings");
        assert(fbS.at("CameraWhiteBalance") == true);
        assert(fbS.at("Values")[2] == expTemp && fbS.at("Values")[3] == expTint);
    }

    // 4. Shared Linux/Mac fixture record migrates through MacOS EditStoreSqlite preserving camera + 4400K/+24
    const auto migrateDir = guard.dir / "mac_migrate";
    writeRaw(migrateDir / "Edits" / "edits.json", Json{
        {"version", 1},
        {"records", {{jpgStr, fixture.at("mac_mcp_and_linux_record")}}},
    }.dump());
    {
        auto db = sony2fuji::store::EditStoreSqlite::openEditsOnly(migrateDir, sony2fuji::store::StorePlatform::MacOS);
        (void)db->migrateLegacy();
        sony2fuji::store::EditRecordEntry entry;
        assert(db->getEdit(jpgStr, false, entry));
        const Json canonSettings = Json::parse(entry.canonicalStateJson).at("settings");
        assert(canonSettings.at("whiteBalanceMode") == "camera");
        assert(canonSettings.at("temperature") == expTemp && canonSettings.at("tint") == expTint);
    }
}

// 库里有 200 条记录、edits.json 里只有 128 条且被外部改了其中 1 条时，同步后仍保留全部 200 条且外部修改生效。
void testExternalEditsJsonReconcilePreservesUnlistedDbRecords() {
    TempDirGuard guard("rawlab-gui-store-reconcile-200");
    for (const bool windows : {false, true}) {
        const auto dataDir = guard.dir / (windows ? "win-200" : "mac-200");
        GuiStoreOptions opts;
        opts.targetPlatform = windows ? GuiStorePlatform::Windows : GuiStorePlatform::MacOS;
        opts.readIdentity = [](const std::string& path, GuiStorePlatform) {
            GuiStoreFileIdentity id;
            id.path = path;
            id.size = 4096;
            id.macModified = 760000000.0;
            id.macFileNumber = 1001;
            id.winModifiedTicks = 638600000000000000LL;
            id.winCreatedTicks = 638500000000000000LL;
            id.winFileId = "abcd1234-00000001-00000009";
            return id;
        };

        auto photoKeyAt = [&](int idx) -> std::string {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "IMG_%04d.ARW", idx);
            return windows
                ? ("C:\\Photos\\" + std::string(buf))
                : pathToUtf8(guard.dir / buf);
        };

        // 先通过 sync_photo_edit 写入 200 条记录：前 128 条会镜像进 edits.json，第 129~200 条仅存在于 edits.db。
        for (int i = 0; i < 200; ++i) {
            const Json req = {
                {"data_dir", pathToUtf8(dataDir)},
                {"photo_path", photoKeyAt(i)},
                {"is_raster", false},
                {"auto_snapshot", false},
                {"adjustments", {{"exposure", static_cast<double>(i) * 0.01}}},
            };
            const auto res = syncPhotoEditFromRequestJson(req.dump(), opts);
            assert(res.ok);
        }

        // 给第 150 条（不在 edits.json 里）写一条迁移回执，验证外部重导也不会清空未列出的回执。
        {
            auto db = sony2fuji::store::EditStoreSqlite::openEditsOnly(
                dataDir,
                windows ? sony2fuji::store::StorePlatform::Windows : sony2fuji::store::StorePlatform::MacOS);
            db->upsertProcessingMigration(photoKeyAt(150), R"({"status":"kept","targetVersion":3})");
        }

        const auto editsJsonPath = dataDir / "Edits" / "edits.json";
        Json diskDoc = Json::parse(readRaw(editsJsonPath));
        const char* const recordsKey = windows ? "Records" : "records";
        assert(diskDoc.at(recordsKey).size() == 128u);

        // 外部直接修改 edits.json 中的第 10 条记录。
        const std::string editedInJsonKey = photoKeyAt(10);
        if (windows) {
            diskDoc[recordsKey][editedInJsonKey]["Settings"]["Values"][1] = 1.75;
        } else {
            diskDoc[recordsKey][editedInJsonKey]["state"]["settings"]["exposure"] = 1.75;
        }
        writeRaw(editsJsonPath, diskDoc.dump(2));

        // 触发一次 sync_photo_edit（修改第 199 条），驱动 reconcileExternalEditsJsonLocked。
        const Json triggerReq = {
            {"data_dir", pathToUtf8(dataDir)},
            {"photo_path", photoKeyAt(199)},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"exposure", -0.85}}},
        };
        const auto triggerRes = syncPhotoEditFromRequestJson(triggerReq.dump(), opts);
        assert(triggerRes.ok);

        // 打开数据库核对：200 条记录全部保留，第 10 条外部修改生效，第 129~198 条原值未丢，第 199 条新同步生效。
        auto db = sony2fuji::store::EditStoreSqlite::openEditsOnly(
            dataDir,
            windows ? sony2fuji::store::StorePlatform::Windows : sony2fuji::store::StorePlatform::MacOS);
        const Json listed = Json::parse(db->listEditsJson());
        assert(listed.at("keys").size() == 200u);

        auto readRecordExposure = [](const sony2fuji::store::EditRecordEntry& rec) -> double {
            const Json st = Json::parse(rec.canonicalStateJson).at("settings");
            if (st.contains("exposure")) {
                return st.at("exposure").get<double>();
            }
            return st.at("Values").at(1).get<double>();
        };

        sony2fuji::store::EditRecordEntry rec10;
        assert(db->getEdit(editedInJsonKey, false, rec10));
        assert(std::abs(readRecordExposure(rec10) - 1.75) < 1e-6);

        sony2fuji::store::EditRecordEntry rec150;
        assert(db->getEdit(photoKeyAt(150), false, rec150));
        assert(std::abs(readRecordExposure(rec150) - 1.50) < 1e-6);

        std::string mig150;
        assert(db->getProcessingMigration(photoKeyAt(150), mig150));
        assert(Json::parse(mig150).at("status") == "kept");

        sony2fuji::store::EditRecordEntry rec199;
        assert(db->getEdit(photoKeyAt(199), false, rec199));
        assert(std::abs(readRecordExposure(rec199) - (-0.85)) < 1e-6);
    }
}

int main() {
    testPresetLifecycleAndUnreadablePreservation();
    testHdrVersionsAndValidation();
    testMacEditSyncCanonicalV2MergeAndMigrations();
    testWindowsEditSyncSchemaMergeAndOrdinalIgnoreCase();
    testSymlinkRejections();
    testMacPartialMergeAndZeroResets();
    testPartialSyncKeepsMissingExposureMode();
    testOverflowVersionAndNormalizedUnreadablePresetCollision();
    testV014MacAndWindowsRoundTripExplicitResetsAndOrthogonalPreservation();
    testAnalogPresetValidationAndDesktopEditSync();
    testMasterRecipeSettingsVersionDefaultsAndPreservation();
    testMasterRecipeV6OverlaySwitchFromOriginalAndUnknownRoundTrip();
    testRasterRelativeWbUnifiedCrossPlatformInterop();
    testProcessingV4AndRawDetailSync();
    testWp4InputProfileV4Hygiene();
    testAgentProvenanceAndPreApplyAutoSnapshot();
    testSyncWithoutRecordStartsLikeANewPhoto();
    testLinuxDesktopPresetAndPhotoEditSync();
    testV27SnapshotAndWindowsSnakeCaseCaptureSharpeningStore();
    testV28RasterMaskSyncAndSnapshots();
    testExternalEditsJsonReconcilePreservesUnlistedDbRecords();
    std::cout << "gui_store_tests passed\n";
    return 0;
}
