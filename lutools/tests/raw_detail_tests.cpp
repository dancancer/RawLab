#include "test_harness.h"
#include "native_gpu_test_support.h"
#include "raw_quality_scenes.h"

#include "domain/recipe/capture_sharpening_recipe.h"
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
    uint64_t anchorEstimates() const {
        SessionLease lease;
        requirePass(SessionLease::acquire(handle, lease), "session lease");
        return lease.constRaw()->pipeline.previewAnchorEstimateCount();
    }
    uint64_t demosaicCount() const {
        SessionLease lease;
        requirePass(SessionLease::acquire(handle, lease), "session lease");
        return lease.constRaw()->pipeline.demosaicCount();
    }
    bool hasWarmCaptureSharpeningCache() const {
        SessionLease lease;
        requirePass(SessionLease::acquire(handle, lease), "session lease");
        return lease.constRaw()->pipeline.hasWarmCaptureSharpeningCache();
    }
    void releaseCaches() {
        SessionLease lease;
        requirePass(SessionLease::acquire(handle, lease), "session lease");
        lease.raw()->pipeline.releaseCaches();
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

    const auto roiV4ManualSmall = renderRoi(Json({{"camera_development", {
        {"processing_version", 4},
        {"capture_sharpening", {{"enabled", true}, {"radius_mode", "manual"}, {"radius", 0.5}, {"iterations", 1}}}
    }}}).dump());
    const auto roiV4ManualStrong = renderRoi(Json({{"camera_development", {
        {"processing_version", 4},
        {"capture_sharpening", {{"enabled", true}, {"radius_mode", "manual"}, {"radius", 1.3}, {"iterations", 6}, {"corner_boost", 0.25}}}
    }}}).dump());
    requirePass(roiV4ManualSmall != roiV4ManualStrong, "HDR ROI cache isolates distinct capture_sharpening configs");
}

void captureSharpeningV27Recipes() {
    EditRecipe parsed;
    auto custom = recipe(27, 4);
    custom["edits"]["capture_sharpening"] = {
        {"enabled", true},
        {"radius_mode", "manual"},
        {"radius", 1.1},
        {"threshold_mode", "manual"},
        {"threshold", 35.0},
        {"iterations", 5},
        {"anti_ringing", false},
        {"corner_boost", 0.25},
    };
    requirePass(parses(custom, parsed) &&
                parsed.rawDetail &&
                parsed.captureSharpening.enabled &&
                parsed.captureSharpening.radiusMode == CaptureSharpeningRadiusMode::Manual &&
                std::abs(parsed.captureSharpening.radius - 1.1f) < 1e-4f &&
                parsed.captureSharpening.thresholdMode == CaptureSharpeningThresholdMode::Manual &&
                std::abs(parsed.captureSharpening.threshold - 35.0f) < 1e-4f &&
                parsed.captureSharpening.iterations == 5 &&
                !parsed.captureSharpening.antiRinging &&
                std::abs(parsed.captureSharpening.cornerBoost - 0.25f) < 1e-4f,
                "schema 27 parses custom edits.capture_sharpening");
    const auto written = Json::parse(serializeEditRecipe(parsed));
    requirePass(written.at("schema_version") == 27 &&
                !written.contains("raw_detail") &&
                written.at("edits").contains("capture_sharpening") &&
                written.at("edits").at("capture_sharpening").at("radius_mode") == "manual" &&
                written.at("edits").at("capture_sharpening").at("iterations") == 5 &&
                written.at("edits").at("capture_sharpening").at("anti_ringing") == false,
                "custom capture_sharpening emits schema 27 without redundant raw_detail");
    EditRecipe again;
    requirePass(parses(written, again) && serializeEditRecipe(again) == serializeEditRecipe(parsed),
                "schema 27 custom capture_sharpening round-trips identically");

    auto legacyDef = recipe(27, 4);
    legacyDef["edits"]["capture_sharpening"] = {
        {"enabled", true}, {"radius_mode", "v4_legacy"}, {"radius", 0.8},
        {"threshold_mode", "auto"}, {"threshold", 50.0}, {"iterations", 3},
        {"anti_ringing", true}, {"corner_boost", 0.0},
    };
    requirePass(parses(legacyDef, parsed) && parsed.captureSharpening.isLegacyV4Default(),
                "schema 27 legacy default capture_sharpening parses");
    const auto normDef = Json::parse(serializeEditRecipe(parsed));
    requirePass(normDef.at("schema_version").get<int>() <= 18 &&
                !normDef.contains("raw_detail") &&
                !normDef.at("edits").contains("capture_sharpening"),
                "legacy v4 default omits capture_sharpening and drops to lowest compatible schema");

    auto simpleOff = recipe(27, 4);
    simpleOff["edits"]["capture_sharpening"] = {{"enabled", false}};
    requirePass(parses(simpleOff, parsed) && !parsed.rawDetail && parsed.captureSharpening.isLegacyV4SimpleOff(),
                "schema 27 simple off capture_sharpening parses");
    const auto normOff = Json::parse(serializeEditRecipe(parsed));
    requirePass(normOff.at("schema_version") == 23 &&
                normOff.at("raw_detail") == "off" &&
                !normOff.at("edits").contains("capture_sharpening"),
                "simple off emits raw_detail off at schema 23");

    auto customOff = recipe(27, 4);
    customOff["edits"]["capture_sharpening"] = {{"enabled", false}, {"radius_mode", "auto"}};
    requirePass(parses(customOff, parsed) && !parsed.rawDetail && !parsed.captureSharpening.enabled,
                "schema 27 custom disabled capture_sharpening parses");
    const auto normCustomOff = Json::parse(serializeEditRecipe(parsed));
    requirePass(normCustomOff.at("schema_version") == 27 &&
                !normCustomOff.contains("raw_detail") &&
                normCustomOff.at("edits").at("capture_sharpening").at("enabled") == false &&
                normCustomOff.at("edits").at("capture_sharpening").at("radius_mode") == "auto",
                "custom disabled capture_sharpening emits schema 27");

    auto matchConflict = customOff;
    matchConflict["raw_detail"] = "off";
    requirePass(parses(matchConflict, parsed) && !parsed.rawDetail, "matching raw_detail off and enabled false accepted");
    auto badConflict1 = custom;
    badConflict1["raw_detail"] = "off";
    requirePass(!parses(badConflict1, parsed), "raw_detail off conflicts with capture_sharpening.enabled true");
    auto badConflict2 = customOff;
    badConflict2["raw_detail"] = "on";
    requirePass(!parses(badConflict2, parsed), "raw_detail on conflicts with capture_sharpening.enabled false");

    auto badSchema = custom;
    badSchema["schema_version"] = 26;
    requirePass(!parses(badSchema, parsed), "schema 26 rejects edits.capture_sharpening");
    auto badV3 = custom;
    badV3["processing"]["version"] = 3;
    requirePass(!parses(badV3, parsed), "processing v3 rejects edits.capture_sharpening");
    auto badRaster = custom;
    badRaster["input"]["type"] = "raster";
    badRaster["edits"]["exposure"]["mode"] = "sensor";
    requirePass(!parses(badRaster, parsed), "raster input rejects edits.capture_sharpening");

    for (const Json& badObj : {
        Json{{"radius", 0.39}}, Json{{"radius", 1.51}},
        Json{{"threshold", -1}}, Json{{"threshold", 101}},
        Json{{"iterations", 0}}, Json{{"iterations", 11}}, Json{{"iterations", 3.5}},
        Json{{"corner_boost", -0.01}}, Json{{"corner_boost", 0.51}},
        Json{{"radius_mode", "bogus"}}, Json{{"threshold_mode", "bogus"}},
        Json{{"enabled", "yes"}}, Json{{"unknown_field", 1}}
    }) {
        auto bad = recipe(27, 4);
        bad["edits"]["capture_sharpening"] = badObj;
        requirePass(!parses(bad, parsed), "invalid capture_sharpening object rejected: " + badObj.dump());
    }

    CanonicalEditState hdrParsed{};
    std::string err;
    const Json hdrCustom = {
        {"processing", {{"family", "rawlab_hdr"}, {"version", 10}, {"quality", "standard"}}},
        {"camera_development", {
            {"processing_version", 4},
            {"capture_sharpening", {{"enabled", true}, {"radius_mode", "auto"}, {"iterations", 4}, {"corner_boost", 0.15}}}
        }}
    };
    requirePass(parseCanonicalEditState(hdrCustom.dump(), hdrParsed, err, {RecipeParseMode::SessionState, true}) &&
                hdrParsed.isHdr && hdrParsed.hdr.hasCameraDevelopment &&
                hdrParsed.hdr.cameraDevelopment.captureSharpening.radiusMode == CaptureSharpeningRadiusMode::Auto &&
                hdrParsed.hdr.cameraDevelopment.captureSharpening.iterations == 4,
                "HDR session JSON parses camera_development.capture_sharpening: " + err);
    Json hdrConflict = hdrCustom;
    hdrConflict["camera_development"]["raw_detail"] = "off";
    requirePass(!parseCanonicalEditState(hdrConflict.dump(), hdrParsed, err, {RecipeParseMode::SessionState, true}),
                "HDR session JSON rejects conflicting camera_development raw_detail and capture_sharpening");
}

