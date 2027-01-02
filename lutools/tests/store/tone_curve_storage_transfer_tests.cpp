#include "domain/recipe/adjustment_transfer.h"
#include "domain/recipe/agent_mask_edit.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/recipe/params_binary_tlv.h"
#include "domain/store/edit_store_sqlite.h"
#include "domain/tone/photo_tone_curve.h"
#include "nlohmann/json.hpp"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/edit_recipe_transfer.h"
#include "sony2fuji/gui_store.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace sony2fuji;

namespace {

#define REQUIRE(cond) requireImpl((cond), #cond, __FILE__, __LINE__)

void requireImpl(bool cond, const char* expr, const char* file, int line) {
    if (!cond) {
        std::cerr << file << ":" << line << ": FAILED: " << expr << "\n";
        std::exit(1);
    }
}

struct TempDir {
    fs::path path;
    TempDir()
        : path(fs::temp_directory_path() /
               ("rawlab-curve-260-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        REQUIRE(fs::create_directories(path));
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

bool frameContainsTag(const std::vector<uint8_t>& frame, tlv::Tag target) {
    if (frame.size() < tlv::kFrameHeaderBytes) return false;
    const uint32_t count = static_cast<uint32_t>(frame[8]) |
                           (static_cast<uint32_t>(frame[9]) << 8) |
                           (static_cast<uint32_t>(frame[10]) << 16) |
                           (static_cast<uint32_t>(frame[11]) << 24);
    size_t off = tlv::kFrameHeaderBytes;
    for (uint32_t i = 0; i < count && off + tlv::kRecordHeaderBytes <= frame.size(); ++i) {
        const uint16_t tag = static_cast<uint16_t>(frame[off]) |
                             (static_cast<uint16_t>(frame[off + 1]) << 8);
        const uint32_t len = static_cast<uint32_t>(frame[off + 4]) |
                             (static_cast<uint32_t>(frame[off + 5]) << 8) |
                             (static_cast<uint32_t>(frame[off + 6]) << 16) |
                             (static_cast<uint32_t>(frame[off + 7]) << 24);
        if (tag == static_cast<uint16_t>(target)) return true;
        off += tlv::kRecordHeaderBytes + static_cast<size_t>(len);
    }
    return false;
}

Json makeBaseRecipeJson(int schemaVersion) {
    return {
        {"schema_version", schemaVersion},
        {"processing", {{"family", "rawlab"}, {"version", 5}, {"quality", "standard"}}},
        {"input", {{"path", "chart.dng"}, {"type", "raw"}}},
        {"edits", {
            {"exposure", {{"mode", "preview_display"}, {"ev", 0.0}}},
            {"white_balance", {{"mode", "camera"}}},
        }},
        {"output", {{"path", "out.tif"}, {"format", "tiff"}}},
    };
}

void testRecipeJsonAndValidation() {
    // 1. 保持色相曲线（带下降控制点与非 100 优化饱和度）读写往返与版本 30
    Json hpDoc = makeBaseRecipeJson(30);
    hpDoc["edits"]["tone"] = {
        {"s_curve", 0.0},
        {"curve", {
            {"mode", "custom"},
            {"points", {{0.0, 0.0}, {88.0 / 255.0, 188.0 / 255.0}, {168.0 / 255.0, 76.0 / 255.0}, {1.0, 1.0}}},
            {"algorithm", "hue_preserving"},
            {"refine_saturation", 42.5},
            {"channels", {
                {"red", {{"mode", "custom"}, {"points", {{0.05, 0.9}, {0.95, 0.1}}}}},
            }},
        }},
    };
    EditRecipe parsedHp;
    std::string err;
    REQUIRE(parseEditRecipe(hpDoc.dump(), parsedHp, err));
    REQUIRE(parsedHp.schemaVersion == 30u);
    REQUIRE(parsedHp.curveAlgorithm == EditToneCurveAlgorithm::HuePreserving);
    REQUIRE(std::abs(parsedHp.curveRefineSaturation - 42.5f) < 1e-5f);

    const std::string dumpedHp = serializeEditRecipe(parsedHp);
    const Json reparsedHpJson = Json::parse(dumpedHp);
    REQUIRE(reparsedHpJson.at("schema_version").get<int>() == 30);
    REQUIRE(reparsedHpJson["edits"]["tone"]["curve"]["algorithm"] == "hue_preserving");
    REQUIRE(std::abs(reparsedHpJson["edits"]["tone"]["curve"]["refine_saturation"].get<double>() - 42.5) < 1e-5);

    // 2. 优化饱和度为 100 时省略 refine_saturation，只写 algorithm
    parsedHp.curveRefineSaturation = 100.0f;
    const Json dumped100 = Json::parse(serializeEditRecipe(parsedHp));
    REQUIRE(dumped100.at("schema_version").get<int>() == 30);
    REQUIRE(dumped100["edits"]["tone"]["curve"]["algorithm"] == "hue_preserving");
    REQUIRE(!dumped100["edits"]["tone"]["curve"].contains("refine_saturation"));

    // 3. 整块曲线回到默认时去掉两个新字段，输出与旧记录逐字节一致
    EditRecipe baselineDefault;
    REQUIRE(parseEditRecipe(makeBaseRecipeJson(29).dump(), baselineDefault, err));
    const std::string baselineBytes = serializeEditRecipe(baselineDefault);

    parsedHp.toneCurve.mode = SONY2FUJI_CURVE_LEGACY;
    parsedHp.toneCurve.count = 0;
    parsedHp.channelCurves[0].mode = SONY2FUJI_CURVE_LEGACY;
    parsedHp.channelCurves[0].count = 0;
    parsedHp.curveRefineSaturation = 30.0f;
    const std::string resetBytes = serializeEditRecipe(parsedHp);
    REQUIRE(resetBytes == baselineBytes);

    // 4. 显式写 per_channel 时输出不带新字段，与未写时逐字节一致
    Json pcExplicitDoc = makeBaseRecipeJson(30);
    pcExplicitDoc["edits"]["tone"] = {
        {"curve", {
            {"mode", "custom"},
            {"points", {{0.0, 0.0}, {0.5, 0.6}, {1.0, 1.0}}},
            {"algorithm", "per_channel"},
        }},
    };
    Json pcOmittedDoc = makeBaseRecipeJson(29);
    pcOmittedDoc["edits"]["tone"] = {
        {"curve", {
            {"mode", "custom"},
            {"points", {{0.0, 0.0}, {0.5, 0.6}, {1.0, 1.0}}},
        }},
    };
    EditRecipe pcExplicit, pcOmitted;
    REQUIRE(parseEditRecipe(pcExplicitDoc.dump(), pcExplicit, err));
    REQUIRE(parseEditRecipe(pcOmittedDoc.dump(), pcOmitted, err));
    REQUIRE(serializeEditRecipe(pcExplicit) == serializeEditRecipe(pcOmitted));

    // 5. 非法组合必须明确报错
    EditRecipe dummy;
    Json badSchema = hpDoc;
    badSchema["schema_version"] = 29;
    REQUIRE(!parseEditRecipe(badSchema.dump(), dummy, err));

    Json badRefineOnPc = pcOmittedDoc;
    badRefineOnPc["schema_version"] = 30;
    badRefineOnPc["edits"]["tone"]["curve"]["refine_saturation"] = 50.0;
    REQUIRE(!parseEditRecipe(badRefineOnPc.dump(), dummy, err));

    Json badSCurve = hpDoc;
    badSCurve["edits"]["tone"]["s_curve"] = 0.2;
    badSCurve["edits"]["tone"]["curve"]["mode"] = "legacy";
    badSCurve["edits"]["tone"]["curve"]["points"] = Json::array();
    badSCurve["edits"]["tone"]["curve"]["parametric"] = {{"highlights", -20.0}};
    REQUIRE(!parseEditRecipe(badSCurve.dump(), dummy, err));

    Json badApplyLum = hpDoc;
    badApplyLum["edits"]["tone"]["curve"]["apply_to_luminosity"] = true;
    REQUIRE(!parseEditRecipe(badApplyLum.dump(), dummy, err));

    Json badDecreasingPc = pcOmittedDoc;
    badDecreasingPc["edits"]["tone"]["curve"]["points"] = {{0.0, 0.0}, {0.35, 0.7}, {0.65, 0.3}, {1.0, 1.0}};
    REQUIRE(!parseEditRecipe(badDecreasingPc.dump(), dummy, err));

    // HDR 与局部蒙版不支持新曲线算法
    Json badHdr = {
        {"schema_version", 30},
        {"input", {{"path", "hdr.hif"}, {"type", "hdr"}}},
        {"hdr", {{"processing_version", 10}, {"peak_limit_ev", 0.0}}},
        {"edits", {
            {"tone", {{"curve", {
                {"mode", "custom"},
                {"points", {{0.0, 0.0}, {0.5, 0.6}, {1.0, 1.0}}},
                {"algorithm", "hue_preserving"},
            }}}},
        }},
        {"output", {{"path", "out.jpg"}, {"format", "jpeg_hdr"}}},
    };
    REQUIRE(!parseEditRecipe(badHdr.dump(), dummy, err));

    Json badMaskRecipe = makeBaseRecipeJson(30);
    badMaskRecipe["edits"]["local_masks"] = {
        {"layers", Json::array({{
            {"id", "layer-1"},
            {"enabled", true},
            {"inverted", false},
            {"amount", 1.0},
            {"components", Json::array({{
                {"id", "comp-1"},
                {"kind", "linear_gradient"},
                {"op", "add"},
                {"enabled", true},
                {"inverted", false},
                {"opacity", 1.0},
                {"linear", {{"start", {{"x", 0.0}, {"y", 0.0}}}, {"end", {{"x", 1.0}, {"y", 1.0}}}, {"feather", 0.5}}},
            }})},
            {"adjustments", {{"tone_curve", {
                {"mode", "custom"},
                {"points", {{0.0, 0.0}, {0.4, 0.8}, {0.7, 0.2}, {1.0, 1.0}}},
                {"algorithm", "hue_preserving"},
            }}}},
        }})},
    };
    REQUIRE(!parseEditRecipe(badMaskRecipe.dump(), dummy, err));

    const auto maskOutcome = applyAgentMaskEdit(
        R"({"layers":[]})",
        R"({"layers":[]})",
        badMaskRecipe["edits"]["local_masks"].dump().c_str());
    REQUIRE(maskOutcome.reason != SONY2FUJI_AGENT_MASK_EDIT_OK);
}

void testBinaryTlvRoundtrip() {
    CanonicalEditState base;
    base.schemaVersion = 29;
    base.exposureMode = RawExposureMode::PreviewDisplay;
    const auto baseFrame = tlv::encodeFullSnapshot(base);
    REQUIRE(!frameContainsTag(baseFrame, tlv::Tag::CurveAlgorithm));
    REQUIRE(!frameContainsTag(baseFrame, tlv::Tag::CurveRefineSaturation));

    CanonicalEditState hp = base;
    hp.schemaVersion = 30;
    hp.curveAlgorithm = ToneCurveAlgorithm::HuePreserving;
    hp.curveRefineSaturation = 35.0f;
    hp.toneCurve.mode = ToneCurveMode::Custom;
    hp.toneCurve.count = 4;
    hp.toneCurve.points[0] = {0.0, 0.0};
    hp.toneCurve.points[1] = {0.35, 0.75};
    hp.toneCurve.points[2] = {0.65, 0.25};
    hp.toneCurve.points[3] = {1.0, 1.0};

    const auto hpFrame = tlv::encodeFullSnapshot(hp);
    REQUIRE(frameContainsTag(hpFrame, tlv::Tag::CurveAlgorithm));
    REQUIRE(frameContainsTag(hpFrame, tlv::Tag::CurveRefineSaturation));

    CanonicalEditState decoded;
    tlv::FrameOp op{};
    std::string err;
    REQUIRE(tlv::decodeEditStateBinaryFrame(hpFrame.data(), hpFrame.size(), false, base, decoded, op, &err));
    REQUIRE(decoded.schemaVersion == 30u);
    REQUIRE(decoded.curveAlgorithm == ToneCurveAlgorithm::HuePreserving);
    REQUIRE(std::abs(decoded.curveRefineSaturation - 35.0f) < 1e-5f);
    REQUIRE(decoded.toneCurve.count == 4u);
    REQUIRE(std::abs(decoded.toneCurve.points[2].y - 0.25) < 1e-9);

    // refine_saturation == 100 时不写 0x0211；曲线回到默认时 0x0210/0x0211 都不写且与基线逐字节一致
    hp.curveRefineSaturation = 100.0f;
    const auto hp100Frame = tlv::encodeFullSnapshot(hp);
    REQUIRE(frameContainsTag(hp100Frame, tlv::Tag::CurveAlgorithm));
    REQUIRE(!frameContainsTag(hp100Frame, tlv::Tag::CurveRefineSaturation));

    hp.toneCurve = ToneCurveConfig{};
    hp.curveRefineSaturation = 20.0f;
    const auto resetFrame = tlv::encodeFullSnapshot(hp);
    REQUIRE(resetFrame == baseFrame);

    // 非法补丁帧：per_channel 下写 refine_saturation 报错
    tlv::FrameBuilder badPatch(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
    badPatch.addF32(tlv::Tag::CurveRefineSaturation, 50.0f);
    const auto badBytes = badPatch.build();
    CanonicalEditState dummy;
    REQUIRE(!tlv::decodeEditStateBinaryFrame(badBytes.data(), badBytes.size(), true, base, dummy, op, &err));
}

void testStoreSwitchRulesAndSnapshots() {
    TempDir tmp;
    const fs::path macDir = tmp.path / "mac";
    const fs::path winDir = tmp.path / "win";
    const std::string macPhoto = "/Volumes/WorkDisk/Roll01/DSC0001.ARW";
    const std::string winPhoto = "D:\\Photos\\Roll01\\DSC0001.ARW";

    gui_store::GuiStoreOptions macOpts;
    macOpts.targetPlatform = gui_store::GuiStorePlatform::MacOS;
    macOpts.clockMillis = []() { return int64_t{1735689600000}; };
    macOpts.generateUuid = []() { return std::string("11111111-2222-4333-8444-555555555555"); };
    macOpts.readIdentity = [](const std::string& p, gui_store::GuiStorePlatform) {
        gui_store::GuiStoreFileIdentity id;
        id.path = p;
        id.size = 4096;
        id.macModified = 757382400.0;
        id.macFileNumber = 42;
        return id;
    };

    gui_store::GuiStoreOptions winOpts = macOpts;
    winOpts.targetPlatform = gui_store::GuiStorePlatform::Windows;
    winOpts.readIdentity = [](const std::string& p, gui_store::GuiStorePlatform) {
        gui_store::GuiStoreFileIdentity id;
        id.path = p;
        id.size = 4096;
        id.winModifiedTicks = 638712864000000000LL;
        id.winCreatedTicks = 638712864000000000LL;
        id.winFileId = "0x0001:0x002a";
        return id;
    };

    // 默认总开关现在应为 PerChannel
    REQUIRE(defaultNewToneCurveAlgorithm() == ToneCurveAlgorithm::PerChannel);

    // 1. 开关=PerChannel：新照片未写 algorithm 时按旧算法校验，下降曲线拒绝，普通曲线不写 algorithm
    {
        ScopedNewToneCurveAlgorithmForTesting guard(ToneCurveAlgorithm::PerChannel);
        Json badDecReq = {
            {"data_dir", macDir.u8string()},
            {"photo_path", macPhoto},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"tone_curve", {
                {"mode", "custom"},
                {"points", {{0.0, 0.0}, {0.35, 0.8}, {0.65, 0.2}, {1.0, 1.0}}},
            }}}},
        };
        REQUIRE(!gui_store::syncPhotoEditFromRequestJson(badDecReq.dump(), macOpts).ok);

        Json okPcReq = badDecReq;
        okPcReq["adjustments"]["tone_curve"]["points"] = {{0.0, 0.0}, {0.5, 0.65}, {1.0, 1.0}};
        REQUIRE(gui_store::syncPhotoEditFromRequestJson(okPcReq.dump(), macOpts).ok);
    }

    // 2. 开关=HuePreserving：已有 per_channel 曲线的照片继续编辑仍保持 per_channel
    {
        ScopedNewToneCurveAlgorithmForTesting guard(ToneCurveAlgorithm::HuePreserving);
        Json editExistingPc = {
            {"data_dir", macDir.u8string()},
            {"photo_path", macPhoto},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"tone_curve", {
                {"mode", "custom"},
                {"points", {{0.0, 0.0}, {0.35, 0.8}, {0.65, 0.2}, {1.0, 1.0}}},
            }}}},
        };
        // 因为库里已有 per_channel 曲线，未显式传 algorithm 时维持 per_channel，下降点应报错
        REQUIRE(!gui_store::syncPhotoEditFromRequestJson(editExistingPc.dump(), macOpts).ok);

