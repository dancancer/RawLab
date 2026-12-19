// v4 “RAW 细节优化”开关（配方根字段 raw_detail，schema 23；RFB1 标签 0x000B）：解析、写出、二进制往返、
// 会话里切换后重新解码且不串用缓存、预览曝光锚点共用，以及 v1–v3 拒绝该字段。
#include "test_harness.h"
#include "raw_quality_scenes.h"

#include "domain/recipe/edit_recipe_params.h"
#include "domain/recipe/params_binary_tlv.h"
#include "pipeline/sdr/pipeline.h"
#include "ffi/session_internal.h"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

using Json = nlohmann::json;
using rawlab::test::requirePass;
using namespace sony2fuji;

Json recipe(int schema, int processing) {
    return {{"schema_version", schema},
            {"processing", {{"family", "rawlab"}, {"version", processing}, {"quality", "standard"}}},
            {"input", {{"path", "input.dng"}}},
            {"edits", {{"exposure", {{"mode", "preview"}}}}},
            {"output", {{"path", "output.png"}, {"format", "png"}}}};
}

bool parses(const Json& document, EditRecipe& out) {
    std::string error;
    return parseEditRecipe(document.dump(), out, error);
}

void fileRecipes() {
    EditRecipe parsed;
    auto off = recipe(23, 4);
    off["raw_detail"] = "off";
    requirePass(parses(off, parsed) && !parsed.rawDetail, "schema 23 v4 accepts raw_detail off");
    const auto written = Json::parse(serializeEditRecipe(parsed));
    requirePass(written.at("schema_version") == 23 && written.at("raw_detail") == "off",
                "raw_detail off is written with schema 23");
    EditRecipe again;
    requirePass(parses(written, again) && !again.rawDetail && serializeEditRecipe(again) == serializeEditRecipe(parsed),
                "raw_detail off round-trips");

    auto on = recipe(23, 4);
    on["raw_detail"] = "on";
    requirePass(parses(on, parsed) && parsed.rawDetail, "explicit raw_detail on is accepted");
    const auto normalizedOn = Json::parse(serializeEditRecipe(parsed));
    requirePass(!normalizedOn.contains("raw_detail") && normalizedOn.at("schema_version").get<int>() <= 18,
                "on is the default: not written, lowest compatible schema");
    requirePass(parses(recipe(23, 4), parsed) && parsed.rawDetail, "absent raw_detail means on for v4");
    requirePass(parses(recipe(22, 4), parsed) && parsed.rawDetail, "older schemas keep v4 detail on");

    auto old = recipe(22, 4);
    old["raw_detail"] = "off";
    requirePass(!parses(old, parsed), "schema 22 rejects raw_detail");
    for (int version = 1; version <= 3; ++version) {
        for (const char* value : {"on", "off"}) {
            auto bad = recipe(23, version);
            bad["raw_detail"] = value;
            requirePass(!parses(bad, parsed), "raw_detail is rejected for processing versions 1-3");
        }
    }
    for (const Json& value : {Json("auto"), Json(""), Json(true), Json(0), Json(nullptr), Json::object()}) {
        auto bad = recipe(23, 4);
        bad["raw_detail"] = value;
        requirePass(!parses(bad, parsed), "unknown raw_detail values are rejected");
    }
    auto raster = recipe(23, 4);
    raster["input"]["type"] = "raster";
    raster["edits"]["exposure"]["mode"] = "sensor";
    requirePass(parses(raster, parsed), "raster v4 recipe without raw_detail is valid");
    raster["raw_detail"] = "off";
    requirePass(!parses(raster, parsed), "raw_detail requires a raw input");

    EditRecipe invalid;
    requirePass(parses(recipe(23, 3), invalid), "v3 recipe");
    invalid.rawDetail = false;
    bool thrown = false;
    try {
        serializeEditRecipe(invalid);
    } catch (const std::invalid_argument&) {
        thrown = true;
    }
    requirePass(thrown, "the serializer refuses raw_detail off outside processing version 4");
}