void captureSharpeningBinaryFrames() {
    CanonicalEditState state{};
    state.schemaVersion = 27;
    state.processingVersion = ProcessingVersion::FrontEndV4;
    state.wavelet.processingVersion = state.processingVersion;
    state.inputPath = "input.dng";
    state.captureSharpening.enabled = true;
    state.captureSharpening.radiusMode = CaptureSharpeningRadiusMode::Manual;
    state.captureSharpening.radius = 1.15f;
    state.captureSharpening.thresholdMode = CaptureSharpeningThresholdMode::Manual;
    state.captureSharpening.threshold = 28.0f;
    state.captureSharpening.iterations = 6;
    state.captureSharpening.antiRinging = false;
    state.captureSharpening.cornerBoost = 0.30f;
    state.rawDetail = true;

    const auto snap = tlv::encodeFullSnapshot(state);
    CanonicalEditState decoded{};
    tlv::FrameOp op{};
    std::string error;
    requirePass(tlv::decodeEditStateBinaryFrame(snap.data(), snap.size(), false, {}, decoded, op, &error) &&
                decoded.captureSharpening == state.captureSharpening && decoded.rawDetail,
                "SDR custom capture_sharpening TLV snapshot round-trips: " + error);

    {
        tlv::FrameBuilder patch(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        patch.addU32(tlv::Tag::CaptureSharpeningFlags,
                     kCaptureSharpeningFlagPresent | kCaptureSharpeningFlagEnabled |
                     kCaptureSharpeningFlagRadiusAuto | kCaptureSharpeningFlagAntiRinging);
        patch.addF32(tlv::Tag::CaptureSharpeningCornerBoost, 0.12f);
        const auto f = patch.build();
        requirePass(tlv::decodeEditStateBinaryFrame(f.data(), f.size(), true, decoded, decoded, op, &error) &&
                    decoded.captureSharpening.radiusMode == CaptureSharpeningRadiusMode::Auto &&
                    decoded.captureSharpening.antiRinging &&
                    std::abs(decoded.captureSharpening.cornerBoost - 0.12f) < 1e-5f,
                    "SDR incremental capture_sharpening patch updates flags & corner_boost: " + error);
    }
    {
        tlv::FrameBuilder patchRawOff(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        patchRawOff.addU32(tlv::Tag::RawDetail, 0);
        const auto f = patchRawOff.build();
        CanonicalEditState offDecoded{};
        requirePass(tlv::decodeEditStateBinaryFrame(f.data(), f.size(), true, decoded, offDecoded, op, &error) &&
                    !offDecoded.rawDetail && !offDecoded.captureSharpening.enabled &&
                    offDecoded.captureSharpening.radiusMode == CaptureSharpeningRadiusMode::Auto,
                    "SDR incremental RawDetail=0 disables capture_sharpening while preserving custom mode: " + error);
    }
    {
        tlv::FrameBuilder patchV3Bad(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        patchV3Bad.addU32(tlv::Tag::ProcessingVersion, 3);
        const auto f = patchV3Bad.build();
        CanonicalEditState tmp{};
        requirePass(!tlv::decodeEditStateBinaryFrame(f.data(), f.size(), true, decoded, tmp, op, &error),
                    "SDR incremental v4+custom -> v3 without reset is rejected");
    }
    {
        tlv::FrameBuilder patchV3Reset(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        patchV3Reset.addU32(tlv::Tag::ProcessingVersion, 3);
        patchV3Reset.addU32(tlv::Tag::CaptureSharpeningFlags,
                            kCaptureSharpeningFlagPresent | kCaptureSharpeningFlagEnabled | kCaptureSharpeningFlagAntiRinging);
        patchV3Reset.addF32(tlv::Tag::CaptureSharpeningRadius, 0.80f);
        patchV3Reset.addF32(tlv::Tag::CaptureSharpeningThreshold, 50.0f);
        patchV3Reset.addU32(tlv::Tag::CaptureSharpeningIterations, 3);
        patchV3Reset.addF32(tlv::Tag::CaptureSharpeningCornerBoost, 0.0f);
        const auto f = patchV3Reset.build();
        CanonicalEditState v3Out{};
        requirePass(tlv::decodeEditStateBinaryFrame(f.data(), f.size(), true, decoded, v3Out, op, &error) &&
                    v3Out.processingVersion == ProcessingVersion::BasicV3 &&
                    v3Out.captureSharpening.isLegacyV4Default(),
                    "SDR incremental v4+custom -> v3 with explicit reset succeeds: " + error);
    }

    for (uint32_t badFlags : {0x02u, 0x41u, 0x0Fu}) {
        tlv::FrameBuilder bad(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
        bad.addU32(tlv::Tag::SchemaVersion, 27);
        bad.addU32(tlv::Tag::ProcessingVersion, 4);
        bad.addU32(tlv::Tag::CaptureSharpeningFlags, badFlags);
        const auto f = bad.build();
        CanonicalEditState tmp{};
        requirePass(!tlv::decodeEditStateBinaryFrame(f.data(), f.size(), false, {}, tmp, op, &error),
                    "invalid CaptureSharpeningFlags bitmask rejected");
    }
    {
        tlv::FrameBuilder conflict(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
        conflict.addU32(tlv::Tag::SchemaVersion, 27);
        conflict.addU32(tlv::Tag::ProcessingVersion, 4);
        conflict.addU32(tlv::Tag::RawDetail, 0);
        conflict.addU32(tlv::Tag::CaptureSharpeningFlags, kCaptureSharpeningFlagPresent | kCaptureSharpeningFlagEnabled);
        const auto f = conflict.build();
        CanonicalEditState tmp{};
        requirePass(!tlv::decodeEditStateBinaryFrame(f.data(), f.size(), false, {}, tmp, op, &error),
                    "conflicting RawDetail and CaptureSharpeningFlags rejected");
    }
    {
        tlv::FrameBuilder cross1(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        cross1.addU32(tlv::Tag::CaptureSharpeningFlags, kCaptureSharpeningFlagPresent | kCaptureSharpeningFlagEnabled);
        const auto f = cross1.build();
        CanonicalEditState tmp{};
        requirePass(!tlv::decodeEditStateBinaryFrame(f.data(), f.size(), false, {}, tmp, op, &error),
                    "SDR capture_sharpening tag rejected in HDR frame");
    }
    {
        tlv::FrameBuilder cross2(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
        cross2.addU32(tlv::Tag::HdrCamDevCaptureSharpeningFlags, kCaptureSharpeningFlagPresent | kCaptureSharpeningFlagEnabled);
        const auto f = cross2.build();
        CanonicalEditState tmp{};
        requirePass(!tlv::decodeEditStateBinaryFrame(f.data(), f.size(), false, {}, tmp, op, &error),
                    "HDR capture_sharpening tag rejected in SDR frame");
    }

    CanonicalEditState hdrState{};
    hdrState.isHdr = true;
    hdrState.schemaVersion = 19;
    hdrState.hdr.processingVersion = 10;
    hdrState.hdr.inputType = "raw";
    hdrState.hdr.hasCameraDevelopment = true;
    hdrState.hdr.cameraDevelopment.hasProcessingVersion = true;
    hdrState.hdr.cameraDevelopment.processingVersion = ProcessingVersion::FrontEndV4;
    hdrState.hdr.cameraDevelopment.captureSharpening = state.captureSharpening;
    hdrState.hdr.cameraDevelopment.rawDetail = true;
    const auto hdrSnap = tlv::encodeFullSnapshot(hdrState);
    CanonicalEditState hdrDecoded{};
    requirePass(tlv::decodeEditStateBinaryFrame(hdrSnap.data(), hdrSnap.size(), false, {}, hdrDecoded, op, &error) &&
                hdrDecoded.hdr.cameraDevelopment.captureSharpening == state.captureSharpening,
                "HDR camera_development capture_sharpening TLV snapshot round-trips: " + error);
    {
        tlv::FrameBuilder hdrConflict(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        hdrConflict.addBool(tlv::Tag::HdrCamDevPresent, false);
        hdrConflict.addU32(tlv::Tag::HdrCamDevCaptureSharpeningFlags, kCaptureSharpeningFlagPresent | kCaptureSharpeningFlagEnabled);
        const auto f = hdrConflict.build();
        CanonicalEditState tmp{};
        requirePass(!tlv::decodeEditStateBinaryFrame(f.data(), f.size(), false, {}, tmp, op, &error),
                    "HDR capture_sharpening tag conflicts with HdrCamDevPresent=false");
    }
}

void captureSharpeningSessionReportAndMaskPreview(const std::string& rawPath, const std::string& rasterPngPath) {
    Session session;
    sony2fuji_capture_sharpening_report_v1 report{};
    requirePass(sony2fuji_session_get_capture_sharpening_report(session.handle, &report) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "report rejects uninitialized version/struct_size");
    report.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    report.struct_size = sizeof(report);
    requirePass(sony2fuji_session_get_capture_sharpening_report(session.handle, &report) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "report before render returns INVALID_ARGUMENT");

    std::vector<uint8_t> dummyRgb(8u * 8u * 3u, 128u);
    sony2fuji_request rasterReq{};
    rasterReq.version = SONY2FUJI_REQUEST_VERSION;
    rasterReq.struct_size = sizeof(rasterReq);
    rasterReq.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    rasterReq.input_pixels = dummyRgb.data();
    rasterReq.input_width = 8;
    rasterReq.input_height = 8;
    rasterReq.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    rasterReq.input_color_space = SONY2FUJI_COLOR_SRGB;
    rasterReq.wb_mode = SONY2FUJI_WB_CAMERA;
    rasterReq.temperature = 6500.0f;
    rasterReq.brightness = rasterReq.contrast = rasterReq.saturation = 1.0f;
    rasterReq.intent = SONY2FUJI_INTENT_FINAL;
    rasterReq.size_mode = SONY2FUJI_SIZE_NATIVE;
    rasterReq.output_target = SONY2FUJI_TARGET_BUFFER;
    rasterReq.output_format = SONY2FUJI_OUTPUT_RGB8;
    sony2fuji_buffer tmpBuf{};
    requirePass(sony2fuji_process(session.handle, &rasterReq, &tmpBuf) == SONY2FUJI_STATUS_OK, "raster render");
    sony2fuji_release_buffer(&tmpBuf);
    report.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    report.struct_size = sizeof(report);
    requirePass(sony2fuji_session_get_capture_sharpening_report(session.handle, &report) == SONY2FUJI_STATUS_UNSUPPORTED,
                "report after raster render returns UNSUPPORTED");

    Json manualState = {
        {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
        {"edits", {
            {"exposure", {{"mode", "preview"}}},
            {"white_balance", {{"mode", "camera"}}},
            {"capture_sharpening", {
                {"enabled", true}, {"radius_mode", "manual"}, {"radius", 1.05},
                {"threshold_mode", "manual"}, {"threshold", 25.0},
                {"iterations", 4}, {"anti_ringing", true}, {"corner_boost", 0.20}
            }}
        }}
    };
    requirePass(sony2fuji_apply_params(session.handle, manualState.dump().c_str()) == SONY2FUJI_STATUS_OK,
                "apply manual capture_sharpening session state");
    const auto manualPixels = render(session, rawPath, false);
    const uint64_t decodesAfterManual = sony2fuji_session_get_raw_decode_count(session.handle);
    report = {};
    report.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    report.struct_size = sizeof(report);
    requirePass(sony2fuji_session_get_capture_sharpening_report(session.handle, &report) == SONY2FUJI_STATUS_OK &&
                report.requested == 1u && report.eligible == 1u && report.applied == 1u &&
                report.auto_source == SONY2FUJI_CAPTURE_SHARPENING_AUTO_NONE &&
                report.iterations == 4 && report.noise_tiles > 0 &&
                std::abs(report.applied_sigma - 1.05f) < 1e-4f &&
                std::abs(report.corner_boost - 0.20f) < 1e-4f &&
                report.mean_mask > 0.0f,
                "manual capture_sharpening report exposes exact sigma, iterations, corner_boost, and mask");

    Json autoState = manualState;
    autoState["edits"]["capture_sharpening"]["radius_mode"] = "auto";
    requirePass(sony2fuji_apply_params(session.handle, autoState.dump().c_str()) == SONY2FUJI_STATUS_OK,
                "apply auto capture_sharpening session state");
    const auto autoPixels = render(session, rawPath, false);
    requirePass(sony2fuji_session_get_raw_decode_count(session.handle) == decodesAfterManual + 1,
                "changing capture_sharpening config invalidates raw cache and re-decodes");
    requirePass(autoPixels != manualPixels, "auto capture_sharpening pixels differ from manual 1.05 + corner_boost");
    report = {};
    report.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    report.struct_size = sizeof(report);
    requirePass(sony2fuji_session_get_capture_sharpening_report(session.handle, &report) == SONY2FUJI_STATUS_OK &&
                report.applied == 1u &&
                report.auto_source != SONY2FUJI_CAPTURE_SHARPENING_AUTO_NONE &&
                report.estimated_auto_sigma >= 0.45f && report.estimated_auto_sigma <= 1.50f &&
                std::abs(report.applied_sigma - report.estimated_auto_sigma) < 1e-4f,
                "auto capture_sharpening report exposes auto_source and estimated_auto_sigma");

    CanonicalEditState tlvManual = session.committed();
    tlvManual.captureSharpening.radiusMode = CaptureSharpeningRadiusMode::Manual;
    tlvManual.captureSharpening.radius = 1.05f;
    tlvManual.captureSharpening.thresholdMode = CaptureSharpeningThresholdMode::Manual;
    tlvManual.captureSharpening.threshold = 25.0f;
    tlvManual.captureSharpening.iterations = 4;
    tlvManual.captureSharpening.antiRinging = true;
    tlvManual.captureSharpening.cornerBoost = 0.20f;
    const auto tlvManualFrame = tlv::encodeFullSnapshot(tlvManual);
    requirePass(sony2fuji_apply_params_binary(session.handle, tlvManualFrame.data(), tlvManualFrame.size()) == SONY2FUJI_STATUS_OK &&
                render(session, rawPath, false) == manualPixels,
                "RFB1 binary capture_sharpening matches JSON render bit-for-bit");

    sony2fuji_buffer maskBuf{};
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
                    session.handle, nullptr, 0, 0, 1, 1, 256, &maskBuf) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "mask preview rejects null path");
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
                    session.handle, rawPath.c_str(), 0.6f, 0.0f, 0.4f, 1.0f, 256, &maskBuf) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "mask preview rejects inverted ROI");
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
                    session.handle, rasterPngPath.c_str(), 0.0f, 0.0f, 1.0f, 1.0f, 256, &maskBuf) == SONY2FUJI_STATUS_UNSUPPORTED,
                "mask preview returns UNSUPPORTED for raster input");

    auto meanRedChannel = [](const sony2fuji_buffer& buf) {
        const auto* p = static_cast<const uint8_t*>(buf.data);
        double sum = 0.0;
        const size_t n = static_cast<size_t>(buf.width) * static_cast<size_t>(buf.height);
        for (size_t i = 0; i < n; ++i) {
            requirePass(p[i * 4u + 3u] == 255u, "mask preview alpha is opaque 255");
            sum += static_cast<double>(p[i * 4u + 0u]);
        }
        return n > 0 ? sum / static_cast<double>(n) : 0.0;
    };

    Json lowThr = manualState;
    lowThr["edits"]["capture_sharpening"]["threshold_mode"] = "manual";
    lowThr["edits"]["capture_sharpening"]["threshold"] = 5.0;
    requirePass(sony2fuji_apply_params(session.handle, lowThr.dump().c_str()) == SONY2FUJI_STATUS_OK, "low threshold");
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
                    session.handle, rawPath.c_str(), 0.0f, 0.0f, 1.0f, 1.0f, 256, &maskBuf) == SONY2FUJI_STATUS_OK &&
                maskBuf.data != nullptr && maskBuf.pixel_format == SONY2FUJI_PIXEL_RGBA8 &&
                maskBuf.width > 0 && maskBuf.height > 0 &&
                maskBuf.stride_bytes == maskBuf.width * 4u &&
                maskBuf.size_bytes == static_cast<size_t>(maskBuf.height) * maskBuf.stride_bytes,
                "mask preview renders valid RGBA8 buffer for low threshold");
    const double meanLowThr = meanRedChannel(maskBuf);
    sony2fuji_release_buffer(&maskBuf);

    Json highThr = lowThr;
    highThr["edits"]["capture_sharpening"]["threshold"] = 95.0;
    requirePass(sony2fuji_apply_params(session.handle, highThr.dump().c_str()) == SONY2FUJI_STATUS_OK, "high threshold");
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
                    session.handle, rawPath.c_str(), 0.0f, 0.0f, 1.0f, 1.0f, 256, &maskBuf) == SONY2FUJI_STATUS_OK,
                "mask preview renders valid RGBA8 buffer for high threshold");
    const double meanHighThr = meanRedChannel(maskBuf);
    sony2fuji_release_buffer(&maskBuf);
    requirePass(meanLowThr > meanHighThr, "lower capture sharpening threshold produces stronger mask response");

    Json cropped = lowThr;
    cropped["edits"]["geometry"] = {
        {"crop", {{"x", 0.1}, {"y", 0.1}, {"width", 0.8}, {"height", 0.8}}},
        {"quarter_turns", 1}
    };
    requirePass(sony2fuji_apply_params(session.handle, cropped.dump().c_str()) == SONY2FUJI_STATUS_OK, "cropped geometry");
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
                    session.handle, rawPath.c_str(), 0.25f, 0.25f, 0.75f, 0.75f, 64, &maskBuf) == SONY2FUJI_STATUS_OK &&
                maskBuf.width > 0 && maskBuf.height > 0 &&
                std::max(maskBuf.width, maskBuf.height) <= 64u,
                "mask preview respects geometry crop/rotation, sub-ROI, and max_output_long_edge");
    sony2fuji_release_buffer(&maskBuf);

    Session v3Session;
    requirePass(sony2fuji_apply_params(v3Session.handle, sessionState(3, nullptr, "camera").c_str()) == SONY2FUJI_STATUS_OK, "v3 state");
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
                    v3Session.handle, rawPath.c_str(), 0.0f, 0.0f, 1.0f, 1.0f, 256, &maskBuf) == SONY2FUJI_STATUS_UNSUPPORTED,
                "mask preview returns UNSUPPORTED for v3 session");
}

