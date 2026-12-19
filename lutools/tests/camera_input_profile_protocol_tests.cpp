#include "test_harness.h"

#include "domain/recipe/edit_recipe_params.h"
#include "domain/recipe/params_binary_tlv.h"
#include "base/sha256.h"
#include "sony2fuji/camera_input_profile.h"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace sony2fuji;
using rawlab::test::checkPass;

namespace {

// Minimal little-endian DCP builder (TIFF magic 0x4352) for protocol & Pipeline tests.
struct TiffEntry {
    uint16_t tag;
    uint16_t type;
    uint32_t count;
    std::vector<uint8_t> data;
};

void appendU16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void appendU32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void appendI32(std::vector<uint8_t>& out, int32_t v) {
    appendU32(out, static_cast<uint32_t>(v));
}

void appendF32(std::vector<uint8_t>& out, float v) {
    uint32_t u = 0;
    std::memcpy(&u, &v, sizeof(u));
    appendU32(out, u);
}

std::vector<uint8_t> srationalMat(const std::array<double, 9>& m) {
    std::vector<uint8_t> b;
    for (double v : m) {
        appendI32(b, static_cast<int32_t>(std::llround(v * 1000000.0)));
        appendI32(b, 1000000);
    }
    return b;
}

std::vector<uint8_t> buildSyntheticDcp(const std::string& cameraModel,
                                       const std::string& profileName,
                                       double hueShiftDeg = 12.0,
                                       bool includeTone = true) {
    std::vector<TiffEntry> entries;
    auto addAscii = [&](uint16_t tag, const std::string& s) {
        std::vector<uint8_t> b(s.begin(), s.end());
        b.push_back(0);
        entries.push_back({tag, 2, static_cast<uint32_t>(b.size()), std::move(b)});
    };
    auto addShort = [&](uint16_t tag, uint16_t v) {
        std::vector<uint8_t> b;
        appendU16(b, v);
        entries.push_back({tag, 3, 1, std::move(b)});
    };
    addAscii(50708, cameraModel);
    addAscii(50936, profileName);
    addShort(50778, 17); // StdA
    addShort(50779, 21); // D65
    entries.push_back({50721, 10, 9, srationalMat({0.82, -0.18, -0.05, -0.42, 1.24, 0.21, -0.06, 0.14, 0.62})});
    entries.push_back({50722, 10, 9, srationalMat({0.67, -0.16, -0.04, -0.45, 1.28, 0.20, -0.08, 0.15, 0.72})});
    entries.push_back({50964, 10, 9, srationalMat({0.64, 0.22, 0.10422, 0.27, 0.67, 0.06, 0.02, 0.08, 0.72521})});
    entries.push_back({50965, 10, 9, srationalMat({0.62, 0.23, 0.11422, 0.26, 0.68, 0.06, 0.01, 0.09, 0.72521})});

    // Small 2x2x1 HueSatMap (2 hues, 2 sats, 1 val -> 4 entries * 3 floats)
    std::vector<uint8_t> hsmDims;
    appendU32(hsmDims, 2);
    appendU32(hsmDims, 2);
    appendU32(hsmDims, 1);
    entries.push_back({50937, 4, 3, hsmDims});
    std::vector<uint8_t> hsmData;
    for (int s = 0; s < 2; ++s) {
        for (int h = 0; h < 2; ++h) {
            appendF32(hsmData, s == 0 ? 0.0f : static_cast<float>(hueShiftDeg));
            appendF32(hsmData, s == 0 ? 1.0f : 1.08f);
            appendF32(hsmData, 1.0f);
        }
    }
    entries.push_back({50938, 11, 12, hsmData});
    entries.push_back({50939, 11, 12, hsmData});

    // Small 2x2x1 LookTable
    entries.push_back({50981, 4, 3, hsmDims});
    std::vector<uint8_t> lookData;
    for (int s = 0; s < 2; ++s) {
        for (int h = 0; h < 2; ++h) {
            appendF32(lookData, 0.0f);
            appendF32(lookData, s == 0 ? 1.0f : 1.05f);
            appendF32(lookData, 1.0f);
        }
    }
    entries.push_back({50982, 11, 12, lookData});

    if (includeTone) {
        std::vector<uint8_t> tone;
        const float pts[6] = {0.0f, 0.0f, 0.5f, 0.55f, 1.0f, 1.0f};
        for (float v : pts) appendF32(tone, v);
        entries.push_back({50940, 11, 6, std::move(tone)});
    }

    std::sort(entries.begin(), entries.end(), [](const TiffEntry& a, const TiffEntry& b) { return a.tag < b.tag; });
    std::vector<uint8_t> out = {'I', 'I'};
    appendU16(out, 0x4352);
    appendU32(out, 8);
    appendU16(out, static_cast<uint16_t>(entries.size()));
    uint32_t dataOffset = static_cast<uint32_t>(8 + 2 + entries.size() * 12 + 4);
    std::vector<uint8_t> extra;
    for (const auto& e : entries) {
        appendU16(out, e.tag);
        appendU16(out, e.type);
        appendU32(out, e.count);
        if (e.data.size() <= 4) {
            for (size_t i = 0; i < 4; ++i) out.push_back(i < e.data.size() ? e.data[i] : 0);
        } else {
            appendU32(out, dataOffset + static_cast<uint32_t>(extra.size()));
            extra.insert(extra.end(), e.data.begin(), e.data.end());
            if (extra.size() % 2 != 0) extra.push_back(0);
        }
    }
    appendU32(out, 0); // next IFD = 0
    out.insert(out.end(), extra.begin(), extra.end());
    return out;
}

void writeFile(const std::filesystem::path& p, const std::vector<uint8_t>& bytes) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

void testSchemaV25JsonRoundTripAndValidation() {
    const std::string sha = std::string(64, 'a');
    EditRecipe r{};
    r.schemaVersion = 25;
    r.processingVersion = SONY2FUJI_PROCESSING_FRONTEND_V4;
    r.inputPath = "photo.dng";
    r.outputPath = "out.jpg";
    r.exposureMode = SONY2FUJI_EXPOSURE_PREVIEW;
    r.inputProfile.source = EditInputProfileSource::DcpFile;
    r.inputProfile.path = "profiles/cam.dcp";
    r.inputProfile.sha256 = sha;
    r.inputProfile.profileName = "Custom Standard";
    r.inputProfile.uniqueCameraModel = "RawLab synthetic Bayer";
    r.inputProfile.hueSatMap = true;
    r.inputProfile.lookTable = false;
    r.inputProfile.toneCurve = true;

    const std::string json = serializeEditRecipe(r);
    const auto parsedJson = nlohmann::json::parse(json);
    checkPass(parsedJson.at("schema_version") == 25, "v25 dcp_file serializes with schema_version 25");
    checkPass(parsedJson.at("edits").contains("input_profile"), "v25 emits edits.input_profile when active");

    EditRecipe roundTrip{};
    std::string err;
    checkPass(parseEditRecipe(json, roundTrip, err), "v25 dcp_file parses cleanly: " + err);
    checkPass(roundTrip.inputProfile == r.inputProfile, "v25 dcp_file round-trips all fields");

    // DNG embedded round-trip
    EditRecipe dngR = r;
    dngR.inputProfile = {};
    dngR.inputProfile.source = EditInputProfileSource::DngEmbedded;
    dngR.inputProfile.dngProfileIndex = 1;
    dngR.inputProfile.sha256 = sha;
    dngR.inputProfile.hueSatMap = false;
    dngR.inputProfile.lookTable = true;
    dngR.inputProfile.toneCurve = false;
    const std::string dngJson = serializeEditRecipe(dngR);
    EditRecipe dngRound{};
    checkPass(parseEditRecipe(dngJson, dngRound, err), "v25 dng_embedded parses cleanly: " + err);
    checkPass(dngRound.inputProfile == dngR.inputProfile, "v25 dng_embedded round-trips all fields");

    // Default elision: inactive input_profile downgrades schema_version and omits edits.input_profile
    EditRecipe inactive = r;
    inactive.inputProfile = {};
    const std::string inactiveJson = serializeEditRecipe(inactive);
    const auto inactiveDoc = nlohmann::json::parse(inactiveJson);
    checkPass(inactiveDoc.at("schema_version") == 17, "inactive v25 downgrades to schema_version 17");
    checkPass(!inactiveDoc.at("edits").contains("input_profile"), "inactive recipe omits edits.input_profile");

    // Rejections
    auto expectReject = [&](const nlohmann::json& doc, const char* label) {
        EditRecipe bad{};
        std::string badErr;
        checkPass(!parseEditRecipe(doc.dump(), bad, badErr), std::string("rejects ") + label);
    };
    {
        auto doc = parsedJson;
        doc["processing"]["version"] = 3;
        expectReject(doc, "input_profile with processing version 3");
    }
    {
        auto doc = parsedJson;
        doc["input"]["type"] = "raster";
        expectReject(doc, "input_profile with raster input");
    }
    {
        auto doc = parsedJson;
        doc["x3f_mode"] = "normal-v1";
        expectReject(doc, "input_profile with normal-v1 x3f_mode");
    }
    {
        auto doc = parsedJson;
        doc["schema_version"] = 24;
        expectReject(doc, "input_profile in schema_version 24");
    }
    {
        auto doc = parsedJson;
        doc["edits"]["input_profile"]["sha256"] = "NOT_A_SHA";
        expectReject(doc, "input_profile with invalid sha256");
    }
    {
        auto doc = parsedJson;
        doc["edits"]["input_profile"]["dng_profile_index"] = 0;
        expectReject(doc, "dcp_file with dng_profile_index");
    }
    {
        auto doc = nlohmann::json::parse(dngJson);
        doc["edits"]["input_profile"]["path"] = "x.dcp";
        expectReject(doc, "dng_embedded with path");
    }
}

void testRfb1BinaryTlvRoundTrip() {
    CanonicalEditState s{};
    s.isHdr = false;
    s.schemaVersion = 25;
    s.processingVersion = ProcessingVersion::FrontEndV4;
    s.inputPath = "photo.dng";
    s.inputProfile.source = CanonicalInputProfileSource::DcpFile;
    s.inputProfile.path = "/tmp/test.dcp";
    s.inputProfile.sha256 = std::string(64, 'b');
    s.inputProfile.profileName = "Test Profile";
    s.inputProfile.uniqueCameraModel = "RawLab synthetic Bayer";
    s.inputProfile.hueSatMap = true;
    s.inputProfile.lookTable = false;
    s.inputProfile.toneCurve = true;

    const std::vector<uint8_t> frame = tlv::encodeFullSnapshot(s);
    checkPass(!frame.empty(), "RFB1 encodes v25 full snapshot");
    CanonicalEditState emptyCommitted{};
    CanonicalEditState decoded{};
    tlv::FrameOp outOp = tlv::FrameOp::FullSnapshot;
    std::string err;
    checkPass(tlv::decodeEditStateBinaryFrame(frame.data(), frame.size(), false, emptyCommitted, decoded, outOp, &err),
              "RFB1 decodes v25 full snapshot: " + err);
    checkPass(decoded.inputProfile == s.inputProfile, "RFB1 round-trips dcp_file inputProfile");

    // Incremental patch: toggle toneCurve off and lookTable on
    tlv::FrameBuilder patch(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
    patch.addU32(tlv::Tag::InputProfileFlags, 0x03u); // hsm=1, look=1, tone=0
    const auto patchBytes = patch.build();
    CanonicalEditState patched{};
    checkPass(tlv::decodeEditStateBinaryFrame(patchBytes.data(), patchBytes.size(), true, decoded, patched, outOp, &err),
              "RFB1 decodes incremental inputProfile flags patch: " + err);
    checkPass(patched.inputProfile.hueSatMap && patched.inputProfile.lookTable && !patched.inputProfile.toneCurve,
              "RFB1 incremental patch updates flags cleanly");

    // Clear via InputProfileSource = 0
    tlv::FrameBuilder clearPatch(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
    clearPatch.addU32(tlv::Tag::InputProfileSource, 0u);
    const auto clearBytes = clearPatch.build();
    CanonicalEditState cleared{};
    checkPass(tlv::decodeEditStateBinaryFrame(clearBytes.data(), clearBytes.size(), true, patched, cleared, outOp, &err),
              "RFB1 decodes InputProfileSource=0 clear patch: " + err);
    checkPass(!cleared.inputProfile.active() && cleared.inputProfile.path.empty() && cleared.inputProfile.sha256.empty(),
              "RFB1 InputProfileSource=0 clears all subfields");

    // HDR frame must reject SDR-only input_profile tags
    tlv::FrameBuilder hdrBad(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
    hdrBad.addU32(tlv::Tag::InputProfileSource, 1u);
    const auto hdrBadBytes = hdrBad.build();
    CanonicalEditState hdrState{};
    hdrState.isHdr = true;
    hdrState.schemaVersion = 16;
    CanonicalEditState hdrOut{};
    checkPass(!tlv::decodeEditStateBinaryFrame(hdrBadBytes.data(), hdrBadBytes.size(), true, hdrState, hdrOut, outOp, &err),
              "RFB1 rejects input_profile tags on HDR frame");
}

void testReadOnlyCAbiAndPipelineEndToEnd() {
    const std::filesystem::path fixtureDir = TEST_FIXTURE_DIR;
    const std::filesystem::path bayerDng = fixtureDir / "bayer-demosaic.dng";
    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "rawlab_wp4_phase2_tests";
    std::filesystem::create_directories(tmpDir);

    const auto dcpBytesA = buildSyntheticDcp("RawLab synthetic Bayer", "Synth A", 14.0, true);
    const auto dcpBytesB = buildSyntheticDcp("RawLab synthetic Bayer", "Synth B", -10.0, true);
    const auto dcpMismatch = buildSyntheticDcp("Some Other Camera", "Mismatch", 5.0, false);
    const std::filesystem::path dcpPathA = tmpDir / "synth_a.dcp";
    const std::filesystem::path dcpPathB = tmpDir / "synth_b.dcp";
    const std::filesystem::path dcpPathMismatch = tmpDir / "mismatch.dcp";
    const std::filesystem::path dcpPathBad = tmpDir / "malformed.dcp";
    writeFile(dcpPathA, dcpBytesA);
    writeFile(dcpPathB, dcpBytesB);
    writeFile(dcpPathMismatch, dcpMismatch);
    writeFile(dcpPathBad, {'N', 'O', 'P', 'E', 0, 1, 2, 3});

    const std::string shaA = hash::sha256Bytes(dcpBytesA.data(), dcpBytesA.size());
    const std::string shaB = hash::sha256Bytes(dcpBytesB.data(), dcpBytesB.size());

    // 1. Read-only C ABI: sony2fuji_probe_camera_input_profile
    {
        sony2fuji_camera_input_profile_info info{};
        info.version = SONY2FUJI_CAMERA_INPUT_PROFILE_INFO_VERSION;
        info.struct_size = sizeof(info);
        const auto st = sony2fuji_probe_camera_input_profile(
            dcpPathA.u8string().c_str(), bayerDng.u8string().c_str(), &info);
        checkPass(st == SONY2FUJI_STATUS_OK, "C ABI probe succeeds on valid DCP + matching Bayer DNG");
        checkPass(info.error_code == SONY2FUJI_INPUT_PROFILE_OK, "probe error_code == OK");
        checkPass(info.calibration_count == 2 && info.illuminant_1 == 17 && info.illuminant_2 == 21,
                  "probe reports dual illuminants (17, 21)");
        checkPass((info.flags & SONY2FUJI_INPUT_PROFILE_FLAG_FORWARD_MATRIX) != 0 &&
                  (info.flags & SONY2FUJI_INPUT_PROFILE_FLAG_HUE_SAT_MAP) != 0 &&
                  (info.flags & SONY2FUJI_INPUT_PROFILE_FLAG_LOOK_TABLE) != 0 &&
                  (info.flags & SONY2FUJI_INPUT_PROFILE_FLAG_TONE_CURVE) != 0,
                  "probe reports all 4 capability flags");
        checkPass(info.matches_raw == 1 && info.raw_error_code == SONY2FUJI_INPUT_PROFILE_OK,
                  "probe reports RAW match == 1");
        checkPass(std::string(info.sha256_hex) == shaA, "probe sha256 matches file bytes");
        checkPass(std::string(info.profile_name) == "Synth A", "probe profile_name matches");
    }
    {
        sony2fuji_camera_input_profile_info info{};
        info.version = SONY2FUJI_CAMERA_INPUT_PROFILE_INFO_VERSION;
        info.struct_size = sizeof(info);
        const auto st = sony2fuji_probe_camera_input_profile(
            dcpPathMismatch.u8string().c_str(), bayerDng.u8string().c_str(), &info);
        checkPass(st == SONY2FUJI_STATUS_OK && info.matches_raw == 0 &&
                  info.raw_error_code == SONY2FUJI_INPUT_PROFILE_CAMERA_MODEL_MISMATCH,
                  "probe detects camera model mismatch with typed reason");
    }
    {
        sony2fuji_camera_input_profile_info info{};
        info.version = SONY2FUJI_CAMERA_INPUT_PROFILE_INFO_VERSION;
        info.struct_size = sizeof(info);
        const auto st = sony2fuji_probe_camera_input_profile(dcpPathBad.u8string().c_str(), nullptr, &info);
        checkPass(st == SONY2FUJI_STATUS_UNSUPPORTED && info.error_code == SONY2FUJI_INPUT_PROFILE_MALFORMED,
                  "probe rejects malformed DCP with typed Malformed error_code");
    }

    // 2. Read-only C ABI: sony2fuji_list_dng_embedded_profiles
    {
        sony2fuji_blob blob{};
        const auto st = sony2fuji_list_dng_embedded_profiles(bayerDng.u8string().c_str(), &blob);
        checkPass(st == SONY2FUJI_STATUS_OK && blob.data != nullptr, "list_dng_embedded_profiles succeeds on Bayer DNG");
        const auto arr = nlohmann::json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes));
        checkPass(arr.is_array(), "list_dng_embedded_profiles returns JSON array");
        sony2fuji_release_blob(&blob);
        checkPass(blob.data == nullptr && blob.size_bytes == 0, "sony2fuji_release_blob clears blob");
    }
    {
        sony2fuji_blob blob{};
        const auto st = sony2fuji_list_dng_embedded_profiles(dcpPathA.u8string().c_str(), &blob);
        checkPass(st == SONY2FUJI_STATUS_OK && blob.data != nullptr, "list_dng_embedded_profiles returns empty array on non-DNG");
        const auto arr = nlohmann::json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes));
        checkPass(arr.is_array() && arr.empty(), "non-DNG returns []");
        sony2fuji_release_blob(&blob);
    }