        // 先把整块曲线重置回默认，再画曲线：重新算新曲线，采用开关的 hue_preserving！
        Json resetCurve = {
            {"data_dir", macDir.u8string()},
            {"photo_path", macPhoto},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"tone_curve", {{"mode", "legacy"}, {"points", Json::array()}}}}},
        };
        REQUIRE(gui_store::syncPhotoEditFromRequestJson(resetCurve.dump(), macOpts).ok);

        // 新曲线上传 apply_to_luminosity: true 时自动转成 refine_saturation: 0 并返回 notes 说明
        Json newCurveWithLum = editExistingPc;
        newCurveWithLum["adjustments"]["tone_curve"]["apply_to_luminosity"] = true;
        const auto res = gui_store::syncPhotoEditFromRequestJson(newCurveWithLum.dump(), macOpts);
        REQUIRE(res.ok);
        const Json resJ = Json::parse(res.resultJson);
        REQUIRE(resJ.contains("notes") && resJ["notes"].is_array() && !resJ["notes"].empty());

        auto st = store::EditStoreSqlite::openEditsOnly(macDir, store::StorePlatform::MacOS);
        store::EditRecordEntry entry;
        REQUIRE(st->getEdit(macPhoto, false, entry));
        const Json canon = Json::parse(entry.canonicalStateJson);
        const Json& tc = canon["settings"]["toneCurveConfig"];
        REQUIRE(tc["algorithm"] == "hue_preserving");
        REQUIRE(tc["refine_saturation"].get<double>() == 0.0);
        REQUIRE(!tc.contains("apply_to_luminosity"));

        // R4：老脚本对已有 hue_preserving 曲线的照片连续第二次传 apply_to_luminosity: true（未写 algorithm）同样成功转换
        Json secondCurveWithLum = newCurveWithLum;
        secondCurveWithLum["adjustments"]["tone_curve"]["points"] = {{0.0, 0.0}, {0.30, 0.72}, {0.70, 0.28}, {1.0, 1.0}};
        const auto res2 = gui_store::syncPhotoEditFromRequestJson(secondCurveWithLum.dump(), macOpts);
        REQUIRE(res2.ok);
        const Json res2J = Json::parse(res2.resultJson);
        REQUIRE(res2J.contains("notes") && res2J["notes"].is_array() && !res2J["notes"].empty());
        REQUIRE(st->getEdit(macPhoto, false, entry));
        const Json canon2 = Json::parse(entry.canonicalStateJson);
        REQUIRE(canon2["settings"]["toneCurveConfig"]["algorithm"] == "hue_preserving");
        REQUIRE(canon2["settings"]["toneCurveConfig"]["refine_saturation"].get<double>() == 0.0);
        REQUIRE(!canon2["settings"]["toneCurveConfig"].contains("apply_to_luminosity"));
        REQUIRE(std::abs(canon2["settings"]["toneCurveConfig"]["points"][1][1].get<double>() - 0.72) < 1e-6);

        // 显式写了 algorithm: "hue_preserving" 又带 apply_to_luminosity: true 仍必须报 invalid_argument
        Json badExplicitAlgoWithLum = secondCurveWithLum;
        badExplicitAlgoWithLum["adjustments"]["tone_curve"]["algorithm"] = "hue_preserving";
        const auto badExplicitRes = gui_store::syncPhotoEditFromRequestJson(badExplicitAlgoWithLum.dump(), macOpts);
        REQUIRE(!badExplicitRes.ok);
        REQUIRE(badExplicitRes.code == "invalid_argument");

        // 未写 algorithm 但同时带 apply_to_luminosity: true 与 refine_saturation 仍必须报错
        Json badComboWithLum = secondCurveWithLum;
        badComboWithLum["adjustments"]["tone_curve"]["refine_saturation"] = 40.0;
        const auto badComboRes = gui_store::syncPhotoEditFromRequestJson(badComboWithLum.dump(), macOpts);
        REQUIRE(!badComboRes.ok);
        REQUIRE(badComboRes.code == "invalid_argument");

        // 快照 schema_version 30 来回读写
        Json snapReq = {
            {"photo_key", macPhoto},
            {"rendition", "sdr"},
            {"name", "curve-v30"},
            {"schema_version", 30},
            {"payload_json", entry.canonicalStateJson},
        };
        const Json createdSnap = Json::parse(st->createEditSnapshotJson(snapReq.dump()));
        std::string loadedSnapStr;
        REQUIRE(st->getEditSnapshotJson(createdSnap.at("snapshot_id").get<std::string>(), loadedSnapStr));
        const Json loadedSnap = Json::parse(loadedSnapStr);
        REQUIRE(loadedSnap.at("schema_version").get<int>() == 30);
        REQUIRE(loadedSnap["payload"]["settings"]["toneCurveConfig"]["algorithm"] == "hue_preserving");

        // Windows 路径下同样支持新曲线读写与重置清理
        Json winNew = {
            {"data_dir", winDir.u8string()},
            {"photo_path", winPhoto},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"tone_curve", {
                {"mode", "custom"},
                {"points", {{0.0, 0.0}, {0.3, 0.75}, {0.7, 0.25}, {1.0, 1.0}}},
                {"refine_saturation", 65.0},
            }}}},
        };
        REQUIRE(gui_store::syncPhotoEditFromRequestJson(winNew.dump(), winOpts).ok);
        auto winSt = store::EditStoreSqlite::openEditsOnly(winDir, store::StorePlatform::Windows);
        store::EditRecordEntry winEntry;
        REQUIRE(winSt->getEdit(winPhoto, false, winEntry));
        const Json winCanon = Json::parse(winEntry.canonicalStateJson);
        REQUIRE(winCanon["settings"]["Curve"]["algorithm"] == "hue_preserving");
        REQUIRE(std::abs(winCanon["settings"]["Curve"]["refine_saturation"].get<double>() - 65.0) < 1e-6);

        // Windows 已有新曲线照片连续收到未写 algorithm + apply_to_luminosity: true 也正常转成 refine_saturation: 0
        Json winRepeatLum = {
            {"data_dir", winDir.u8string()},
            {"photo_path", winPhoto},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"tone_curve", {
                {"mode", "custom"},
                {"points", {{0.0, 0.0}, {0.35, 0.70}, {0.65, 0.30}, {1.0, 1.0}}},
                {"apply_to_luminosity", true},
            }}}},
        };
        const auto winRepeatRes = gui_store::syncPhotoEditFromRequestJson(winRepeatLum.dump(), winOpts);
        REQUIRE(winRepeatRes.ok);
        REQUIRE(winSt->getEdit(winPhoto, false, winEntry));
        const Json winCanon2 = Json::parse(winEntry.canonicalStateJson);
        REQUIRE(winCanon2["settings"]["Curve"]["algorithm"] == "hue_preserving");
        REQUIRE(winCanon2["settings"]["Curve"]["refine_saturation"].get<double>() == 0.0);
        REQUIRE(!winCanon2["settings"]["Curve"].contains("apply_to_luminosity"));
    }

    // 即使总开关关回 PerChannel，已有 hue_preserving 曲线的照片再次收到未写 algorithm + apply_to_luminosity: true 也同样转换
    {
        Json thirdCurveWithLum = {
            {"data_dir", macDir.u8string()},
            {"photo_path", macPhoto},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"tone_curve", {
                {"mode", "custom"},
                {"points", {{0.0, 0.0}, {0.4, 0.68}, {0.7, 0.32}, {1.0, 1.0}}},
                {"apply_to_luminosity", true},
            }}}},
        };
        const auto res3 = gui_store::syncPhotoEditFromRequestJson(thirdCurveWithLum.dump(), macOpts);
        REQUIRE(res3.ok);
        const Json res3J = Json::parse(res3.resultJson);
        REQUIRE(res3J.contains("notes") && !res3J["notes"].empty());
    }

    // 2c. R5（总开关=HuePreserving）：明确写了非零 s_curve 且未写 algorithm、原曲线处于默认时，按老算法 per_channel 保存；四种组合全覆盖
    {
        ScopedNewToneCurveAlgorithmForTesting guard(ToneCurveAlgorithm::HuePreserving);
        gui_store::GuiStoreOptions r5MacOpts = macOpts;
        r5MacOpts.readIdentity = [](const std::string& p, gui_store::GuiStorePlatform) {
            gui_store::GuiStoreFileIdentity id;
            id.path = p;
            id.size = 4096;
            id.macModified = 757382400.0;
            id.macFileNumber = static_cast<uint64_t>(std::hash<std::string>{}(p)) | 1ULL;
            return id;
        };
        gui_store::GuiStoreOptions r5WinOpts = winOpts;
        r5WinOpts.readIdentity = [](const std::string& p, gui_store::GuiStorePlatform) {
            gui_store::GuiStoreFileIdentity id;
            id.path = p;
            id.size = 4096;
            id.winModifiedTicks = 638712864000000000LL;
            id.winCreatedTicks = 638712864000000000LL;
            id.winFileId = "0x0001:" + std::to_string(std::hash<std::string>{}(p));
            return id;
        };

        const fs::path r5Dir = tmp.path / "r5-scurve-mac";
        const fs::path r5WinDir = tmp.path / "r5-scurve-win";
        const std::string pOnlyS = "/Volumes/WorkDisk/Roll01/R5_ONLY_S.ARW";
        const std::string pSPlusParam = "/Volumes/WorkDisk/Roll01/R5_S_AND_PARAM.ARW";
        const std::string pExplicitHp = "/Volumes/WorkDisk/Roll01/R5_EXPLICIT_HP.ARW";
        const std::string pExistingHp = "/Volumes/WorkDisk/Roll01/R5_EXISTING_HP.ARW";
        const Json r5Param = {
            {"highlights", -25.0}, {"lights", 0.0}, {"darks", 0.0}, {"shadows", 0.0},
            {"split_shadow", 0.25}, {"split_midtone", 0.50}, {"split_highlight", 0.75},
        };

        // 组合 1：只写 s_curve: 20 -> 成功按老算法保存
        const auto r5c1 = gui_store::syncPhotoEditFromRequestJson(Json{
            {"data_dir", r5Dir.u8string()},
            {"photo_path", pOnlyS},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"s_curve", 20.0}}},
        }.dump(), r5MacOpts);
        REQUIRE(r5c1.ok);

        // 组合 2：未动过曲线的照片同时写 s_curve: 20 + 未写 algorithm 的 tone_curve（如参数曲线）-> 按老算法 per_channel 保存，不写 algorithm
        const auto r5c2 = gui_store::syncPhotoEditFromRequestJson(Json{
            {"data_dir", r5Dir.u8string()},
            {"photo_path", pSPlusParam},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {
                {"s_curve", 20.0},
                {"tone_curve", {{"parametric", r5Param}}},
            }},
        }.dump(), r5MacOpts);
        REQUIRE(r5c2.ok);
        auto r5St = store::EditStoreSqlite::openEditsOnly(r5Dir, store::StorePlatform::MacOS);
        store::EditRecordEntry e2;
        REQUIRE(r5St->getEdit(pSPlusParam, false, e2));
        const Json c2Canon = Json::parse(e2.canonicalStateJson);
        REQUIRE(std::abs(c2Canon["settings"]["toneCurve"].get<double>() - 20.0) < 1e-6);
        REQUIRE(!c2Canon["settings"]["toneCurveConfig"].contains("algorithm"));
        REQUIRE(std::abs(c2Canon["settings"]["toneCurveConfig"]["parametric"]["highlights"].get<double>() - (-25.0)) < 1e-6);

        // Windows 同样支持未动过曲线时 s_curve: 20 + 未写 algorithm 的 tone_curve 走 per_channel
        const std::string wSPlusParam = "D:\\Photos\\Roll01\\R5_S_AND_PARAM.ARW";
        const auto r5w2 = gui_store::syncPhotoEditFromRequestJson(Json{
            {"data_dir", r5WinDir.u8string()},
            {"photo_path", wSPlusParam},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {
                {"s_curve", 20.0},
                {"tone_curve", {{"parametric", r5Param}}},
            }},
        }.dump(), r5WinOpts);
        REQUIRE(r5w2.ok);
        auto r5WinSt = store::EditStoreSqlite::openEditsOnly(r5WinDir, store::StorePlatform::Windows);
        store::EditRecordEntry we2;
        REQUIRE(r5WinSt->getEdit(wSPlusParam, false, we2));
        const Json wc2Canon = Json::parse(we2.canonicalStateJson);
        REQUIRE(std::abs(wc2Canon["settings"]["Values"][7].get<double>() - 0.2) < 1e-6);
        REQUIRE(!wc2Canon["settings"]["Curve"].contains("algorithm"));

        // 组合 3：显式写 algorithm: "hue_preserving" 又带非零 s_curve -> 报错 invalid_argument
        const auto r5c3 = gui_store::syncPhotoEditFromRequestJson(Json{
            {"data_dir", r5Dir.u8string()},
            {"photo_path", pExplicitHp},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {
                {"s_curve", 20.0},
                {"tone_curve", {
                    {"algorithm", "hue_preserving"},
                    {"parametric", r5Param},
                }},
            }},
        }.dump(), r5MacOpts);
        REQUIRE(!r5c3.ok);
        REQUIRE(r5c3.code == "invalid_argument");
        REQUIRE(r5c3.message.find("s_curve") != std::string::npos);

        // 组合 4：照片上已有 hue_preserving 曲线时，再写非零 s_curve（无论是否同时带未写 algorithm 的 tone_curve）-> 均报错
        REQUIRE(gui_store::syncPhotoEditFromRequestJson(Json{
            {"data_dir", r5Dir.u8string()},
            {"photo_path", pExistingHp},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"tone_curve", {
                {"mode", "custom"},
                {"points", {{0.0, 0.0}, {0.35, 0.76}, {0.65, 0.26}, {1.0, 1.0}}},
            }}}},
        }.dump(), r5MacOpts).ok);

        const auto r5c4a = gui_store::syncPhotoEditFromRequestJson(Json{
            {"data_dir", r5Dir.u8string()},
            {"photo_path", pExistingHp},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"s_curve", 20.0}}},
        }.dump(), r5MacOpts);
        REQUIRE(!r5c4a.ok);
        REQUIRE(r5c4a.code == "invalid_argument");
        REQUIRE(r5c4a.message.find("s_curve") != std::string::npos);

        const auto r5c4b = gui_store::syncPhotoEditFromRequestJson(Json{
            {"data_dir", r5Dir.u8string()},
            {"photo_path", pExistingHp},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {
                {"s_curve", 20.0},
                {"tone_curve", {{"parametric", r5Param}}},
            }},
        }.dump(), r5MacOpts);
        REQUIRE(!r5c4b.ok);
        REQUIRE(r5c4b.code == "invalid_argument");
        REQUIRE(r5c4b.message.find("s_curve") != std::string::npos);
    }

    // 2b. 开关=PerChannel（默认）时显式传 algorithm="hue_preserving" 与 refine_saturation，必须落盘到 edits.db 与 edits.json
    {
        const fs::path expDir = tmp.path / "explicit-hp-mac";
        const std::string expPhoto = "/Volumes/TestDisk/Photos/explicit_hp.arw";
        Json explicitHpReq = {
            {"data_dir", expDir.u8string()},
            {"photo_path", expPhoto},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"tone_curve", {
                {"mode", "custom"},
                {"algorithm", "hue_preserving"},
                {"refine_saturation", 45.0},
                {"points", {{0.0, 0.0}, {0.35, 0.74}, {0.65, 0.28}, {1.0, 1.0}}},
            }}}},
        };
        REQUIRE(gui_store::syncPhotoEditFromRequestJson(explicitHpReq.dump(), macOpts).ok);
        auto expSt = store::EditStoreSqlite::openEditsOnly(expDir, store::StorePlatform::MacOS);
        store::EditRecordEntry expEntry;
        REQUIRE(expSt->getEdit(expPhoto, false, expEntry));
        const Json expCanon = Json::parse(expEntry.canonicalStateJson);
        const Json& expTc = expCanon["settings"]["toneCurveConfig"];
        REQUIRE(expTc.value("algorithm", "") == "hue_preserving");
        REQUIRE(std::abs(expTc.value("refine_saturation", -1.0) - 45.0) < 1e-6);

        std::ifstream jf(expDir / "Edits" / "edits.json", std::ios::binary);
        const Json mirrorDoc = Json::parse(std::string((std::istreambuf_iterator<char>(jf)), std::istreambuf_iterator<char>()));
        const Json& mirrorTc = mirrorDoc.at("records").at(expPhoto).at("state").at("settings").at("toneCurveConfig");
        REQUIRE(mirrorTc.value("algorithm", "") == "hue_preserving");
        REQUIRE(std::abs(mirrorTc.value("refine_saturation", -1.0) - 45.0) < 1e-6);

        // 显式 algorithm="per_channel" 带 refine_saturation 或下降点必须在进锁前报错拒绝
        const fs::path badDir = tmp.path / "explicit-pc-bad";
        Json badPcWithRs = explicitHpReq;
        badPcWithRs["data_dir"] = badDir.u8string();
        badPcWithRs["adjustments"]["tone_curve"]["algorithm"] = "per_channel";
        badPcWithRs["adjustments"]["tone_curve"]["points"] = {{0.0, 0.0}, {0.5, 0.6}, {1.0, 1.0}};
        REQUIRE(!gui_store::syncPhotoEditFromRequestJson(badPcWithRs.dump(), macOpts).ok);
        REQUIRE(!fs::exists(badDir / "Edits" / "edits.db"));
    }

    // 2c. N1: from_original=true 视为整块曲线回到默认，按总开关选算法；不带则保留原算法；显式 algorithm 优先
    {
        const fs::path foDir = tmp.path / "from-original-mac";
        const std::string foPhoto = "/Volumes/TestDisk/Photos/from_orig.arw";
        const std::string foSCurvePhoto = "/Volumes/TestDisk/Photos/from_orig_scurve.arw";
        Json seedOldCurve = {
            {"data_dir", foDir.u8string()},
            {"photo_path", foPhoto},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"tone_curve", {
                {"mode", "custom"},
                {"points", {{0.0, 0.0}, {0.5, 0.62}, {1.0, 1.0}}},
            }}}},
        };
        Json seedOldSCurve = {
            {"data_dir", foDir.u8string()},
            {"photo_path", foSCurvePhoto},
            {"is_raster", false},
            {"auto_snapshot", false},
            {"adjustments", {{"s_curve", 30.0}}},
        };
        {
            ScopedNewToneCurveAlgorithmForTesting guard(ToneCurveAlgorithm::PerChannel);
            REQUIRE(gui_store::syncPhotoEditFromRequestJson(seedOldCurve.dump(), macOpts).ok);
            REQUIRE(gui_store::syncPhotoEditFromRequestJson(seedOldSCurve.dump(), macOpts).ok);

            // 开关关着：不带与带 from_original=true 都是老算法，结果里没有 algorithm
            Json updNoFo = seedOldCurve;
            updNoFo["adjustments"]["tone_curve"]["points"] = {{0.0, 0.0}, {0.5, 0.68}, {1.0, 1.0}};
            REQUIRE(gui_store::syncPhotoEditFromRequestJson(updNoFo.dump(), macOpts).ok);
            auto st = store::EditStoreSqlite::openEditsOnly(foDir, store::StorePlatform::MacOS);
            store::EditRecordEntry ent;
            REQUIRE(st->getEdit(foPhoto, false, ent));
            REQUIRE(!Json::parse(ent.canonicalStateJson)["settings"]["toneCurveConfig"].contains("algorithm"));

            Json updWithFoOff = updNoFo;
            updWithFoOff["from_original"] = true;
            updWithFoOff["adjustments"]["tone_curve"]["points"] = {{0.0, 0.0}, {0.5, 0.70}, {1.0, 1.0}};
            REQUIRE(gui_store::syncPhotoEditFromRequestJson(updWithFoOff.dump(), macOpts).ok);
            REQUIRE(st->getEdit(foPhoto, false, ent));
            REQUIRE(!Json::parse(ent.canonicalStateJson)["settings"]["toneCurveConfig"].contains("algorithm"));
        }
        {
            ScopedNewToneCurveAlgorithmForTesting guard(ToneCurveAlgorithm::HuePreserving);
            auto st = store::EditStoreSqlite::openEditsOnly(foDir, store::StorePlatform::MacOS);
            store::EditRecordEntry ent;

            // 开关打开、不带 from_original：保持老算法（无 algorithm）
            Json updKeepOld = seedOldCurve;
            updKeepOld["adjustments"]["tone_curve"]["points"] = {{0.0, 0.0}, {0.5, 0.72}, {1.0, 1.0}};
            REQUIRE(gui_store::syncPhotoEditFromRequestJson(updKeepOld.dump(), macOpts).ok);
            REQUIRE(st->getEdit(foPhoto, false, ent));
            REQUIRE(!Json::parse(ent.canonicalStateJson)["settings"]["toneCurveConfig"].contains("algorithm"));

            // 开关打开、from_original=true 加新点：按总开关得到新算法 hue_preserving
            Json updFoNew = seedOldCurve;
            updFoNew["from_original"] = true;
            updFoNew["adjustments"]["tone_curve"]["points"] = {{0.0, 0.0}, {0.35, 0.78}, {0.65, 0.25}, {1.0, 1.0}};
            REQUIRE(gui_store::syncPhotoEditFromRequestJson(updFoNew.dump(), macOpts).ok);
            REQUIRE(st->getEdit(foPhoto, false, ent));
            REQUIRE(Json::parse(ent.canonicalStateJson)["settings"]["toneCurveConfig"].value("algorithm", "") == "hue_preserving");

            // 旧记录原本有 s_curve!=0，from_original=true 只设参数曲线：也算新曲线并清零旧 toneCurve
            Json updFoParamOverSCurve = {
                {"data_dir", foDir.u8string()},
                {"photo_path", foSCurvePhoto},
                {"is_raster", false},
                {"auto_snapshot", false},
                {"from_original", true},
                {"adjustments", {{"tone_curve", {
                    {"mode", "legacy"},
                    {"points", Json::array()},
                    {"parametric", {
                        {"highlights", 25.0}, {"lights", 0.0}, {"darks", 0.0}, {"shadows", 0.0},
                        {"split_shadow", 0.25}, {"split_midtone", 0.5}, {"split_highlight", 0.75},
                    }},
                }}}},
            };
            REQUIRE(gui_store::syncPhotoEditFromRequestJson(updFoParamOverSCurve.dump(), macOpts).ok);
            REQUIRE(st->getEdit(foSCurvePhoto, false, ent));
            const Json scCanon = Json::parse(ent.canonicalStateJson);
            REQUIRE(scCanon["settings"]["toneCurve"].get<double>() == 0.0);
            REQUIRE(scCanon["settings"]["toneCurveConfig"].value("algorithm", "") == "hue_preserving");

            // 显式写了 algorithm 的照旧听请求的
            Json updFoExplicitPc = seedOldCurve;
            updFoExplicitPc["from_original"] = true;
            updFoExplicitPc["adjustments"]["tone_curve"]["algorithm"] = "per_channel";
            updFoExplicitPc["adjustments"]["tone_curve"]["points"] = {{0.0, 0.0}, {0.5, 0.64}, {1.0, 1.0}};
            REQUIRE(gui_store::syncPhotoEditFromRequestJson(updFoExplicitPc.dump(), macOpts).ok);
            REQUIRE(st->getEdit(foPhoto, false, ent));
            REQUIRE(!Json::parse(ent.canonicalStateJson)["settings"]["toneCurveConfig"].contains("algorithm"));
        }
    }

    // 3. 预设保存与读取
    const fs::path presetDir = tmp.path / "presets";
    Json presetReq = {
        {"data_dir", presetDir.u8string()},
        {"name", "HP Curve Preset"},
        {"values", {
            {"light.curve", {
                {"mode", "custom"},
                {"points", {{0.0, 0.0}, {0.35, 0.75}, {0.65, 0.25}, {1.0, 1.0}}},
                {"algorithm", "hue_preserving"},
                {"refine_saturation", 55.0},
            }},
        }},
    };
    const auto presetRes = gui_store::savePresetFromRequestJson(presetReq.dump(), macOpts);
    REQUIRE(presetRes.ok);

    Json badPresetConflict = presetReq;
    badPresetConflict["name"] = "Conflict";
    badPresetConflict["values"]["light.curve.parametric"] = {
        {"highlights", 10.0}, {"lights", 0.0}, {"darks", 0.0}, {"shadows", 0.0},
        {"split_shadow", 0.25}, {"split_midtone", 0.5}, {"split_highlight", 0.75},
    };
    REQUIRE(!gui_store::savePresetFromRequestJson(badPresetConflict.dump(), macOpts).ok);

    // 4. 旧版 edits.json 迁移：未写 algorithm 的记录仍为 per_channel，带新算法的记录完整保留
    const fs::path migDir = tmp.path / "legacy-mig";
    REQUIRE(fs::create_directories(migDir / "Edits"));
    const std::string pLegacy = "/Volumes/WorkDisk/Roll02/LEGACY.ARW";
    const std::string pNew = "/Volumes/WorkDisk/Roll02/NEWCURVE.ARW";
    Json legacyEditsFile = {
        {"version", 1},
        {"records", {
            {pLegacy, {
                {"identity", {{"path", pLegacy}, {"size", 2048}, {"modified", 700000000.0}, {"fileNumber", 10}}},
                {"state", {
                    {"filmID", ""},
                    {"updatedAt", 1735689600000LL},
                    {"settings", {
                        {"processingVersion", 5},
                        {"toneCurve", 0.0},
                        {"toneCurveConfig", {
                            {"mode", "custom"},
                            {"points", {{0.0, 0.0}, {0.5, 0.6}, {1.0, 1.0}}},
                        }},
                    }},
                }},
            }},
            {pNew, {
                {"identity", {{"path", pNew}, {"size", 2048}, {"modified", 700000001.0}, {"fileNumber", 11}}},
                {"state", {
                    {"filmID", ""},
                    {"updatedAt", 1735689601000LL},
                    {"settings", {
                        {"processingVersion", 5},
                        {"toneCurve", 0.0},
                        {"toneCurveConfig", {
                            {"mode", "custom"},
                            {"points", {{0.0, 0.0}, {0.35, 0.8}, {0.65, 0.2}, {1.0, 1.0}}},
                            {"algorithm", "hue_preserving"},
                            {"refine_saturation", 45.0},
                        }},
                    }},
                }},
            }},
        }},
    };
    {
        std::ofstream out(migDir / "Edits" / "edits.json", std::ios::binary);
        out << legacyEditsFile.dump();
    }
    auto migStore = store::EditStoreSqlite::open(migDir, store::StorePlatform::MacOS);
    const auto migSum = migStore->migrateLegacy();
    REQUIRE(migSum.editsMigrated);
    REQUIRE(migSum.migratedEditCount == 2);
    store::EditRecordEntry eLegacy, eNew;
    REQUIRE(migStore->getEdit(pLegacy, false, eLegacy));
    REQUIRE(migStore->getEdit(pNew, false, eNew));
    const Json jLegacy = Json::parse(eLegacy.canonicalStateJson);
    const Json jNew = Json::parse(eNew.canonicalStateJson);
    REQUIRE(!jLegacy["settings"]["toneCurveConfig"].contains("algorithm"));
    REQUIRE(jNew["settings"]["toneCurveConfig"]["algorithm"] == "hue_preserving");
    REQUIRE(std::abs(jNew["settings"]["toneCurveConfig"]["refine_saturation"].get<double>() - 45.0) < 1e-6);
}