std::vector<uint8_t> renderWithIntent(Session& session, const std::string& path,
                                      bool temperature, sony2fuji_intent intent,
                                      sony2fuji_size_mode sizeMode = SONY2FUJI_SIZE_NATIVE,
                                      uint32_t targetW = 0, uint32_t targetH = 0) {
    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION;
    request.struct_size = sizeof(request);
    request.input_type = SONY2FUJI_INPUT_RAW;
    request.input_path = path.c_str();
    request.temperature = temperature ? 5200 : 6500;
    request.tint = temperature ? 3 : 0;
    request.brightness = request.contrast = request.saturation = 1;
    request.wb_mode = temperature ? SONY2FUJI_WB_TEMPERATURE : SONY2FUJI_WB_CAMERA;
    request.intent = intent;
    request.size_mode = sizeMode;
    request.target_width = targetW;
    request.target_height = targetH;
    request.output_target = SONY2FUJI_TARGET_BUFFER;
    request.output_format = SONY2FUJI_OUTPUT_RGB8;
    sony2fuji_buffer buffer{};
    requirePass(sony2fuji_process(session.handle, &request, &buffer) == SONY2FUJI_STATUS_OK, "renderWithIntent");
    const auto* bytes = static_cast<const uint8_t*>(buffer.data);
    std::vector<uint8_t> pixels(bytes, bytes + buffer.size_bytes);
    sony2fuji_release_buffer(&buffer);
    return pixels;
}