void binaryFrames() {
    CanonicalEditState state{};
    state.processingVersion = ProcessingVersion::FrontEndV4;
    state.wavelet.processingVersion = state.processingVersion;
    state.inputPath = "input.dng";
    const auto defaultFrame = tlv::encodeFullSnapshot(state);
    state.rawDetail = false;
    const auto offFrame = tlv::encodeFullSnapshot(state);
    requirePass(offFrame.size() > defaultFrame.size(), "raw_detail off adds the 0x000B record");
    CanonicalEditState decoded{};
    tlv::FrameOp op{};
    std::string error;
    requirePass(tlv::decodeEditStateBinaryFrame(offFrame.data(), offFrame.size(), false, {}, decoded, op, &error) &&
                !decoded.rawDetail && decoded.processingVersion == ProcessingVersion::FrontEndV4,
                "raw_detail off survives a binary round trip: " + error);
    requirePass(tlv::decodeEditStateBinaryFrame(defaultFrame.data(), defaultFrame.size(), false, {}, decoded, op, &error) &&
                decoded.rawDetail, "a frame without the tag means on");

    tlv::FrameBuilder bad(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
    bad.addU32(tlv::Tag::SchemaVersion, 23);
    bad.addU32(tlv::Tag::ProcessingVersion, 4);
    bad.addU32(tlv::Tag::RawDetail, 2);
    const auto badFrame = bad.build();
    requirePass(!tlv::decodeEditStateBinaryFrame(badFrame.data(), badFrame.size(), false, {}, decoded, op, &error),
                "out-of-range TAG_RAW_DETAIL is rejected");
    tlv::FrameBuilder hdr(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
    hdr.addU32(tlv::Tag::RawDetail, 0);
    const auto hdrFrame = hdr.build();
    requirePass(!tlv::decodeEditStateBinaryFrame(hdrFrame.data(), hdrFrame.size(), false, {}, decoded, op, &error),
                "TAG_RAW_DETAIL is SDR-only");

    // HDR camera_development raw_detail (RFB1 tag 0x080F)
    CanonicalEditState hdrState{};
    hdrState.isHdr = true;
    hdrState.schemaVersion = 19;
    hdrState.hdr.processingVersion = 10;
    hdrState.hdr.inputType = "raw";
    hdrState.hdr.hasCameraDevelopment = true;
    hdrState.hdr.cameraDevelopment.hasProcessingVersion = true;
    hdrState.hdr.cameraDevelopment.processingVersion = ProcessingVersion::FrontEndV4;
    hdrState.hdr.cameraDevelopment.rawDetail = true;
    const auto hdrDefaultFrame = tlv::encodeFullSnapshot(hdrState);
    hdrState.hdr.cameraDevelopment.rawDetail = false;
    const auto hdrOffFrame = tlv::encodeFullSnapshot(hdrState);
    requirePass(hdrOffFrame.size() > hdrDefaultFrame.size(), "HDR raw_detail off adds the 0x080F record");
    requirePass(tlv::decodeEditStateBinaryFrame(hdrOffFrame.data(), hdrOffFrame.size(), false, {}, decoded, op, &error) &&
                decoded.isHdr && decoded.hdr.hasCameraDevelopment &&
                decoded.hdr.cameraDevelopment.hasProcessingVersion &&
                decoded.hdr.cameraDevelopment.processingVersion == ProcessingVersion::FrontEndV4 &&
                !decoded.hdr.cameraDevelopment.rawDetail,
                "HDR raw_detail off survives binary round trip: " + error);
    requirePass(tlv::decodeEditStateBinaryFrame(hdrDefaultFrame.data(), hdrDefaultFrame.size(), false, {}, decoded, op, &error) &&
                decoded.hdr.cameraDevelopment.rawDetail,
                "HDR frame without 0x080F defaults raw_detail to on");

    // Incremental patch transitions for 0x080F
    const CanonicalEditState hdrCommittedOff = hdrState;
    {
        tlv::FrameBuilder patchOn(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
        patchOn.addU32(tlv::Tag::HdrCamDevRawDetail, 1);
        const auto f = patchOn.build();
        requirePass(tlv::decodeEditStateBinaryFrame(f.data(), f.size(), true, hdrCommittedOff, decoded, op, &error) &&
                    decoded.hdr.cameraDevelopment.rawDetail,
                    "HDR incremental patch 0x080F=1 turns detail back on: " + error);
    }
    {
        tlv::FrameBuilder patchV3Reset(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
        patchV3Reset.addU32(tlv::Tag::HdrCamDevProcessingVersion, 3);
        patchV3Reset.addU32(tlv::Tag::HdrCamDevRawDetail, 1);
        const auto f = patchV3Reset.build();
        requirePass(tlv::decodeEditStateBinaryFrame(f.data(), f.size(), true, hdrCommittedOff, decoded, op, &error) &&
                    decoded.hdr.cameraDevelopment.processingVersion == ProcessingVersion::BasicV3 &&
                    decoded.hdr.cameraDevelopment.rawDetail,
                    "HDR incremental patch v4+off -> v3+on succeeds: " + error);
    }
    {
        tlv::FrameBuilder patchV3Bad(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
        patchV3Bad.addU32(tlv::Tag::HdrCamDevProcessingVersion, 3);
        const auto f = patchV3Bad.build();
        requirePass(!tlv::decodeEditStateBinaryFrame(f.data(), f.size(), true, hdrCommittedOff, decoded, op, &error),
                    "HDR incremental patch v4+off -> v3 without 0x080F=1 is rejected");
    }
    {
        tlv::FrameBuilder sdrBad(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
        sdrBad.addU32(tlv::Tag::HdrCamDevRawDetail, 0);
        const auto f = sdrBad.build();
        requirePass(!tlv::decodeEditStateBinaryFrame(f.data(), f.size(), false, {}, decoded, op, &error),
                    "0x080F is HDR-only");
    }
    {
        tlv::FrameBuilder badVal(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        badVal.addBool(tlv::Tag::HdrCamDevPresent, true);
        badVal.addU32(tlv::Tag::HdrCamDevProcessingVersion, 4);
        badVal.addU32(tlv::Tag::HdrCamDevRawDetail, 2);
        const auto f = badVal.build();
        requirePass(!tlv::decodeEditStateBinaryFrame(f.data(), f.size(), false, {}, decoded, op, &error),
                    "out-of-range 0x080F is rejected");
    }
    {
        tlv::FrameBuilder conflict(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        conflict.addBool(tlv::Tag::HdrCamDevPresent, false);
        conflict.addU32(tlv::Tag::HdrCamDevRawDetail, 0);
        const auto f = conflict.build();
        requirePass(!tlv::decodeEditStateBinaryFrame(f.data(), f.size(), false, {}, decoded, op, &error),
                    "0x080F conflicts with HdrCamDevPresent=false");
    }
}

struct Session {
    sony2fuji_session* handle = nullptr;
    Session() {
        requirePass(sony2fuji_session_create(&handle) == SONY2FUJI_STATUS_OK, "session");
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        requirePass(sony2fuji_session_set_gpu_config(handle, &gpu) == SONY2FUJI_STATUS_OK, "GPU off");
    }
    ~Session() { sony2fuji_session_destroy(handle); }
    // 句柄不是裸指针，必须经 SessionLease 取得内部管线。
    uint64_t anchorEstimates() const {
        SessionLease lease;
        requirePass(SessionLease::acquire(handle, lease), "session lease");
        return lease.constRaw()->pipeline.previewAnchorEstimateCount();
    }
    CanonicalEditState committed() const {
        SessionLease lease;
        requirePass(SessionLease::acquire(handle, lease), "session lease");
        CanonicalEditState state;
        requirePass(lease.constRaw()->pipeline.getCommittedEditState(state), "committed state");
        return state;
    }
};

std::string sessionState(int processing, const char* rawDetail, const char* wbMode) {
    Json state = {{"processing", {{"family", "rawlab"}, {"version", processing}, {"quality", "standard"}}},
                  {"edits", {{"exposure", {{"mode", "preview"}}},
                             {"white_balance", std::string(wbMode) == "temperature"
                                 ? Json{{"mode", "temperature"}, {"temperature_kelvin", 5200}, {"tint", 3}}
                                 : Json{{"mode", wbMode}}}}}};
    if (rawDetail) state["raw_detail"] = rawDetail;
    return state.dump();
}

std::vector<uint8_t> render(Session& session, const std::string& path, bool temperature) {
    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION;
    request.struct_size = sizeof(request);
    request.input_type = SONY2FUJI_INPUT_RAW;
    request.input_path = path.c_str();
    request.temperature = temperature ? 5200 : 6500;
    request.tint = temperature ? 3 : 0;
    request.brightness = request.contrast = request.saturation = 1;
    request.wb_mode = temperature ? SONY2FUJI_WB_TEMPERATURE : SONY2FUJI_WB_CAMERA;
    request.intent = SONY2FUJI_INTENT_FINAL;
    request.size_mode = SONY2FUJI_SIZE_NATIVE;
    request.output_target = SONY2FUJI_TARGET_BUFFER;
    request.output_format = SONY2FUJI_OUTPUT_RGB8;
    sony2fuji_buffer buffer{};
    requirePass(sony2fuji_process(session.handle, &request, &buffer) == SONY2FUJI_STATUS_OK, "render");
    const auto* bytes = static_cast<const uint8_t*>(buffer.data);
    std::vector<uint8_t> pixels(bytes, bytes + buffer.size_bytes);
    sony2fuji_release_buffer(&buffer);
    return pixels;
}

void sessionToggle(const std::string& path) {
    for (const char* wb : {"camera", "temperature"}) {
        const bool temperature = std::string(wb) == "temperature";
        Session session;
        requirePass(sony2fuji_apply_params(session.handle, sessionState(4, nullptr, wb).c_str()) == SONY2FUJI_STATUS_OK,
                    "v4 session state without raw_detail");
        const auto on = render(session, path, temperature);
        const auto decodes = sony2fuji_session_get_raw_decode_count(session.handle);
        const auto anchors = session.anchorEstimates();
        requirePass(!temperature || anchors == 1, "temperature WB in preview exposure mode estimates the anchor once");
        requirePass(render(session, path, temperature) == on && sony2fuji_session_get_raw_decode_count(session.handle) == decodes,
                    "an unchanged state reuses the cached decode");

        requirePass(sony2fuji_apply_params(session.handle, sessionState(4, "off", wb).c_str()) == SONY2FUJI_STATUS_OK,
                    "raw_detail off");
        const auto off = render(session, path, temperature);
        requirePass(off != on, "raw_detail changes v4 pixels");
        requirePass(sony2fuji_session_get_raw_decode_count(session.handle) == decodes + 1,
                    "switching raw_detail decodes the RAW again");
        requirePass(session.anchorEstimates() == anchors,
                    "the preview exposure anchor is shared by both variants");

        requirePass(sony2fuji_apply_params(session.handle, sessionState(4, "on", wb).c_str()) == SONY2FUJI_STATUS_OK,
                    "raw_detail on");
        requirePass(render(session, path, temperature) == on && sony2fuji_session_get_raw_decode_count(session.handle) == decodes + 2,
                    "switching back re-decodes and never serves the other variant");

        CanonicalEditState committed = session.committed();
        committed.rawDetail = false;
        const auto frame = tlv::encodeFullSnapshot(committed);
        requirePass(sony2fuji_apply_params_binary(session.handle, frame.data(), frame.size()) == SONY2FUJI_STATUS_OK,
                    "binary raw_detail off");
        requirePass(render(session, path, temperature) == off, "the binary channel selects the same variant as JSON");

        Session fresh;
        requirePass(sony2fuji_apply_params(fresh.handle, sessionState(4, "off", wb).c_str()) == SONY2FUJI_STATUS_OK &&
                    render(fresh, path, temperature) == off, "a fresh session renders the same off variant");

        const auto before = sony2fuji_session_get_raw_decode_count(session.handle);
        requirePass(sony2fuji_apply_params(session.handle, sessionState(3, "off", wb).c_str()) ==
                    SONY2FUJI_STATUS_INVALID_ARGUMENT, "v3 session state rejects raw_detail");
        CanonicalEditState v3 = committed;
        v3.processingVersion = ProcessingVersion::BasicV3;
        v3.wavelet.processingVersion = v3.processingVersion;
        const auto v3Frame = tlv::encodeFullSnapshot(v3);
        requirePass(sony2fuji_apply_params_binary(session.handle, v3Frame.data(), v3Frame.size()) ==
                    SONY2FUJI_STATUS_INVALID_ARGUMENT, "a v3 binary frame cannot turn detail off");
        requirePass(render(session, path, temperature) == off && sony2fuji_session_get_raw_decode_count(session.handle) == before,
                    "rejected states leave the session untouched");
    }
}

void hdrSessionAndRoiToggle(const std::string& path) {
    // 1. Probe capability flags on Bayer DNG (both default and versioned probe).
    for (int pv : {0, 3, 4}) {
        sony2fuji_hdr_camera_source_info_v1 info{};
        info.base.version = SONY2FUJI_HDR_VERSION;
        info.base.struct_size = sizeof(info);
        sony2fuji_hdr_diagnostic_v1 diag{};
        diag.version = SONY2FUJI_HDR_VERSION;
        diag.struct_size = sizeof(diag);
        const auto st = pv == 0
            ? sony2fuji_hdr_probe_camera_raw(path.c_str(), &info.base, &diag)
            : sony2fuji_hdr_probe_camera_raw_with_processing(
                  path.c_str(), static_cast<sony2fuji_processing_version>(pv), &info.base, &diag);
        requirePass(st == SONY2FUJI_STATUS_OK, "HDR camera RAW probe succeeded");
        const uint32_t expectedCaps = SONY2FUJI_HDR_CAMERA_SOURCE_BAYER |
            SONY2FUJI_HDR_CAMERA_SOURCE_CAPTURE_SHARPENING |
            SONY2FUJI_HDR_CAMERA_SOURCE_DUAL_DEMOSAIC;
        requirePass((info.capabilities & expectedCaps) == expectedCaps,
                    "Bayer DNG probe reports BAYER | CAPTURE_SHARPENING | DUAL_DEMOSAIC");
    }

    auto decodeJson = [&](sony2fuji_session* s, const std::string& json) {
        sony2fuji_hdr_decode_options_v1 opts{};
        opts.version = SONY2FUJI_HDR_VERSION;
        opts.struct_size = sizeof(opts);
        opts.intent = SONY2FUJI_INTENT_FINAL;
        sony2fuji_hdr_image_pair_v1 pair{};
        pair.version = SONY2FUJI_HDR_VERSION;
        pair.struct_size = sizeof(pair);
        sony2fuji_hdr_diagnostic_v1 diag{};
        diag.version = SONY2FUJI_HDR_VERSION;
        diag.struct_size = sizeof(diag);
        requirePass(sony2fuji_hdr_decode_camera_raw_json(s, path.c_str(), &opts, json.c_str(), &pair, &diag) ==
                        SONY2FUJI_STATUS_OK,
                    "HDR decode_camera_raw_json failed");
        const auto* bytes = static_cast<const uint8_t*>(pair.hdr.data);
        std::vector<uint8_t> out(bytes, bytes + pair.hdr.size_bytes);
        sony2fuji_hdr_release_pair(&pair);
        return out;
    };

    auto decodeLegacy = [&](sony2fuji_session* s) {
        sony2fuji_hdr_decode_options_v1 opts{};
        opts.version = SONY2FUJI_HDR_VERSION;
        opts.struct_size = sizeof(opts);
        opts.intent = SONY2FUJI_INTENT_FINAL;
        sony2fuji_hdr_image_pair_v1 pair{};
        pair.version = SONY2FUJI_HDR_VERSION;
        pair.struct_size = sizeof(pair);
        sony2fuji_hdr_diagnostic_v1 diag{};
        diag.version = SONY2FUJI_HDR_VERSION;
        diag.struct_size = sizeof(diag);
        requirePass(sony2fuji_hdr_decode_camera_raw(s, path.c_str(), &opts, &pair, &diag) == SONY2FUJI_STATUS_OK,
                    "HDR legacy decode failed");
        const auto* bytes = static_cast<const uint8_t*>(pair.hdr.data);
        std::vector<uint8_t> out(bytes, bytes + pair.hdr.size_bytes);
        sony2fuji_hdr_release_pair(&pair);
        return out;
    };

    Session session;
    requirePass(sony2fuji_session_set_processing_version(session.handle, SONY2FUJI_PROCESSING_BASIC_V3) ==
                    SONY2FUJI_STATUS_OK,
                "set v3");
    const auto v3Legacy = decodeLegacy(session.handle);
    const auto v3Json = decodeJson(session.handle, Json({{"camera_development", {{"processing_version", 3}}}}).dump());
    const auto v4Default = decodeJson(session.handle, Json({{"camera_development", {{"processing_version", 4}}}}).dump());
    const auto v4On = decodeJson(session.handle, Json({{"camera_development", {{"processing_version", 4}, {"raw_detail", "on"}}}}).dump());
    const auto v4Off = decodeJson(session.handle, Json({{"camera_development", {{"processing_version", 4}, {"raw_detail", "off"}}}}).dump());

    requirePass(v3Json == v3Legacy, "HDR v3 JSON matches legacy v3 (AHD, no sharpening) bit-for-bit");
    requirePass(v4Default == v4On, "HDR v4 absent raw_detail matches explicit raw_detail=on bit-for-bit");
    requirePass(v4On != v3Json, "HDR v4 differs from HDR v3");
    requirePass(v4Off != v4On, "HDR v4 raw_detail=off differs from raw_detail=on (capture sharpening active)");
    requirePass(v4Off != v3Json, "HDR v4 raw_detail=off differs from HDR v3 (DualAAHDVNG active)");

    // Committed RFB1 decode matches JSON bit-for-bit for v4+on and v4+off.
    for (bool detailOn : {true, false}) {
        CanonicalEditState st{};
        st.isHdr = true;
        st.schemaVersion = 19;
        st.hdr.processingVersion = 10;
        st.hdr.inputType = "raw";
        st.hdr.hasCameraDevelopment = true;
        st.hdr.cameraDevelopment.hasProcessingVersion = true;
        st.hdr.cameraDevelopment.processingVersion = ProcessingVersion::FrontEndV4;
        st.hdr.cameraDevelopment.rawDetail = detailOn;
        const auto frame = tlv::encodeFullSnapshot(st);
        requirePass(sony2fuji_apply_params_binary(session.handle, frame.data(), frame.size()) == SONY2FUJI_STATUS_OK,
                    "apply HDR v4 binary snapshot");
        sony2fuji_hdr_decode_options_v1 opts{};
        opts.version = SONY2FUJI_HDR_VERSION;
        opts.struct_size = sizeof(opts);
        opts.intent = SONY2FUJI_INTENT_FINAL;
        sony2fuji_hdr_image_pair_v1 pair{};
        pair.version = SONY2FUJI_HDR_VERSION;
        pair.struct_size = sizeof(pair);
        sony2fuji_hdr_diagnostic_v1 diag{};
        diag.version = SONY2FUJI_HDR_VERSION;
        diag.struct_size = sizeof(diag);
        requirePass(sony2fuji_hdr_decode_camera_raw_committed(session.handle, path.c_str(), &opts, &pair, &diag) ==
                        SONY2FUJI_STATUS_OK,
                    "HDR decode_camera_raw_committed failed");
        const auto* bytes = static_cast<const uint8_t*>(pair.hdr.data);
        std::vector<uint8_t> out(bytes, bytes + pair.hdr.size_bytes);
        sony2fuji_hdr_release_pair(&pair);
        requirePass(out == (detailOn ? v4On : v4Off),
                    "HDR decode_camera_raw_committed matches _json bit-for-bit");
    }

    // ROI cache isolation on a single session: v3 -> v4+on -> v4+off -> v3.
    auto renderRoi = [&](const std::string& json) {
        sony2fuji_hdr_render_options_v1 execOpts{};
        execOpts.version = SONY2FUJI_HDR_VERSION;
        execOpts.struct_size = sizeof(execOpts);
        execOpts.intent = SONY2FUJI_INTENT_FINAL;
        sony2fuji_hdr_roi_v1 roi{};
        roi.version = SONY2FUJI_HDR_VERSION;
        roi.struct_size = sizeof(roi);
        roi.norm_x0 = 0.0f; roi.norm_y0 = 0.0f; roi.norm_x1 = 1.0f; roi.norm_y1 = 1.0f;
        roi.max_output_long_edge = 256;
        roi.base_content_headroom = 2.0f;
        sony2fuji_hdr_image_pair_v1 pair{};
        pair.version = SONY2FUJI_HDR_VERSION;
        pair.struct_size = sizeof(pair);
        sony2fuji_hdr_roi_result_v1 roiRes{};
        roiRes.version = SONY2FUJI_HDR_VERSION;
        roiRes.struct_size = sizeof(roiRes);
        sony2fuji_hdr_diagnostic_v1 diag{};
        diag.version = SONY2FUJI_HDR_VERSION;
        diag.struct_size = sizeof(diag);
        requirePass(sony2fuji_hdr_render_camera_raw_roi_json(
                        session.handle, path.c_str(), &execOpts, json.c_str(), &roi, &pair, &roiRes, &diag) ==
                        SONY2FUJI_STATUS_OK,
                    "HDR render_camera_raw_roi_json failed");
        const auto* bytes = static_cast<const uint8_t*>(pair.hdr.data);
        std::vector<uint8_t> out(bytes, bytes + pair.hdr.size_bytes);
        sony2fuji_hdr_release_pair(&pair);
        return out;
    };

    const auto roiV3First = renderRoi(Json({{"camera_development", {{"processing_version", 3}}}}).dump());
    const auto roiV4On = renderRoi(Json({{"camera_development", {{"processing_version", 4}, {"raw_detail", "on"}}}}).dump());
    const auto roiV4Off = renderRoi(Json({{"camera_development", {{"processing_version", 4}, {"raw_detail", "off"}}}}).dump());
    const auto roiV3Second = renderRoi(Json({{"camera_development", {{"processing_version", 3}}}}).dump());
    requirePass(roiV3First == roiV3Second, "ROI v3 -> v4 -> v3 returns identical v3 pixels");
    requirePass(roiV4On != roiV3First, "ROI cache isolates v4+on from v3");
    requirePass(roiV4Off != roiV4On, "ROI cache isolates v4+off from v4+on");
    requirePass(roiV4Off != roiV3First, "ROI cache isolates v4+off from v3");
}

} // namespace

int main() {
    try {
        fileRecipes();
        binaryFrames();
        namespace q = rawlab::quality;
        // 每次运行用独立目录：并行的 ctest 或同机的多个构建不会互相覆盖或删掉对方的文件；失败时也清理。
        struct TempDir {
            std::filesystem::path path;
            TempDir() {
                const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                                   std::to_string(std::random_device{}());
                path = std::filesystem::temp_directory_path() / ("rawlab-raw-detail-tests-" + stamp);
                if (!std::filesystem::create_directory(path)) throw std::runtime_error("temp directory already exists");
            }
            ~TempDir() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
        } dir;
        const auto path = dir.path / "texture.dng";
        const auto scene = q::noisyCfaScene(q::detail::naturalTexture(), 9911);
        q::writeCfaDng(path, q::mosaicRggb(scene, q::kAsShotNeutral), scene.width, scene.height);
        sessionToggle(path.u8string());
        hdrSessionAndRoiToggle(path.u8string());
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
    std::cout << "PASS: raw_detail recipe, binary and session contract\n";
    return 0;
}