    // 3. Pipeline end-to-end via sony2fuji_apply_params: cache invalidation & SHA-256 tamper protection
    sony2fuji_session* session = nullptr;
    checkPass(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK && session != nullptr, "creates session");
    sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
    sony2fuji_session_set_gpu_config(session, &gpu);

    auto renderWith = [&](const std::string& dcpPath, const std::string& sha,
                          bool hsm, bool look, bool tone,
                          sony2fuji_wb_mode wbMode, float tempK,
                          std::vector<uint8_t>& outRgba) -> sony2fuji_status {
        nlohmann::json params = {
            {"schema_version", 25},
            {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
            {"input", {{"path", bayerDng.u8string()}, {"type", "raw"}}},
            {"edits", {
                {"exposure", {{"mode", "scene"}, {"ev", 0.0}, {"brightness", 1.0}}},
                {"white_balance", wbMode == SONY2FUJI_WB_TEMPERATURE
                    ? nlohmann::json{{"mode", "temperature"}, {"temperature_kelvin", tempK}, {"tint", 0.0}}
                    : nlohmann::json{{"mode", "camera"}}},
                {"input_profile", dcpPath.empty() ? nlohmann::json(nullptr) : nlohmann::json{
                    {"source", "dcp_file"},
                    {"path", dcpPath},
                    {"sha256", sha},
                    {"hue_sat_map", hsm},
                    {"look_table", look},
                    {"tone_curve", tone},
                }}
            }}
        };
        const auto applySt = sony2fuji_apply_params_json(session, params.dump().c_str());
        if (applySt != SONY2FUJI_STATUS_OK) return applySt;

        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW;
        const std::string inPathStr = bayerDng.u8string();
        req.input_path = inPathStr.c_str();
        req.output_target = SONY2FUJI_TARGET_BUFFER;
        req.output_format = SONY2FUJI_OUTPUT_RGBA8;
        req.jpeg_quality = 95;
        req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.intent = SONY2FUJI_INTENT_FINAL;
        req.lut_strength = 1.0f;
        req.brightness = req.contrast = req.saturation = 1.0f;
        req.wb_mode = wbMode;
        req.temperature = tempK;
        req.tint = 0.0f;
        req.wb_mul[0] = req.wb_mul[1] = req.wb_mul[2] = req.wb_mul[3] = 1.0f;

        sony2fuji_buffer buf{};
        const auto st = sony2fuji_process(session, &req, &buf);
        if (st != SONY2FUJI_STATUS_OK) {
            std::cerr << "renderWith sony2fuji_process failed: status=" << static_cast<int>(st) << "\n";
        }
        if (st == SONY2FUJI_STATUS_OK && buf.data) {
            outRgba.assign(static_cast<const uint8_t*>(buf.data),
                           static_cast<const uint8_t*>(buf.data) + buf.height * buf.stride_bytes);
        }
        sony2fuji_release_buffer(&buf);
        return st;
    };

    uint64_t dc0 = 0, dc1 = 0, dc2 = 0, dc3 = 0, dc4 = 0, dc5 = 0, dc6 = 0;
    std::vector<uint8_t> pxA, pxA2, pxABinary, pxNoLook, pxTone, pxWb, pxB;
    checkPass(renderWith(dcpPathA.u8string(), shaA, true, true, false, SONY2FUJI_WB_CAMERA, 6500.0f, pxA) == SONY2FUJI_STATUS_OK,
              "Pipeline renders with DCP A");
    dc0 = sony2fuji_session_get_raw_decode_count(session);
    // Identical settings -> cache hit (no extra RAW decode)
    checkPass(renderWith(dcpPathA.u8string(), shaA, true, true, false, SONY2FUJI_WB_CAMERA, 6500.0f, pxA2) == SONY2FUJI_STATUS_OK,
              "Pipeline re-renders identical DCP A from cache");
    dc1 = sony2fuji_session_get_raw_decode_count(session);
    checkPass(dc1 == dc0 && pxA == pxA2, "identical DCP A hits RAW cache (decode count unchanged)");

    // Apply identical DCP A via RFB1 binary channel -> must match JSON render and hit RAW cache
    {
        CanonicalEditState binState{};
        binState.isHdr = false;
        binState.schemaVersion = 25;
        binState.processingVersion = ProcessingVersion::FrontEndV4;
        binState.exposureMode = RawExposureMode::Scene;
        binState.inputPath = bayerDng.u8string();
        binState.inputProfile.source = CanonicalInputProfileSource::DcpFile;
        binState.inputProfile.path = dcpPathA.u8string();
        binState.inputProfile.sha256 = shaA;
        binState.inputProfile.hueSatMap = true;
        binState.inputProfile.lookTable = true;
        binState.inputProfile.toneCurve = false;
        const std::vector<uint8_t> binFrame = tlv::encodeFullSnapshot(binState);
        checkPass(!binFrame.empty(), "encodes RFB1 binary frame for pipeline render");
        checkPass(sony2fuji_apply_params_binary(session, binFrame.data(), binFrame.size()) == SONY2FUJI_STATUS_OK,
                  "sony2fuji_apply_params_binary accepts v25 input_profile frame");
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW;
        const std::string inPathStr = bayerDng.u8string();
        req.input_path = inPathStr.c_str();
        req.output_target = SONY2FUJI_TARGET_BUFFER;
        req.output_format = SONY2FUJI_OUTPUT_RGBA8;
        req.jpeg_quality = 95;
        req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.intent = SONY2FUJI_INTENT_FINAL;
        req.lut_strength = 1.0f;
        req.brightness = req.contrast = req.saturation = 1.0f;
        req.wb_mode = SONY2FUJI_WB_CAMERA;
        req.temperature = 6500.0f;
        req.tint = 0.0f;
        req.wb_mul[0] = req.wb_mul[1] = req.wb_mul[2] = req.wb_mul[3] = 1.0f;
        sony2fuji_buffer buf{};
        checkPass(sony2fuji_process(session, &req, &buf) == SONY2FUJI_STATUS_OK,
                  "Pipeline renders after RFB1 binary apply");
        if (buf.data) {
            pxABinary.assign(static_cast<const uint8_t*>(buf.data),
                             static_cast<const uint8_t*>(buf.data) + buf.height * buf.stride_bytes);
        }
        sony2fuji_release_buffer(&buf);
        const uint64_t dcBin = sony2fuji_session_get_raw_decode_count(session);
        checkPass(dcBin == dc1, "RFB1 binary apply hits RAW cache (dcBin=" + std::to_string(dcBin) + " vs dc1=" + std::to_string(dc1) + ")");
        checkPass(pxABinary == pxA, "RFB1 binary apply matches JSON render pixels");
    }

    // Toggle look_table -> invalidates cache
    checkPass(renderWith(dcpPathA.u8string(), shaA, true, false, false, SONY2FUJI_WB_CAMERA, 6500.0f, pxNoLook) == SONY2FUJI_STATUS_OK,
              "Pipeline toggles look_table off");
    dc2 = sony2fuji_session_get_raw_decode_count(session);
    checkPass(dc2 == dc1 + 1, "toggling look_table invalidates RAW cache");

    // Toggle tone_curve -> invalidates cache
    checkPass(renderWith(dcpPathA.u8string(), shaA, true, false, true, SONY2FUJI_WB_CAMERA, 6500.0f, pxTone) == SONY2FUJI_STATUS_OK,
              "Pipeline toggles tone_curve on");
    dc3 = sony2fuji_session_get_raw_decode_count(session);
    checkPass(dc3 == dc2 + 1, "toggling tone_curve invalidates RAW cache");

    // Change WB -> invalidates cache
    checkPass(renderWith(dcpPathA.u8string(), shaA, true, false, true, SONY2FUJI_WB_TEMPERATURE, 4200.0f, pxWb) == SONY2FUJI_STATUS_OK,
              "Pipeline changes WB temperature with DCP active");
    dc4 = sony2fuji_session_get_raw_decode_count(session);
    checkPass(dc4 == dc3 + 1, "changing WB invalidates RAW cache");

    // Interactive preview WB drag with active DCP MUST NOT take the linear 3x3 WB shortcut
    {
        checkPass(sony2fuji_session_set_interactive_preview(session, 1) == SONY2FUJI_STATUS_OK,
                  "enables interactive preview");
        auto renderPreviewWb = [&](float tempK) -> sony2fuji_status {
            nlohmann::json params = {
                {"schema_version", 25},
                {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
                {"input", {{"path", bayerDng.u8string()}, {"type", "raw"}}},
                {"edits", {
                    {"exposure", {{"mode", "scene"}, {"ev", 0.0}, {"brightness", 1.0}}},
                    {"white_balance", {{"mode", "temperature"}, {"temperature_kelvin", tempK}, {"tint", 0.0}}},
                    {"input_profile", {
                        {"source", "dcp_file"},
                        {"path", dcpPathA.u8string()},
                        {"sha256", shaA},
                        {"hue_sat_map", true},
                        {"look_table", true},
                        {"tone_curve", false},
                    }}
                }}
            };
            const auto applySt = sony2fuji_apply_params_json(session, params.dump().c_str());
            if (applySt != SONY2FUJI_STATUS_OK) return applySt;
            sony2fuji_request req{};
            req.version = SONY2FUJI_REQUEST_VERSION;
            req.struct_size = sizeof(req);
            req.input_type = SONY2FUJI_INPUT_RAW;
            const std::string inPathStr = bayerDng.u8string();
            req.input_path = inPathStr.c_str();
            req.output_target = SONY2FUJI_TARGET_BUFFER;
            req.output_format = SONY2FUJI_OUTPUT_RGBA8;
            req.jpeg_quality = 95;
            req.size_mode = SONY2FUJI_SIZE_NATIVE;
            req.intent = SONY2FUJI_INTENT_PREVIEW;
            req.preview_long_edge = 64;
            req.lut_strength = 1.0f;
            req.brightness = req.contrast = req.saturation = 1.0f;
            req.wb_mode = SONY2FUJI_WB_TEMPERATURE;
            req.temperature = tempK;
            req.tint = 0.0f;
            req.wb_mul[0] = req.wb_mul[1] = req.wb_mul[2] = req.wb_mul[3] = 1.0f;
            sony2fuji_buffer buf{};
            const auto st = sony2fuji_process(session, &req, &buf);
            sony2fuji_release_buffer(&buf);
            return st;
        };
        checkPass(renderPreviewWb(5200.0f) == SONY2FUJI_STATUS_OK, "interactive preview renders DCP A at 5200K");
        const uint64_t dcPrev1 = sony2fuji_session_get_raw_decode_count(session);
        checkPass(renderPreviewWb(3600.0f) == SONY2FUJI_STATUS_OK, "interactive preview drags WB to 3600K with DCP A");
        const uint64_t dcPrev2 = sony2fuji_session_get_raw_decode_count(session);
        checkPass(dcPrev2 == dcPrev1 + 1,
                  "interactive preview WB drag with active DCP bypasses linear 3x3 shortcut and re-decodes");
        checkPass(sony2fuji_session_set_interactive_preview(session, 0) == SONY2FUJI_STATUS_OK,
                  "disables interactive preview");
        dc4 = dcPrev2;
    }

    // Switch to DCP B -> invalidates cache
    checkPass(renderWith(dcpPathB.u8string(), shaB, true, true, false, SONY2FUJI_WB_CAMERA, 6500.0f, pxB) == SONY2FUJI_STATUS_OK,
              "Pipeline switches to DCP B");
    dc5 = sony2fuji_session_get_raw_decode_count(session);
    checkPass(dc5 == dc4 + 1 && pxB != pxA, "switching profile invalidates RAW cache and alters pixels");

    // Restore DCP A -> decodes once, then identical repeat hits cache again
    {
        std::vector<uint8_t> pxRestore1, pxRestore2;
        checkPass(renderWith(dcpPathA.u8string(), shaA, true, true, false, SONY2FUJI_WB_CAMERA, 6500.0f, pxRestore1) == SONY2FUJI_STATUS_OK,
                  "Pipeline restores DCP A");
        const uint64_t dcRestore1 = sony2fuji_session_get_raw_decode_count(session);
        checkPass(renderWith(dcpPathA.u8string(), shaA, true, true, false, SONY2FUJI_WB_CAMERA, 6500.0f, pxRestore2) == SONY2FUJI_STATUS_OK,
                  "Pipeline re-hits cache after restoring DCP A");
        const uint64_t dcRestore2 = sony2fuji_session_get_raw_decode_count(session);
        checkPass(dcRestore2 == dcRestore1 && pxRestore1 == pxA && pxRestore2 == pxA,
                  "restoring DCP A produces identical pixels and re-hits RAW cache");
        dc5 = dcRestore2;
    }

    // SHA-256 tamper protection: replace dcpPathB on disk with dcpBytesA while keeping shaB in params
    writeFile(dcpPathB, dcpBytesA);
    std::vector<uint8_t> pxTampered;
    const auto tamperSt = renderWith(dcpPathB.u8string(), shaB, true, true, false, SONY2FUJI_WB_CAMERA, 6500.0f, pxTampered);
    checkPass(tamperSt != SONY2FUJI_STATUS_OK, "replacing DCP file at same path fails SHA-256 verification (never silently renders)");
    dc6 = sony2fuji_session_get_raw_decode_count(session);
    checkPass(dc6 == dc5, "tampered DCP fails before decoding");

    // Out-of-range DNG embedded index fails cleanly
    {
        nlohmann::json badDng = {
            {"schema_version", 25},
            {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
            {"input", {{"path", bayerDng.u8string()}, {"type", "raw"}}},
            {"edits", {
                {"exposure", {{"mode", "scene"}, {"ev", 0.0}, {"brightness", 1.0}}},
                {"white_balance", {{"mode", "camera"}}},
                {"input_profile", {{"source", "dng_embedded"}, {"dng_profile_index", 99}}}
            }}
        };
        checkPass(sony2fuji_apply_params_json(session, badDng.dump().c_str()) == SONY2FUJI_STATUS_OK,
                  "applies out-of-range dng_embedded params");
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW;
        const std::string inPathStr = bayerDng.u8string();
        req.input_path = inPathStr.c_str();
        req.output_target = SONY2FUJI_TARGET_BUFFER;
        req.output_format = SONY2FUJI_OUTPUT_RGBA8;
        req.jpeg_quality = 95;
        req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.intent = SONY2FUJI_INTENT_FINAL;
        req.lut_strength = 1.0f;
        req.brightness = req.contrast = req.saturation = 1.0f;
        req.wb_mode = SONY2FUJI_WB_CAMERA;
        req.wb_mul[0] = req.wb_mul[1] = req.wb_mul[2] = req.wb_mul[3] = 1.0f;
        sony2fuji_buffer buf{};
        checkPass(sony2fuji_process(session, &req, &buf) != SONY2FUJI_STATUS_OK,
                  "out-of-range dng_embedded index fails cleanly on render");
        sony2fuji_release_buffer(&buf);
    }
    sony2fuji_session_destroy(session);
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
}

} // namespace

int main() {
    testSchemaV25JsonRoundTripAndValidation();
    testRfb1BinaryTlvRoundTrip();
    testReadOnlyCAbiAndPipelineEndToEnd();

    if (rawlab::test::failureCount() != 0) {
        std::cerr << rawlab::test::failureCount() << " checkPass(s) failed\n";
        return 1;
    }
    std::cout << "PASS camera_input_profile_protocol_tests\n";
    return 0;
}