void postDemosaicCacheDecouplesCaptureSharpening(const std::string& rawPath, const std::string& rawPath2) {
    Session session;
    Json base = {
        {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
        {"edits", {
            {"exposure", {{"mode", "preview"}}},
            {"white_balance", {{"mode", "camera"}}}
        }}
    };
    requirePass(sony2fuji_apply_params(session.handle, base.dump().c_str()) == SONY2FUJI_STATUS_OK, "base v4");
    const auto onPixels = render(session, rawPath, false);
    const uint64_t d0 = session.demosaicCount();
    requirePass(d0 == 1 && session.hasWarmCaptureSharpeningCache(),
                "initial full-res v4 RAW render runs 1 demosaic and warms post-demosaic cache");

    // 1. Toggle raw_detail off and back on: 0 new demosaics.
    Json offState = base;
    offState["raw_detail"] = "off";
    requirePass(sony2fuji_apply_params(session.handle, offState.dump().c_str()) == SONY2FUJI_STATUS_OK, "off");
    const auto offPixels = render(session, rawPath, false);
    requirePass(session.demosaicCount() == d0, "toggling raw_detail off incurs 0 re-demosaics");
    requirePass(offPixels != onPixels, "raw_detail off produces unsharpened pixels");

    requirePass(sony2fuji_apply_params(session.handle, base.dump().c_str()) == SONY2FUJI_STATUS_OK, "on");
    const auto onAgain = render(session, rawPath, false);
    requirePass(session.demosaicCount() == d0, "toggling raw_detail back on incurs 0 re-demosaics");
    requirePass(onAgain == onPixels, "toggling back on matches initial render bit-for-bit");

    // 2. Sweep every Capture Sharpening v2 knob: 0 new demosaics across all adjustments.
    const std::vector<Json> variants = {
        {{"enabled", true}, {"radius_mode", "manual"}, {"radius", 1.15}, {"threshold_mode", "auto"}, {"threshold", 50.0}, {"iterations", 3}, {"anti_ringing", true}, {"corner_boost", 0.0}},
        {{"enabled", true}, {"radius_mode", "manual"}, {"radius", 1.15}, {"threshold_mode", "manual"}, {"threshold", 15.0}, {"iterations", 3}, {"anti_ringing", true}, {"corner_boost", 0.0}},
        {{"enabled", true}, {"radius_mode", "manual"}, {"radius", 1.15}, {"threshold_mode", "manual"}, {"threshold", 15.0}, {"iterations", 6}, {"anti_ringing", true}, {"corner_boost", 0.0}},
        {{"enabled", true}, {"radius_mode", "manual"}, {"radius", 1.15}, {"threshold_mode", "manual"}, {"threshold", 15.0}, {"iterations", 6}, {"anti_ringing", false}, {"corner_boost", 0.0}},
        {{"enabled", true}, {"radius_mode", "manual"}, {"radius", 1.15}, {"threshold_mode", "manual"}, {"threshold", 15.0}, {"iterations", 6}, {"anti_ringing", false}, {"corner_boost", 0.30}},
        {{"enabled", true}, {"radius_mode", "auto"}, {"radius", 0.80}, {"threshold_mode", "auto"}, {"threshold", 50.0}, {"iterations", 4}, {"anti_ringing", true}, {"corner_boost", 0.15}},
    };
    std::vector<uint8_t> lastCustomPixels;
    for (const auto& cs : variants) {
        Json st = base;
        st["edits"]["capture_sharpening"] = cs;
        requirePass(sony2fuji_apply_params(session.handle, st.dump().c_str()) == SONY2FUJI_STATUS_OK, "cs variant");
        lastCustomPixels = render(session, rawPath, false);
        requirePass(session.demosaicCount() == d0,
                    "changing capture_sharpening params incurs 0 re-demosaics: " + cs.dump());
    }
    // Cached custom render must match a fresh cold session bit-for-bit.
    {
        Session cold;
        Json st = base;
        st["edits"]["capture_sharpening"] = variants.back();
        requirePass(sony2fuji_apply_params(cold.handle, st.dump().c_str()) == SONY2FUJI_STATUS_OK, "cold apply");
        const auto coldPixels = render(cold, rawPath, false);
        requirePass(coldPixels == lastCustomPixels, "cached custom capture_sharpening matches cold session bit-for-bit");
    }

    // 3. Mask preview reuses cached post-demosaic data: 0 re-demosaics and byte-exact match with cold session.
    auto captureMask = [&](Session& s, float threshold) {
        Json st = base;
        st["edits"]["capture_sharpening"] = {
            {"enabled", true}, {"radius_mode", "manual"}, {"radius", 1.0},
            {"threshold_mode", "manual"}, {"threshold", threshold},
            {"iterations", 3}, {"anti_ringing", true}, {"corner_boost", 0.0}
        };
        requirePass(sony2fuji_apply_params(s.handle, st.dump().c_str()) == SONY2FUJI_STATUS_OK, "mask state");
        sony2fuji_buffer buf{};
        const auto t0 = std::chrono::steady_clock::now();
        requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
                        s.handle, rawPath.c_str(), 0.0f, 0.0f, 1.0f, 1.0f, 256, &buf) == SONY2FUJI_STATUS_OK,
                    "mask preview");
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const auto* bytes = static_cast<const uint8_t*>(buf.data);
        std::vector<uint8_t> out(bytes, bytes + buf.size_bytes);
        sony2fuji_release_buffer(&buf);
        return std::pair{std::move(out), ms};
    };
    const auto [warmMaskLow, warmLowMs] = captureMask(session, 10.0f);
    const auto [warmMaskHigh, warmHighMs] = captureMask(session, 85.0f);
    requirePass(session.demosaicCount() == d0, "warm mask previews incur 0 re-demosaics");
    requirePass(warmMaskLow != warmMaskHigh, "warm mask previews respond to threshold changes");
    {
        Session coldMask;
        const auto [coldLow, coldMs] = captureMask(coldMask, 10.0f);
        requirePass(coldLow == warmMaskLow, "warm mask preview matches cold mask preview byte-for-byte");
        requirePass(coldMask.demosaicCount() == 1, "first cold mask preview runs 1 demosaic");
        const auto [coldHigh, cold2Ms] = captureMask(coldMask, 85.0f);
        requirePass(coldHigh == warmMaskHigh && coldMask.demosaicCount() == 1,
                    "second mask preview on same session hits cache with 0 re-demosaics");
        std::cout << "Post-demosaic cache mask preview: cold=" << coldMs << "ms, warm="
                  << warmLowMs << "ms / " << warmHighMs << "ms / " << cold2Ms << "ms, demosaicDelta=0\n";
    }

    // 4. Changing white balance (a pre-sharpen demosaic dependency) invalidates cache and re-demosaics.
    Json tempState = base;
    tempState["edits"]["white_balance"] = {{"mode", "temperature"}, {"temperature_kelvin", 5200}, {"tint", 3}};
    requirePass(sony2fuji_apply_params(session.handle, tempState.dump().c_str()) == SONY2FUJI_STATUS_OK, "temp wb");
    (void)render(session, rawPath, true);
    const uint64_t dAfterWb = session.demosaicCount();
    requirePass(dAfterWb > d0, "changing WB invalidates post-demosaic cache and re-demosaics");

    // 5. releaseCaches() drops cached post-demosaic memory cleanly.
    requirePass(session.hasWarmCaptureSharpeningCache(), "cache is warm after WB render");
    session.releaseCaches();
    requirePass(!session.hasWarmCaptureSharpeningCache(), "releaseCaches() releases post-demosaic capture cache");

    // 6. Switching to a second RAW photo replaces cached processor cleanly.
    requirePass(sony2fuji_apply_params(session.handle, base.dump().c_str()) == SONY2FUJI_STATUS_OK, "photo2 base");
    const auto photo2Pixels = render(session, rawPath2, false);
    requirePass(photo2Pixels != onPixels && session.hasWarmCaptureSharpeningCache(),
                "switching to second RAW photo produces distinct pixels and warms new cache");
    const uint64_t dPhoto2 = session.demosaicCount();
    requirePass(sony2fuji_apply_params(session.handle, offState.dump().c_str()) == SONY2FUJI_STATUS_OK, "photo2 off");
    const auto photo2Off = render(session, rawPath2, false);
    requirePass(photo2Off != photo2Pixels && session.demosaicCount() == dPhoto2,
                "toggling raw_detail on second RAW photo incurs 0 re-demosaics");

    // 7. Also verify GPU_AUTO path keeps 0 re-demosaics on the same RAW photo when native GPU is available.
    if (rawlabtest::nativeGpuAvailable()) {
        Session gpuSession;
        sony2fuji_gpu_config gpuAuto{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpuAuto), SONY2FUJI_GPU_AUTO};
        requirePass(sony2fuji_session_set_gpu_config(gpuSession.handle, &gpuAuto) == SONY2FUJI_STATUS_OK, "GPU auto");
        requirePass(sony2fuji_apply_params(gpuSession.handle, base.dump().c_str()) == SONY2FUJI_STATUS_OK, "gpu base");
        const auto gpuOn = render(gpuSession, rawPath, false);
        const uint64_t gd0 = gpuSession.demosaicCount();
        requirePass(gd0 == 1 && gpuSession.hasWarmCaptureSharpeningCache(), "GPU_AUTO warms post-demosaic cache");
        Json customGpu = base;
        customGpu["edits"]["capture_sharpening"] = variants[4];
        requirePass(sony2fuji_apply_params(gpuSession.handle, customGpu.dump().c_str()) == SONY2FUJI_STATUS_OK, "gpu custom");
        const auto gpuCustom = render(gpuSession, rawPath, false);
        requirePass(gpuSession.demosaicCount() == gd0 && gpuCustom != gpuOn,
                    "GPU_AUTO custom capture_sharpening incurs 0 re-demosaics and alters pixels");
    }
}