void testAdjustmentTransferRules() {
    // 1. recipeToTransferPayload 与 captureTransferJson（只复制参数曲线也保留 algorithm）
    Json hpDoc = makeBaseRecipeJson(30);
    hpDoc["edits"]["tone"] = {
        {"curve", {
            {"mode", "legacy"},
            {"points", Json::array()},
            {"algorithm", "hue_preserving"},
            {"parametric", {
                {"highlights", -35.0}, {"lights", 15.0}, {"darks", -10.0}, {"shadows", 0.0},
                {"split_shadow", 0.25}, {"split_midtone", 0.5}, {"split_highlight", 0.75},
            }},
        }},
    };
    EditRecipe hpRecipe;
    std::string err;
    REQUIRE(parseEditRecipe(hpDoc.dump(), hpRecipe, err));
    const Json fullPayload = recipeToTransferPayload(hpRecipe);
    REQUIRE(fullPayload["values"]["light.curve"]["algorithm"] == "hue_preserving");
    REQUIRE(fullPayload["values"]["light.curve.parametric"]["algorithm"] == "hue_preserving");

    const Json modCaptured = transfer::captureTransferJson({
        {"is_raw", true},
        {"scope", "modified"},
        {"values", fullPayload["values"]},
    });
    REQUIRE(!modCaptured["values"].contains("light.curve"));
    REQUIRE(modCaptured["values"].contains("light.curve.parametric"));
    REQUIRE(modCaptured["values"]["light.curve.parametric"]["algorithm"] == "hue_preserving");

    // 2. 粘贴到完全未画曲线的新照片：直接采用来源算法，不弹替换提示
    const Json toUntouched = transfer::prepareTransferJson(modCaptured, {
        {"kind", "sdr_raw"},
        {"platform", "macos"},
    });
    REQUIRE(toUntouched["status"] == "applied");
    REQUIRE(toUntouched["notices"].empty());
    REQUIRE(toUntouched["state"]["light.curve.parametric"]["algorithm"] == "hue_preserving");
    REQUIRE(toUntouched["state"]["light.curve"]["algorithm"] == "hue_preserving");

    // 3. 两边都是 hue_preserving：合并（保留目标原有的 hue_preserving 点曲线）
    const Json hpTargetCurve = {
        {"mode", "custom"},
        {"points", {{0.0, 0.0}, {0.35, 0.75}, {0.65, 0.25}, {1.0, 1.0}}},
        {"algorithm", "hue_preserving"},
        {"refine_saturation", 50.0},
    };
    const Json sameAlgoMerged = transfer::prepareTransferJson(modCaptured, {
        {"kind", "sdr_raw"},
        {"platform", "macos"},
        {"values", {{"light.curve", hpTargetCurve}}},
    });
    REQUIRE(sameAlgoMerged["notices"].empty());
    REQUIRE(sameAlgoMerged["state"]["light.curve"]["mode"] == "custom");
    REQUIRE(sameAlgoMerged["state"]["light.curve"]["refine_saturation"].get<double>() == 50.0);
    REQUIRE(sameAlgoMerged["state"]["light.curve.parametric"]["highlights"].get<double>() == -35.0);

    // 4. 目标是旧算法（带点曲线 + apply_to_luminosity），来源只带新算法的参数曲线：整块替换并发出提示
    const Json pcToHpReplaced = transfer::prepareTransferJson(modCaptured, {
        {"kind", "sdr_raw"},
        {"platform", "macos"},
        {"values", {
            {"light.curve", {{"mode", "custom"}, {"points", {{0.0, 0.0}, {0.5, 0.65}, {1.0, 1.0}}}}},
            {"light.curve.apply_to_luminosity", true},
        }},
    });
    REQUIRE(pcToHpReplaced["status"] == "applied");
    REQUIRE(pcToHpReplaced["notices"].size() == 1);
    REQUIRE(pcToHpReplaced["notices"][0] == "replaced_target_curve_algorithm");
    REQUIRE(pcToHpReplaced["state"]["light.curve"]["mode"] == "legacy");
    REQUIRE(pcToHpReplaced["state"]["light.curve.apply_to_luminosity"] == false);
    REQUIRE(pcToHpReplaced["state"]["light.curve.parametric"]["highlights"].get<double>() == -35.0);
    REQUIRE(pcToHpReplaced["values"].contains("light.curve"));
    REQUIRE(pcToHpReplaced["values"].contains("light.s_curve"));
    REQUIRE(pcToHpReplaced["values"].contains("light.curve.apply_to_luminosity"));
    REQUIRE(pcToHpReplaced["values"].contains("light.curve.parametric"));

    // 5. 目标是新算法（下降点曲线），来源只带旧算法的参数曲线：同样整块替换并发出提示
    const Json pcParamPayload = transfer::captureTransferJson({
        {"is_raw", true},
        {"scope", "custom"},
        {"fields", Json::array({"light.curve.parametric"})},
        {"values", {{"light.curve.parametric", {
            {"highlights", 25.0}, {"lights", 0.0}, {"darks", 0.0}, {"shadows", 0.0},
            {"split_shadow", 0.25}, {"split_midtone", 0.5}, {"split_highlight", 0.75},
        }}}},
    });
    const Json hpToPcReplaced = transfer::prepareTransferJson(pcParamPayload, {
        {"kind", "sdr_raw"},
        {"platform", "macos"},
        {"values", {{"light.curve", hpTargetCurve}}},
    });
    REQUIRE(hpToPcReplaced["notices"].size() == 1);
    REQUIRE(hpToPcReplaced["notices"][0] == "replaced_target_curve_algorithm");
    REQUIRE(hpToPcReplaced["state"]["light.curve"]["mode"] == "legacy");
    REQUIRE(!hpToPcReplaced["state"]["light.curve"].contains("algorithm"));
    REQUIRE(!hpToPcReplaced["state"]["light.curve"].contains("refine_saturation"));
    REQUIRE(!hpToPcReplaced["state"]["light.curve.parametric"].contains("algorithm"));
    REQUIRE(hpToPcReplaced["state"]["light.curve.parametric"]["highlights"].get<double>() == 25.0);

    // 6. Refinement 缩放与反解保留下降点、algorithm 与 refine_saturation
    const Json scaled = transfer::Refinement::scaleCurve(hpTargetCurve, 0.6);
    REQUIRE(scaled["algorithm"] == "hue_preserving");
    REQUIRE(scaled["refine_saturation"].get<double>() == 50.0);
    REQUIRE(scaled["points"][2][1].get<double>() < scaled["points"][1][1].get<double>());
    const Json inverted = transfer::Refinement::invertCurve(scaled, 0.6, Json{{"mode", "legacy"}, {"points", Json::array()}});
    REQUIRE(transfer::Refinement::equivalent("light.curve", inverted, hpTargetCurve));

    // 7. N2: 来源曲线字段全为默认值时不冲掉目标新曲线；整块显式回默认则剥离新字段；反向新换旧仍替换并提示
    const Json hpTargetWithParam = {
        {"kind", "sdr_raw"},
        {"platform", "macos"},
        {"values", {
            {"light.curve", hpTargetCurve},
            {"light.curve.parametric", fullPayload["values"]["light.curve.parametric"]},
        }},
    };
    const Json neutralParam = {
        {"highlights", 0.0}, {"lights", 0.0}, {"darks", 0.0}, {"shadows", 0.0},
        {"split_shadow", 0.25}, {"split_midtone", 0.5}, {"split_highlight", 0.75},
    };
    auto makeLegacyPayload = [](const Json& vals) -> Json {
        return {
            {"payload_version", 1},
            {"scope_version", 1},
            {"source", {{"identifier", "legacy.dng"}, {"is_raw", true}, {"processing_version", 3}}},
            {"values", vals},
        };
    };
    // (a) 老预设只有 light.s_curve: 0，目标是新曲线 -> 曲线一个字节都不变，无提示
    const Json sCurveZeroRes = transfer::prepareTransferJson(makeLegacyPayload({{"light.s_curve", 0.0}}), hpTargetWithParam);
    REQUIRE(sCurveZeroRes["status"] == "unchanged");
    REQUIRE(sCurveZeroRes["notices"].empty());
    REQUIRE(sCurveZeroRes["state"]["light.curve"].dump() == hpTargetCurve.dump());
    REQUIRE(sCurveZeroRes["state"]["light.curve.parametric"].dump() == fullPayload["values"]["light.curve.parametric"].dump());
    // (b) 来源只带一部分默认值（只有参数曲线全 0）-> 只重置参数曲线，保留目标的新点曲线与优化饱和度，无提示
    const Json partialDefaultRes = transfer::prepareTransferJson(
        makeLegacyPayload({{"light.curve.parametric", neutralParam}}), hpTargetWithParam);
    REQUIRE(partialDefaultRes["status"] == "applied");
    REQUIRE(partialDefaultRes["notices"].empty());
    REQUIRE(partialDefaultRes["state"]["light.curve"].dump() == hpTargetCurve.dump());
    REQUIRE(partialDefaultRes["state"]["light.curve.parametric"]["highlights"].get<double>() == 0.0);
    REQUIRE(partialDefaultRes["state"]["light.curve.parametric"]["algorithm"] == "hue_preserving");
    // (c) 来源明确带整块曲线回到默认（白、红绿蓝、参数曲线、只改明度全在且全默认）-> 整块变默认并去掉新字段，无提示
    const Json fullDefaultCurve = {
        {"mode", "legacy"},
        {"points", Json::array()},
        {"channels", {
            {"red", {{"mode", "legacy"}, {"points", Json::array()}}},
            {"green", {{"mode", "legacy"}, {"points", Json::array()}}},
            {"blue", {{"mode", "legacy"}, {"points", Json::array()}}},
        }},
    };
    const Json fullResetRes = transfer::prepareTransferJson(makeLegacyPayload({
        {"light.curve", fullDefaultCurve},
        {"light.curve.parametric", neutralParam},
        {"light.curve.apply_to_luminosity", false},
    }), hpTargetWithParam);
    REQUIRE(fullResetRes["status"] == "applied");
    REQUIRE(fullResetRes["notices"].empty());
    REQUIRE(!fullResetRes["state"]["light.curve"].contains("algorithm"));
    REQUIRE(!fullResetRes["state"]["light.curve"].contains("refine_saturation"));
    REQUIRE(!fullResetRes["state"]["light.curve.parametric"].contains("algorithm"));
    // (d) 反向：来源是新算法，目标是老曲线（如旧 s_curve != 0）-> 照旧整块替换并发出提示
    const Json hpOntoLegacySCurve = transfer::prepareTransferJson(
        makeLegacyPayload({{"light.curve", hpTargetCurve}}),
        {{"kind", "sdr_raw"}, {"platform", "macos"}, {"values", {{"light.s_curve", 0.35}}}});
    REQUIRE(hpOntoLegacySCurve["notices"] == Json::array({"replaced_target_curve_algorithm"}));
    REQUIRE(hpOntoLegacySCurve["state"]["light.s_curve"].get<double>() == 0.0);
    REQUIRE(hpOntoLegacySCurve["state"]["light.curve"].dump() == hpTargetCurve.dump());

    // (e) R1 迁移/捕获入口核查：整块曲线默认时（即使残留非 100 的 refine_saturation），捕获输出不得带出 algorithm 或 refine_saturation
    const Json defaultCurveResidualRefine = {
        {"light.exposure", 0.4},
        {"light.curve", {
            {"mode", "legacy"},
            {"points", Json::array()},
            {"algorithm", "hue_preserving"},
            {"refine_saturation", 45.0},
        }},
    };
    const Json modNoCurve = transfer::captureTransferJson({
        {"is_raw", true},
        {"scope", "modified"},
        {"values", defaultCurveResidualRefine},
    });
    REQUIRE(!modNoCurve["values"].contains("light.curve"));

    const Json customDefaultCurve = transfer::captureTransferJson({
        {"is_raw", true},
        {"scope", "custom"},
        {"fields", Json::array({"light.curve"})},
        {"values", defaultCurveResidualRefine},
    });
    REQUIRE(!customDefaultCurve["values"]["light.curve"].contains("algorithm"));
    REQUIRE(!customDefaultCurve["values"]["light.curve"].contains("refine_saturation"));
}

}  // namespace

int main() {
    const char* stage = "init";
    try {
        stage = "testRecipeJsonAndValidation";
        testRecipeJsonAndValidation();
        stage = "testBinaryTlvRoundtrip";
        testBinaryTlvRoundtrip();
        stage = "testStoreSwitchRulesAndSnapshots";
        testStoreSwitchRulesAndSnapshots();
        stage = "testAdjustmentTransferRules";
        testAdjustmentTransferRules();
    } catch (const std::exception& e) {
        std::cerr << "EXCEPTION in " << stage << ": " << e.what() << "\n";
        return 1;
    }
    std::cout << "tone_curve_storage_transfer_tests: PASS\n";
    return 0;
}