void interactivePreviewCaptureSharpeningNotSkipped(const std::string& rawPath) {
    // Use exposure.mode="sensor" + interactive_preview=1 + intent=PREVIEW so pipeline's interactive
    // halfSize path is active unless guarded by our Capture Sharpening fix.
    Json sensorBase = {
        {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
        {"edits", {
            {"exposure", {{"mode", "sensor"}}},
            {"white_balance", {{"mode", "camera"}}}
        }}
    };

    // Case A: cold session with customized Capture Sharpening must NOT downgrade to halfSize.
    Session coldInteractive;
    requirePass(sony2fuji_session_set_interactive_preview(coldInteractive.handle, 1) == SONY2FUJI_STATUS_OK, "interactive on");
    Json customCs = sensorBase;
    customCs["edits"]["capture_sharpening"] = {
        {"enabled", true}, {"radius_mode", "manual"}, {"radius", 1.10},
        {"threshold_mode", "manual"}, {"threshold", 20.0},
        {"iterations", 5}, {"anti_ringing", true}, {"corner_boost", 0.25}
    };
    requirePass(sony2fuji_apply_params(coldInteractive.handle, customCs.dump().c_str()) == SONY2FUJI_STATUS_OK, "custom cs");
    const auto interactiveCustom = renderWithIntent(coldInteractive, rawPath, false, SONY2FUJI_INTENT_PREVIEW);
    sony2fuji_capture_sharpening_report_v1 report{};
    report.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    report.struct_size = sizeof(report);
    requirePass(sony2fuji_session_get_capture_sharpening_report(coldInteractive.handle, &report) == SONY2FUJI_STATUS_OK &&
                report.applied == 1u && report.iterations == 5 &&
                std::abs(report.applied_sigma - 1.10f) < 1e-4f,
                "interactive preview with customized capture_sharpening does not downgrade to halfSize");

    // Case B: warm cache + interactive preview toggling back to legacy default / off incurs 0 demosaics and applies real pixels.
    const uint64_t dWarm = coldInteractive.demosaicCount();
    requirePass(coldInteractive.hasWarmCaptureSharpeningCache(), "interactive custom render warmed post-demosaic cache");
    requirePass(sony2fuji_apply_params(coldInteractive.handle, sensorBase.dump().c_str()) == SONY2FUJI_STATUS_OK, "legacy default");
    const auto interactiveLegacyOn = renderWithIntent(coldInteractive, rawPath, false, SONY2FUJI_INTENT_PREVIEW);
    report = {};
    report.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    report.struct_size = sizeof(report);
    requirePass(sony2fuji_session_get_capture_sharpening_report(coldInteractive.handle, &report) == SONY2FUJI_STATUS_OK &&
                report.applied == 1u && coldInteractive.demosaicCount() == dWarm,
                "warm-cache interactive preview with legacy v4 default keeps full-res sharpening with 0 re-demosaics");

    Json sensorOff = sensorBase;
    sensorOff["raw_detail"] = "off";
    requirePass(sony2fuji_apply_params(coldInteractive.handle, sensorOff.dump().c_str()) == SONY2FUJI_STATUS_OK, "off interactive");
    const auto interactiveOff = renderWithIntent(coldInteractive, rawPath, false, SONY2FUJI_INTENT_PREVIEW);
    requirePass(coldInteractive.demosaicCount() == dWarm, "warm-cache interactive preview toggle off incurs 0 re-demosaics");
    requirePass(interactiveLegacyOn != interactiveOff && interactiveCustom != interactiveOff,
                "interactive preview displays real capture-sharpened pixels distinct from off");

    // M1: oversized struct_size must be rejected without writing beyond sizeof(report).
    struct GuardedReport {
        sony2fuji_capture_sharpening_report_v1 r{};
        uint64_t canary = 0xDEADBEEFCAFEBABEULL;
    } guarded{};
    guarded.r.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    guarded.r.struct_size = sizeof(sony2fuji_capture_sharpening_report_v1) + 8u;
    requirePass(sony2fuji_session_get_capture_sharpening_report(coldInteractive.handle, &guarded.r) ==
                SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "oversized report struct_size must be rejected");
    requirePass(guarded.canary == 0xDEADBEEFCAFEBABEULL, "oversized report struct_size must not corrupt caller memory");
}

void hdrReportAndMaskPreviewInvariants(const std::string& rawPath, const std::string& rawPath2) {
    Session session;
    CanonicalEditState st{};
    st.isHdr = true;
    st.schemaVersion = 19;
    st.hdr.processingVersion = 10;
    st.hdr.inputType = "raw";
    st.hdr.hasCameraDevelopment = true;
    st.hdr.cameraDevelopment.hasProcessingVersion = true;
    st.hdr.cameraDevelopment.processingVersion = ProcessingVersion::FrontEndV4;
    st.hdr.cameraDevelopment.rawDetail = true;
    st.hdr.cameraDevelopment.captureSharpening.enabled = true;
    st.hdr.cameraDevelopment.captureSharpening.radiusMode = CaptureSharpeningRadiusMode::Auto;
    st.hdr.cameraDevelopment.captureSharpening.radius = 0.80f;
    st.hdr.cameraDevelopment.captureSharpening.thresholdMode = CaptureSharpeningThresholdMode::Auto;
    st.hdr.cameraDevelopment.captureSharpening.threshold = 50.0f;
    st.hdr.cameraDevelopment.captureSharpening.iterations = 4;
    st.hdr.cameraDevelopment.captureSharpening.antiRinging = true;
    st.hdr.cameraDevelopment.captureSharpening.cornerBoost = 0.15f;
    const auto frame = tlv::encodeFullSnapshot(st);
    requirePass(sony2fuji_apply_params_binary(session.handle, frame.data(), frame.size()) == SONY2FUJI_STATUS_OK, "hdr auto apply");
    sony2fuji_hdr_decode_options_v1 decOpts{};
    decOpts.version = SONY2FUJI_HDR_VERSION;
    decOpts.struct_size = sizeof(decOpts);
    decOpts.intent = SONY2FUJI_INTENT_FINAL;
    sony2fuji_hdr_image_pair_v1 decodedPair{};
    decodedPair.version = SONY2FUJI_HDR_VERSION;
    decodedPair.struct_size = sizeof(decodedPair);
    sony2fuji_hdr_diagnostic_v1 diag{};
    diag.version = SONY2FUJI_HDR_VERSION;
    diag.struct_size = sizeof(diag);
    requirePass(sony2fuji_hdr_decode_camera_raw_committed(session.handle, rawPath.c_str(), &decOpts, &decodedPair, &diag) == SONY2FUJI_STATUS_OK,
                "hdr decode camera raw committed");

    sony2fuji_capture_sharpening_report_v1 hdrRep{};
    hdrRep.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    hdrRep.struct_size = sizeof(hdrRep);
    requirePass(sony2fuji_session_get_capture_sharpening_report(session.handle, &hdrRep) == SONY2FUJI_STATUS_OK &&
                hdrRep.applied == 1u && hdrRep.iterations == 4 && hdrRep.estimated_auto_sigma > 0.0f,
                "H8: Camera RAW HDR decode populates session capture sharpening report");

    sony2fuji_hdr_render_options_v1 renOpts{};
    renOpts.version = SONY2FUJI_HDR_VERSION;
    renOpts.struct_size = sizeof(renOpts);
    renOpts.intent = SONY2FUJI_INTENT_PREVIEW;
    renOpts.long_edge = 128;
    sony2fuji_hdr_image_pair_v1 renderedPair{};
    renderedPair.version = SONY2FUJI_HDR_VERSION;
    renderedPair.struct_size = sizeof(renderedPair);
    requirePass(sony2fuji_hdr_render_committed(session.handle, &decodedPair, &renOpts, &renderedPair, &diag) == SONY2FUJI_STATUS_OK,
                "hdr render committed");
    hdrRep = {};
    hdrRep.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    hdrRep.struct_size = sizeof(hdrRep);
    requirePass(sony2fuji_session_get_capture_sharpening_report(session.handle, &hdrRep) == SONY2FUJI_STATUS_OK &&
                hdrRep.applied == 1u && hdrRep.iterations == 4 && hdrRep.estimated_auto_sigma > 0.0f,
                "H8: Camera RAW HDR render preserves capture sharpening report on cached pair");
    sony2fuji_hdr_release_pair(&renderedPair);
    sony2fuji_hdr_release_pair(&decodedPair);

    // H4: HDR mask preview photo-switch replaces cached processor instead of leaking Photo A and re-demosaicing Photo B.
    sony2fuji_buffer maskBuf{};
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
        session.handle, rawPath.c_str(), 0.0f, 0.0f, 1.0f, 1.0f, 64u, &maskBuf) == SONY2FUJI_STATUS_OK, "hdr mask photo A");
    sony2fuji_release_buffer(&maskBuf);
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
        session.handle, rawPath2.c_str(), 0.0f, 0.0f, 1.0f, 1.0f, 64u, &maskBuf) == SONY2FUJI_STATUS_OK, "hdr mask photo B #1");
    sony2fuji_release_buffer(&maskBuf);
    const uint64_t demosaicsAfterB1 = session.demosaicCount();
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
        session.handle, rawPath2.c_str(), 0.0f, 0.0f, 1.0f, 1.0f, 64u, &maskBuf) == SONY2FUJI_STATUS_OK, "hdr mask photo B #2");
    sony2fuji_release_buffer(&maskBuf);
    requirePass(session.demosaicCount() == demosaicsAfterB1,
                "H4: HDR mask preview caches Photo B after switching from Photo A");

    // H4: HDR AI denoise rejects capture sharpening mask preview with UNSUPPORTED.
    st.hdr.cameraDevelopment.useAi = true;
    const auto aiFrame = tlv::encodeFullSnapshot(st);
    requirePass(sony2fuji_apply_params_binary(session.handle, aiFrame.data(), aiFrame.size()) == SONY2FUJI_STATUS_OK, "hdr ai apply");
    requirePass(sony2fuji_session_render_capture_sharpening_mask_preview(
        session.handle, rawPath2.c_str(), 0.0f, 0.0f, 1.0f, 1.0f, 64u, &maskBuf) == SONY2FUJI_STATUS_UNSUPPORTED,
        "H4: HDR AI denoise must reject capture sharpening mask preview");
}

}

int main() {
    try {
        fileRecipes();
        binaryFrames();
        captureSharpeningV27Recipes();
        captureSharpeningBinaryFrames();
        namespace q = rawlab::quality;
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
        const auto path2 = dir.path / "texture2.dng";
        const auto scene2 = q::noisyCfaScene(q::detail::naturalTexture(), 4242);
        q::writeCfaDng(path2, q::mosaicRggb(scene2, q::kAsShotNeutral), scene2.width, scene2.height);
        const auto pngPath = dir.path / "raster.png";
        ImageData rasterImg(16, 16);
        requirePass(ImageEncoder::savePNG(rasterImg, pngPath.u8string()) == ErrorCode::Success, "write raster png");
        sessionToggle(path.u8string());
        hdrSessionAndRoiToggle(path.u8string());
        captureSharpeningSessionReportAndMaskPreview(path.u8string(), pngPath.u8string());
        postDemosaicCacheDecouplesCaptureSharpening(path.u8string(), path2.u8string());
        interactivePreviewCaptureSharpeningNotSkipped(path.u8string());
        hdrReportAndMaskPreviewInvariants(path.u8string(), path2.u8string());
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
    std::cout << "PASS: raw_detail recipe, binary and session contract\n";
    return 0;
}
