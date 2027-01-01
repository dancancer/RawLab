#include "sony2fuji/auto_adjust.h"
#include "sony2fuji/ffi/sony2fuji_auto_adjust.h"

#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

struct SessionGuard {
    sony2fuji_session* session = nullptr;
    SessionGuard() {
        assert(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK);
        assert(session != nullptr);
    }
    ~SessionGuard() { sony2fuji_session_destroy(session); }
};

struct BufferGuard {
    sony2fuji_buffer buf{};
    ~BufferGuard() { sony2fuji_release_buffer(&buf); }
};

sony2fuji_request makeBaseRequest() {
    sony2fuji_request req{};
    req.version = SONY2FUJI_REQUEST_VERSION;
    req.struct_size = sizeof(sony2fuji_request);
    req.input_type = SONY2FUJI_INPUT_RAW;
    req.lut_strength = 1.0f;
    req.wb_mode = SONY2FUJI_WB_CAMERA;
    req.wb_mul[0] = req.wb_mul[1] = req.wb_mul[2] = req.wb_mul[3] = 1.0f;
    req.brightness = 1.0f;
    req.contrast = 1.0f;
    req.saturation = 1.0f;
    req.temperature = 6500.0f;
    req.output_target = SONY2FUJI_TARGET_BUFFER;
    req.output_format = SONY2FUJI_OUTPUT_RGBA8;
    req.jpeg_quality = 92u;
    req.size_mode = SONY2FUJI_SIZE_NATIVE;
    req.intent = SONY2FUJI_INTENT_FINAL;
    return req;
}

sony2fuji_render_options_v1 makeBaseOptions() {
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(sony2fuji_render_options_v1);
    opts.input_type = SONY2FUJI_INPUT_RAW;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.jpeg_quality = 95u;
    opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    opts.intent = SONY2FUJI_INTENT_FINAL;
    return opts;
}

sony2fuji_auto_adjust_result_v1 makeResult() {
    sony2fuji_auto_adjust_result_v1 res{};
    res.version = SONY2FUJI_AUTO_ADJUST_RESULT_VERSION;
    res.struct_size = sizeof(sony2fuji_auto_adjust_result_v1);
    return res;
}

std::string startingRecipeJson(int processingVersion, bool raster, bool normalX3f = false) {
    std::string json = "{\"schema_version\":";
    json += raster ? "24" : "29";
    json += ",\"processing\":{\"family\":\"rawlab\",\"version\":";
    json += std::to_string(processingVersion);
    json += ",\"quality\":\"standard\"},\"input\":{\"type\":\"";
    json += raster ? "raster" : "raw";
    json += "\"},\"edits\":{\"exposure\":{\"mode\":\"";
    json += raster ? "sensor" : "preview_display";
    json += "\"}}";
    if (normalX3f && !raster) {
        json += ",\"x3f_mode\":\"normal-v1\"";
    }
    json += "}";
    return json;
}

std::string heavilyEditedJson(int processingVersion, bool raster) {
    std::string json = "{\"schema_version\":";
    json += raster ? "24" : "29";
    json += ",\"processing\":{\"family\":\"rawlab\",\"version\":";
    json += std::to_string(processingVersion);
    json += ",\"quality\":\"standard\"}";
    if (!raster) {
        json += ",\"raw_detail\":\"off\"";
    }
    json += ",\"input\":{\"type\":\"";
    json += raster ? "raster" : "raw";
    json += "\"},\"edits\":{\"exposure\":{\"mode\":\"";
    json += raster ? "sensor" : "preview_display";
    json += "\",\"ev\":2.35}";
    json += ",\"white_balance\":{\"mode\":\"";
    json += raster ? "relative\",\"relative_temperature\":4100,\"relative_tint\":-42}"
                   : "temperature\",\"temperature_kelvin\":3400,\"tint\":-38}";
    json += ",\"tone\":{\"contrast\":1.48,\"saturation\":1.35,\"highlights\":0.65,\"shadows\":-0.55,"
            "\"black_point\":-0.35,\"white_point\":0.40}";
    json += ",\"color\":{\"vibrance\":0.45}";
    if (!raster) {
        json += ",\"denoise\":{\"raw_level\":2}";
    }
    json += "}}";
    return json;
}

std::vector<uint8_t> makeDarkGreenDisplayRgb(uint32_t w, uint32_t h) {
    std::vector<uint8_t> rgb(size_t(w) * h * 3u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float fx = float(x) / float(w - 1);
            const float base = 0.03f + 0.22f * fx;
            const size_t i = (size_t(y) * w + x) * 3u;
            rgb[i + 0] = static_cast<uint8_t>(std::lround(std::min(1.0f, base * 0.90f) * 255.0f));
            rgb[i + 1] = static_cast<uint8_t>(std::lround(std::min(1.0f, base * 1.12f) * 255.0f));
            rgb[i + 2] = static_cast<uint8_t>(std::lround(std::min(1.0f, base * 0.90f) * 255.0f));
        }
    }
    return rgb;
}

const char* wbModeName(sony2fuji_auto_adjust_white_balance wb) {
    switch (wb) {
        case SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE: return "unavailable";
        case SONY2FUJI_AUTO_ADJUST_WB_AS_SHOT: return "as_shot";
        case SONY2FUJI_AUTO_ADJUST_WB_TEMPERATURE: return "temperature";
        case SONY2FUJI_AUTO_ADJUST_WB_RELATIVE: return "relative";
    }
    return "unknown";
}

bool parseSceneFlag(const char* name, sony2fuji_auto_adjust_scene& out) {
    if (!name || !std::strcmp(name, "auto")) { out = SONY2FUJI_AUTO_ADJUST_SCENE_AUTO; return true; }
    if (!std::strcmp(name, "night")) { out = SONY2FUJI_AUTO_ADJUST_SCENE_NIGHT; return true; }
    if (!std::strcmp(name, "sunset")) { out = SONY2FUJI_AUTO_ADJUST_SCENE_SUNSET; return true; }
    if (!std::strcmp(name, "silhouette")) { out = SONY2FUJI_AUTO_ADJUST_SCENE_SILHOUETTE; return true; }
    if (!std::strcmp(name, "snow")) { out = SONY2FUJI_AUTO_ADJUST_SCENE_SNOW; return true; }
    if (!std::strcmp(name, "stage")) { out = SONY2FUJI_AUTO_ADJUST_SCENE_STAGE; return true; }
    if (!std::strcmp(name, "high_key")) { out = SONY2FUJI_AUTO_ADJUST_SCENE_HIGH_KEY; return true; }
    if (!std::strcmp(name, "low_key")) { out = SONY2FUJI_AUTO_ADJUST_SCENE_LOW_KEY; return true; }
    if (!std::strcmp(name, "backlit")) { out = SONY2FUJI_AUTO_ADJUST_SCENE_BACKLIT; return true; }
    return false;
}

void assertMatchesCppReport(const sony2fuji_auto_adjust_result_v1& cRes, const sony2fuji::AutoAdjustReport& cppRep) {
    assert(cRes.version == SONY2FUJI_AUTO_ADJUST_RESULT_VERSION);
    assert(cRes.struct_size == sizeof(sony2fuji_auto_adjust_result_v1));
    assert(cRes.exposure_ev == cppRep.exposureEv);
    assert(static_cast<int>(cRes.white_balance) == static_cast<int>(cppRep.whiteBalance));
    assert(cRes.temperature == cppRep.temperature);
    assert(cRes.tint == cppRep.tint);
    assert(cRes.as_shot_temperature == cppRep.asShotTemperature);
    assert(cRes.as_shot_tint == cppRep.asShotTint);
    assert(cRes.contrast == cppRep.contrast);
    assert(cRes.highlights == cppRep.highlights);
    assert(cRes.shadows == cppRep.shadows);
    assert(cRes.black_point == cppRep.blackPoint);
    assert(cRes.white_point == cppRep.whitePoint);
    assert(cRes.vibrance == cppRep.vibrance);
}

void testInvalidArguments() {
    SessionGuard guard;
    auto opts = makeBaseOptions();
    const auto v5 = startingRecipeJson(5, true);

    auto makeDirtyResult = []() {
        auto res = makeResult();
        res.exposure_ev = 2.5f;
        res.white_balance = SONY2FUJI_AUTO_ADJUST_WB_TEMPERATURE;
        res.temperature = 3200.0f;
        res.tint = -25.0f;
        res.contrast = 0.25f;
        res.highlights = -0.6f;
        res.shadows = 0.4f;
        res.black_point = -0.2f;
        res.white_point = 0.2f;
        res.vibrance = 0.35f;
        return res;
    };
    auto assertCleared = [](const sony2fuji_auto_adjust_result_v1& res, uint32_t expectedSize) {
        assert(res.version == SONY2FUJI_AUTO_ADJUST_RESULT_VERSION);
        assert(res.struct_size == expectedSize);
        assert(res.exposure_ev == 0.0f);
        assert(res.white_balance == SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE);
        assert(res.temperature == 6500.0f);
        assert(res.tint == 0.0f);
        assert(res.as_shot_temperature == 0.0f);
        assert(res.as_shot_tint == 0.0f);
        assert(res.contrast == 0.0f);
        assert(res.highlights == 0.0f);
        assert(res.shadows == 0.0f);
        assert(res.black_point == 0.0f);
        assert(res.white_point == 0.0f);
        assert(res.vibrance == 0.0f);
    };

    // 每条参数校验失败路径在 out_result 版本和大小合法时都必须清零输出，不留旧值。
    auto res = makeDirtyResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               nullptr, &opts, v5.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assertCleared(res, sizeof(res));

    res = makeDirtyResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, nullptr, v5.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assertCleared(res, sizeof(res));

    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &opts, v5.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, nullptr) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);

    auto badVersion = makeResult();
    badVersion.version = 99u;
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &opts, v5.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &badVersion) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);

    auto badSize = makeResult();
    badSize.struct_size = sizeof(sony2fuji_auto_adjust_result_v1) - 4u;
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &opts, v5.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &badSize) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);

    auto badScene = static_cast<sony2fuji_auto_adjust_scene>(99);
    res = makeDirtyResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &opts, v5.c_str(), badScene, &res) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assertCleared(res, sizeof(res));

    // struct_size 大于 sizeof(*out_result) 时只能清 sizeof(*out_result)，绝不越界写坏后续内存。
    struct PaddedResult {
        sony2fuji_auto_adjust_result_v1 res;
        uint64_t canary;
    };
    PaddedResult padded{};
    padded.res = makeDirtyResult();
    padded.res.struct_size = sizeof(PaddedResult);
    padded.canary = 0xDEADBEEFCAFEBABEULL;
    assert(sony2fuji_session_estimate_auto_adjust_json(
               nullptr, &opts, v5.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &padded.res) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assertCleared(padded.res, sizeof(PaddedResult));
    assert(padded.canary == 0xDEADBEEFCAFEBABEULL);

    // 空字符串或非法 JSON 必须返回 INVALID_ARGUMENT 且清零输出。
    constexpr uint32_t w = 32, h = 24;
    std::vector<uint8_t> pixels(size_t(w) * h * 3u, 64u);
    auto dispOpts = makeBaseOptions();
    dispOpts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    dispOpts.input_pixels = pixels.data();
    dispOpts.input_width = w;
    dispOpts.input_height = h;
    dispOpts.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    dispOpts.input_color_space = SONY2FUJI_COLOR_SRGB;
    res = makeDirtyResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &dispOpts, "", SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assertCleared(res, sizeof(res));
    res = makeDirtyResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &dispOpts, "{not-valid-json", SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assertCleared(res, sizeof(res));
}

void testUnsupportedVersionsHdrLegacyX3fAndBlackFrame() {
    SessionGuard guard;
    constexpr uint32_t w = 64, h = 48;
    std::vector<uint8_t> pixels(size_t(w) * h * 3u, 64u);
    auto opts = makeBaseOptions();
    opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    opts.input_pixels = pixels.data();
    opts.input_width = w;
    opts.input_height = h;
    opts.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.input_is_linear = 0;

    // 处理版本 v1 和 v2 不支持自动调整（无论直接传 JSON 还是沿用会话已提交状态）。
    for (int ver : {1, 2}) {
        const auto recipe = startingRecipeJson(ver, true);
        auto res = makeResult();
        res.exposure_ev = 1.25f;
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   guard.session, &opts, recipe.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
               SONY2FUJI_STATUS_UNSUPPORTED);
        assert(res.exposure_ev == 0.0f);
        assert(res.white_balance == SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE);

        assert(sony2fuji_apply_params_json(guard.session, recipe.c_str()) == SONY2FUJI_STATUS_OK);
        res = makeResult();
        res.exposure_ev = 1.25f;
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   guard.session, &opts, nullptr, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
               SONY2FUJI_STATUS_UNSUPPORTED);
        assert(res.exposure_ev == 0.0f);
    }

    // HDR 编辑状态返回 UNSUPPORTED。
    const char* hdrJson = "{\"input\":{\"type\":\"hdr_raster\"},\"edits\":{\"exposure\":{\"ev\":0.25}}}";
    auto res = makeResult();
    res.contrast = 0.2f;
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &opts, hdrJson, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_UNSUPPORTED);
    assert(res.contrast == 0.0f);

    // 旧版（伪红外）X3F 返回 UNSUPPORTED。
    {
        const auto x3fPath = std::filesystem::temp_directory_path() / "rawlab_auto_adjust_legacy_x3f_test.x3f";
        {
            std::ofstream out(x3fPath, std::ios::binary);
            out.write("FOVb\0\0\0\0", 8);
        }
        const std::string x3fUtf8 = x3fPath.u8string();
        auto x3fOpts = makeBaseOptions();
        x3fOpts.input_type = SONY2FUJI_INPUT_RAW;
        x3fOpts.input_path = x3fUtf8.c_str();
        const auto legacyX3fJson = startingRecipeJson(5, false, false);
        res = makeResult();
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   guard.session, &x3fOpts, legacyX3fJson.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
               SONY2FUJI_STATUS_UNSUPPORTED);
        std::error_code ec;
        std::filesystem::remove(x3fPath, ec);
    }

    // 不支持的输入类型（线性 BUFFER）返回 UNSUPPORTED。
    const auto v5 = startingRecipeJson(5, true);
    auto bufOpts = opts;
    bufOpts.input_type = SONY2FUJI_INPUT_BUFFER;
    res = makeResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &bufOpts, v5.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_UNSUPPORTED);

    // 全黑图无测光信息，返回 UNSUPPORTED。
    std::vector<uint8_t> black(size_t(w) * h * 3u, 0u);
    auto blackOpts = opts;
    blackOpts.input_pixels = black.data();
    res = makeResult();
    res.highlights = -0.3f;
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &blackOpts, v5.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_UNSUPPORTED);
    assert(res.highlights == 0.0f);
}

void testDisplayBufferMatchesCppDirtyStateAndSessionIsolation() {
    SessionGuard guard;
    const auto v5Clean = startingRecipeJson(5, true);
    const auto v5Dirty = heavilyEditedJson(5, true);

    constexpr uint32_t w = 160, h = 120;
    const auto rgb = makeDarkGreenDisplayRgb(w, h);

    auto opts = makeBaseOptions();
    opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    opts.input_pixels = rgb.data();
    opts.input_width = w;
    opts.input_height = h;
    opts.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.input_is_linear = 0;

    // 1. 直接传带大量滑杆修改的 edit_state_json，结果与干净中性起点逐位一致。
    auto cResClean = makeResult();
    auto cResDirty = makeResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &opts, v5Clean.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cResClean) ==
           SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &opts, v5Dirty.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cResDirty) ==
           SONY2FUJI_STATUS_OK);
    assert(std::memcmp(&cResClean, &cResDirty, sizeof(cResClean)) == 0);
    assert(cResClean.white_balance == SONY2FUJI_AUTO_ADJUST_WB_RELATIVE);
    assert(cResClean.exposure_ev > 0.0f);
    assert(cResClean.tint > 0.0f);

    // 2. 与内部 C++ 接口一致，舞台提示抑制白平衡与提亮。
    {
        SessionGuard cppGuard;
        assert(sony2fuji_apply_params(cppGuard.session, v5Clean.c_str()) == SONY2FUJI_STATUS_OK);
        auto req = makeBaseRequest();
        req.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        req.input_pixels = rgb.data();
        req.input_width = w;
        req.input_height = h;
        req.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
        req.input_color_space = SONY2FUJI_COLOR_SRGB;
        req.input_is_linear = 0;
        sony2fuji::AutoAdjustReport cppRep{};
        assert(sony2fuji::sessionEstimateAutoAdjust(cppGuard.session, &req, sony2fuji::AutoAdjustScene::Auto, cppRep) ==
               SONY2FUJI_STATUS_OK);
        assertMatchesCppReport(cResClean, cppRep);

        auto stageRes = makeResult();
        sony2fuji::AutoAdjustReport stageCpp{};
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   guard.session, &opts, v5Dirty.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_STAGE, &stageRes) ==
               SONY2FUJI_STATUS_OK);
        assert(sony2fuji::sessionEstimateAutoAdjust(cppGuard.session, &req, sony2fuji::AutoAdjustScene::Stage, stageCpp) ==
               SONY2FUJI_STATUS_OK);
        assertMatchesCppReport(stageRes, stageCpp);
        assert(stageRes.tint == 0.0f && stageRes.temperature == 6500.0f);
    }

    // 3. 不修改会话里已提交的编辑参数：提交重度编辑后先渲染一帧，跑自动调整后再渲染，像素完全不变。
    assert(sony2fuji_apply_params_json(guard.session, v5Dirty.c_str()) == SONY2FUJI_STATUS_OK);
    BufferGuard beforeRender;
    BufferGuard afterRender;
    assert(sony2fuji_session_render_committed(guard.session, &opts, &beforeRender.buf, nullptr) == SONY2FUJI_STATUS_OK);
    const auto v3Clean = startingRecipeJson(3, true);
    auto v3Res = makeResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &opts, v3Clean.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &v3Res) ==
           SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_render_committed(guard.session, &opts, &afterRender.buf, nullptr) == SONY2FUJI_STATUS_OK);
    assert(beforeRender.buf.size_bytes == afterRender.buf.size_bytes && beforeRender.buf.size_bytes > 0);
    assert(std::memcmp(beforeRender.buf.data, afterRender.buf.data, beforeRender.buf.size_bytes) == 0);

    // 4. 支持会话取消回调。
    int cancelFlag = 1;
    assert(sony2fuji_session_set_cancellation_callback(
               guard.session,
               [](void* ctx) -> int32_t { return *static_cast<int*>(ctx); },
               &cancelFlag) == SONY2FUJI_STATUS_OK);
    auto cancelledRes = makeResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &opts, v5Clean.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cancelledRes) ==
           SONY2FUJI_STATUS_CANCELLED);
    assert(sony2fuji_session_set_cancellation_callback(guard.session, nullptr, nullptr) == SONY2FUJI_STATUS_OK);
}

void testFixturesMatchCppAndDirtyRawState(const std::string& fixturesDir) {
    SessionGuard guard;
    // 1. 栅格 PNG 固件
    {
        const std::string pngPath = fixturesDir + "/golden-raster.png";
        BufferGuard decoded;
        assert(sony2fuji_load_display_image(pngPath.c_str(), &decoded.buf) == SONY2FUJI_STATUS_OK);
        const auto v5Clean = startingRecipeJson(5, true);
        const auto v5Dirty = heavilyEditedJson(5, true);
        auto opts = makeBaseOptions();
        opts.input_path = pngPath.c_str();
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_pixels = decoded.buf.data;
        opts.input_width = decoded.buf.width;
        opts.input_height = decoded.buf.height;
        opts.input_pixel_format = decoded.buf.pixel_format;
        opts.input_color_space = SONY2FUJI_COLOR_SRGB;
        opts.input_is_linear = 0;

        auto cRes = makeResult();
        auto cResDirty = makeResult();
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   guard.session, &opts, v5Clean.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cRes) ==
               SONY2FUJI_STATUS_OK);
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   guard.session, &opts, v5Dirty.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cResDirty) ==
               SONY2FUJI_STATUS_OK);
        assert(std::memcmp(&cRes, &cResDirty, sizeof(cRes)) == 0);

        SessionGuard cppGuard;
        assert(sony2fuji_apply_params(cppGuard.session, v5Clean.c_str()) == SONY2FUJI_STATUS_OK);
        auto req = makeBaseRequest();
        req.input_path = pngPath.c_str();
        req.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        req.input_pixels = decoded.buf.data;
        req.input_width = decoded.buf.width;
        req.input_height = decoded.buf.height;
        req.input_pixel_format = decoded.buf.pixel_format;
        req.input_color_space = SONY2FUJI_COLOR_SRGB;
        req.input_is_linear = 0;
        sony2fuji::AutoAdjustReport cppRep{};
        assert(sony2fuji::sessionEstimateAutoAdjust(cppGuard.session, &req, sony2fuji::AutoAdjustScene::Auto, cppRep) ==
               SONY2FUJI_STATUS_OK);
        assertMatchesCppReport(cRes, cppRep);
        assert(cRes.white_balance == SONY2FUJI_AUTO_ADJUST_WB_RELATIVE);
    }

    // 2. RAW DNG 固件：重度滑杆编辑不影响估算结果，且与 C++ 接口逐位一致。
    for (const char* name : {"bayer-demosaic.dng", "linear-uncompressed.dng"}) {
        const std::string dngPath = fixturesDir + "/" + name;
        const auto v5Clean = startingRecipeJson(5, false);
        const auto v5Dirty = heavilyEditedJson(5, false);
        auto opts = makeBaseOptions();
        opts.input_path = dngPath.c_str();
        opts.input_type = SONY2FUJI_INPUT_RAW;

        auto cResClean = makeResult();
        auto cResDirty = makeResult();
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   guard.session, &opts, v5Clean.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cResClean) ==
               SONY2FUJI_STATUS_OK);
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   guard.session, &opts, v5Dirty.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cResDirty) ==
               SONY2FUJI_STATUS_OK);
        assert(std::memcmp(&cResClean, &cResDirty, sizeof(cResClean)) == 0);

        SessionGuard cppGuard;
        assert(sony2fuji_apply_params(cppGuard.session, v5Clean.c_str()) == SONY2FUJI_STATUS_OK);
        auto req = makeBaseRequest();
        req.input_path = dngPath.c_str();
        req.input_type = SONY2FUJI_INPUT_RAW;
        sony2fuji::AutoAdjustReport cppRep{};
        assert(sony2fuji::sessionEstimateAutoAdjust(cppGuard.session, &req, sony2fuji::AutoAdjustScene::Auto, cppRep) ==
               SONY2FUJI_STATUS_OK);
        assertMatchesCppReport(cResClean, cppRep);
        if (cResClean.as_shot_temperature <= 0.0f) {
            assert(cResClean.white_balance == SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE);
        }
    }

    // 3. 编辑 JSON 带 AI 降噪字段时，自动调整照常忽略 AI 降噪并与干净起点逐位一致。
    {
        const std::string dngPath = fixturesDir + "/bayer-demosaic.dng";
        const auto cleanJson = startingRecipeJson(5, false);
        const std::string aiEditJson =
            "{\"schema_version\":29,\"processing\":{\"family\":\"rawlab\",\"version\":5,\"quality\":\"standard\"},"
            "\"input\":{\"type\":\"raw\"},\"ai_denoise_blend\":0.75,\"ai_denoise_mode\":\"quality\","
            "\"edits\":{\"exposure\":{\"mode\":\"preview_display\"},\"denoise\":{\"raw_level\":0,\"chroma_mode\":0}}}";

        auto opts = makeBaseOptions();
        opts.input_path = dngPath.c_str();
        opts.input_type = SONY2FUJI_INPUT_RAW;

        SessionGuard baselineGuard;
        auto baselineRes = makeResult();
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   baselineGuard.session, &opts, cleanJson.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &baselineRes) ==
               SONY2FUJI_STATUS_OK);

        SessionGuard aiJsonGuard;
        auto aiRes = makeResult();
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   aiJsonGuard.session, &opts, aiEditJson.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &aiRes) ==
               SONY2FUJI_STATUS_OK);
        assert(std::memcmp(&aiRes, &baselineRes, sizeof(aiRes)) == 0);
    }
}

// 验证“打开照片 → 按自动 → 再改曝光”不冲掉预览 RAW 缓存：
// 1) v5 默认捕获锐化 v2 预览下，隔离解码后预览缓存仍在，改曝光直接命中缓存（总解码 <= 打开 + 1）；
// 2) 已命中相同键的预览缓存下，自动调整和改曝光全程不再额外解码（总解码 == 打开次数）。
void testRawPreviewCachePreservedAcrossAutoAdjust(const std::string& fixturesDir) {
    const std::string dngPath = fixturesDir + "/bayer-demosaic.dng";
    const auto coldBaselineJson = startingRecipeJson(5, false);
    auto autoOpts = makeBaseOptions();
    autoOpts.input_path = dngPath.c_str();
    autoOpts.input_type = SONY2FUJI_INPUT_RAW;

    SessionGuard coldGuard;
    auto coldRes = makeResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               coldGuard.session, &autoOpts, coldBaselineJson.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &coldRes) ==
           SONY2FUJI_STATUS_OK);

    // 1. 模拟 Mac v5 默认打开 RAW（开启捕获锐化 v2）：打开 -> 自动 -> 改曝光，总解码 <= 打开 + 1。
    {
        SessionGuard sessionGuard;
        const std::string openJson =
            "{\"schema_version\":29,\"processing\":{\"family\":\"rawlab\",\"version\":5,\"quality\":\"standard\"},"
            "\"input\":{\"type\":\"raw\"},\"edits\":{\"exposure\":{\"mode\":\"preview_display\"},"
            "\"capture_sharpening\":{\"enabled\":true,\"radius_mode\":\"auto\",\"radius\":0.8}}}";
        const std::string exposureEditedJson =
            "{\"schema_version\":29,\"processing\":{\"family\":\"rawlab\",\"version\":5,\"quality\":\"standard\"},"
            "\"input\":{\"type\":\"raw\"},\"edits\":{\"exposure\":{\"mode\":\"preview_display\",\"ev\":0.65},"
            "\"capture_sharpening\":{\"enabled\":true,\"radius_mode\":\"auto\",\"radius\":0.8}}}";

        auto previewOpts = makeBaseOptions();
        previewOpts.input_path = dngPath.c_str();
        previewOpts.input_type = SONY2FUJI_INPUT_RAW;
        previewOpts.intent = SONY2FUJI_INTENT_PREVIEW;
        previewOpts.preview_long_edge = 1200;

        assert(sony2fuji_apply_params_json(sessionGuard.session, openJson.c_str()) == SONY2FUJI_STATUS_OK);
        BufferGuard openBuf;
        assert(sony2fuji_session_render_committed(sessionGuard.session, &previewOpts, &openBuf.buf, nullptr) ==
               SONY2FUJI_STATUS_OK);
        const uint64_t openDecodes = sony2fuji_session_get_raw_decode_count(sessionGuard.session);
        assert(openDecodes == 1);

        auto warmRes = makeResult();
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   sessionGuard.session, &autoOpts, openJson.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &warmRes) ==
               SONY2FUJI_STATUS_OK);
        assert(std::memcmp(&warmRes, &coldRes, sizeof(warmRes)) == 0);

        assert(sony2fuji_apply_params_json(sessionGuard.session, exposureEditedJson.c_str()) == SONY2FUJI_STATUS_OK);
        BufferGuard afterBuf;
        assert(sony2fuji_session_render_committed(sessionGuard.session, &previewOpts, &afterBuf.buf, nullptr) ==
               SONY2FUJI_STATUS_OK);
        const uint64_t finalDecodes = sony2fuji_session_get_raw_decode_count(sessionGuard.session);
        assert(finalDecodes <= openDecodes + 1);
    }

    // 2. 预览与自动调整键完全一致时，自动调整与后续改曝光全程零额外解码。
    {
        SessionGuard sessionGuard;
        const std::string openJson = startingRecipeJson(5, false);
        const std::string exposureEditedJson =
            "{\"schema_version\":29,\"processing\":{\"family\":\"rawlab\",\"version\":5,\"quality\":\"standard\"},"
            "\"input\":{\"type\":\"raw\"},\"edits\":{\"exposure\":{\"mode\":\"preview_display\",\"ev\":0.65}}}";

        auto previewOpts = makeBaseOptions();
        previewOpts.input_path = dngPath.c_str();
        previewOpts.input_type = SONY2FUJI_INPUT_RAW;
        previewOpts.intent = SONY2FUJI_INTENT_PREVIEW;
        previewOpts.preview_long_edge = 1200;

        assert(sony2fuji_apply_params_json(sessionGuard.session, openJson.c_str()) == SONY2FUJI_STATUS_OK);
        BufferGuard openBuf;
        assert(sony2fuji_session_render_committed(sessionGuard.session, &previewOpts, &openBuf.buf, nullptr) ==
               SONY2FUJI_STATUS_OK);
        const uint64_t openDecodes = sony2fuji_session_get_raw_decode_count(sessionGuard.session);
        assert(openDecodes == 1);

        auto warmRes = makeResult();
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   sessionGuard.session, &autoOpts, openJson.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &warmRes) ==
               SONY2FUJI_STATUS_OK);
        assert(std::memcmp(&warmRes, &coldRes, sizeof(warmRes)) == 0);
        assert(sony2fuji_session_get_raw_decode_count(sessionGuard.session) == openDecodes);

        assert(sony2fuji_apply_params_json(sessionGuard.session, exposureEditedJson.c_str()) == SONY2FUJI_STATUS_OK);
        BufferGuard afterBuf;
        assert(sony2fuji_session_render_committed(sessionGuard.session, &previewOpts, &afterBuf.buf, nullptr) ==
               SONY2FUJI_STATUS_OK);
        assert(sony2fuji_session_get_raw_decode_count(sessionGuard.session) == openDecodes);
    }
}

// 单独的 AI 降噪开启回归用例：默认无 AI 构建时返回 77 显式标记 SKIP，不再静默跳过。
int testAiDenoiseEnabledWithoutModel(const std::string& fixturesDir) {
    if (!sony2fuji_ai_available()) {
        std::puts("SKIP auto_adjust_abi_ai: built without SONY2FUJI_ENABLE_AI_DENOISE");
        return 77;
    }

    const std::string dngPath = fixturesDir + "/bayer-demosaic.dng";
    const auto cleanJson = startingRecipeJson(5, false);
    const std::string aiEditJson =
        "{\"schema_version\":29,\"processing\":{\"family\":\"rawlab\",\"version\":5,\"quality\":\"standard\"},"
        "\"input\":{\"type\":\"raw\"},\"ai_denoise_blend\":0.75,\"ai_denoise_mode\":\"quality\","
        "\"edits\":{\"exposure\":{\"mode\":\"preview_display\"},\"denoise\":{\"raw_level\":0,\"chroma_mode\":0}}}";

    auto opts = makeBaseOptions();
    opts.input_path = dngPath.c_str();
    opts.input_type = SONY2FUJI_INPUT_RAW;

    SessionGuard baselineGuard;
    auto baselineRes = makeResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               baselineGuard.session, &opts, cleanJson.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &baselineRes) ==
           SONY2FUJI_STATUS_OK);

    SessionGuard aiGuard;
    const auto emptyRoot = std::filesystem::temp_directory_path() / "rawlab_auto_adjust_no_ai_model";
    const auto modelDir = emptyRoot / "models";
    const auto cacheDir = emptyRoot / "cache";
    std::error_code ec;
    std::filesystem::remove_all(emptyRoot, ec);
    std::filesystem::create_directories(modelDir, ec);
    std::filesystem::create_directories(cacheDir, ec);
    const std::string modelDirUtf8 = modelDir.u8string();
    const std::string cacheDirUtf8 = cacheDir.u8string();

    sony2fuji_ai_denoise_config aiCfg{};
    aiCfg.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION;
    aiCfg.struct_size = sizeof(aiCfg);
    aiCfg.enabled = 1;
    aiCfg.backend = SONY2FUJI_AI_AUTO;
    aiCfg.model_directory = modelDirUtf8.c_str();
    aiCfg.cache_directory = cacheDirUtf8.c_str();
    assert(sony2fuji_session_set_ai_denoise(aiGuard.session, &aiCfg) == SONY2FUJI_STATUS_OK);

    auto aiRes = makeResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               aiGuard.session, &opts, aiEditJson.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &aiRes) ==
           SONY2FUJI_STATUS_OK);
    assert(std::memcmp(&aiRes, &baselineRes, sizeof(aiRes)) == 0);
    std::filesystem::remove_all(emptyRoot, ec);
    std::puts("auto adjust abi AI-denoise-enabled tests passed");
    return 0;
}

int dumpJsonMode(const char* imagePath, const char* sceneName) {
    sony2fuji_auto_adjust_scene scene = SONY2FUJI_AUTO_ADJUST_SCENE_AUTO;
    if (!parseSceneFlag(sceneName, scene)) {
        std::fprintf(stderr, "invalid scene: %s\n", sceneName ? sceneName : "(null)");
        return 2;
    }

    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    if (sony2fuji_detect_file_kind(imagePath, nullptr, nullptr, &kind, &container) != SONY2FUJI_STATUS_OK ||
        kind == SONY2FUJI_FILE_KIND_UNKNOWN) {
        std::fprintf(stderr, "cannot detect file kind: %s\n", imagePath);
        return 3;
    }
    const bool raster = kind == SONY2FUJI_FILE_KIND_RASTER;
    const bool normalX3f = !raster && container == SONY2FUJI_FILE_CONTAINER_X3F;

    SessionGuard guard;
    const auto recipe = startingRecipeJson(5, raster, normalX3f);
    auto opts = makeBaseOptions();
    opts.input_path = imagePath;
    BufferGuard decoded;
    if (raster) {
        const auto loadStatus = sony2fuji_load_display_image(imagePath, &decoded.buf);
        if (loadStatus != SONY2FUJI_STATUS_OK) {
            std::fprintf(stderr, "load_display_image failed: %d\n", static_cast<int>(loadStatus));
            return 5;
        }
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_pixels = decoded.buf.data;
        opts.input_width = decoded.buf.width;
        opts.input_height = decoded.buf.height;
        opts.input_pixel_format = decoded.buf.pixel_format;
        opts.input_color_space = SONY2FUJI_COLOR_SRGB;
        opts.input_is_linear = 0;
    }

    auto res = makeResult();
    const auto status = sony2fuji_session_estimate_auto_adjust_json(guard.session, &opts, recipe.c_str(), scene, &res);
    if (status != SONY2FUJI_STATUS_OK) {
        std::fprintf(stderr, "estimate failed: %d (%s)\n", static_cast<int>(status), sony2fuji_status_message(status));
        return 6;
    }

    std::printf(
        "{\"exposure_ev\":%.6f,\"white_balance\":\"%s\",\"temperature\":%.6f,\"tint\":%.6f,"
        "\"as_shot_temperature\":%.6f,\"as_shot_tint\":%.6f,"
        "\"contrast\":%.6f,\"highlights\":%.6f,\"shadows\":%.6f,"
        "\"black_point\":%.6f,\"white_point\":%.6f,\"vibrance\":%.6f}\n",
        res.exposure_ev, wbModeName(res.white_balance), res.temperature, res.tint,
        res.as_shot_temperature, res.as_shot_tint,
        res.contrast, res.highlights, res.shadows,
        res.black_point, res.white_point, res.vibrance
    );
    return 0;
}

}  // namespace

// 并发验证：一个线程在带热预览缓存的会话上反复触发隔离解码估算，
// 另一线程反复通过 SessionReadSnapshot 调用 sony2fuji_session_project_focus_point，不得崩溃、数据竞争或出错。
void testConcurrentAutoAdjustAndFocusPointProjection(const std::string& fixturesDir) {
    const std::string dngPath = fixturesDir + "/bayer-demosaic.dng";
    const std::string lensDbPath = fixturesDir + "/lenses.xml";
    const std::string openJson =
        "{\"schema_version\":29,\"processing\":{\"family\":\"rawlab\",\"version\":5,\"quality\":\"standard\"},"
        "\"input\":{\"type\":\"raw\"},\"edits\":{\"exposure\":{\"mode\":\"preview_display\"},"
        "\"capture_sharpening\":{\"enabled\":true,\"radius_mode\":\"auto\",\"radius\":0.8},"
        "\"lens_correction\":{\"distortion\":true,\"tca\":false,\"vignetting\":false}}}";

    SessionGuard guard;
    assert(sony2fuji_session_set_lens_database(guard.session, lensDbPath.c_str()) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_apply_params_json(guard.session, openJson.c_str()) == SONY2FUJI_STATUS_OK);

    auto previewOpts = makeBaseOptions();
    previewOpts.input_path = dngPath.c_str();
    previewOpts.input_type = SONY2FUJI_INPUT_RAW;
    previewOpts.intent = SONY2FUJI_INTENT_PREVIEW;
    previewOpts.preview_long_edge = 1200;
    BufferGuard warmBuf;
    assert(sony2fuji_session_render_committed(guard.session, &previewOpts, &warmBuf.buf, nullptr) == SONY2FUJI_STATUS_OK);

    auto autoOpts = makeBaseOptions();
    autoOpts.input_path = dngPath.c_str();
    autoOpts.input_type = SONY2FUJI_INPUT_RAW;
    auto baselineAuto = makeResult();
    assert(sony2fuji_session_estimate_auto_adjust_json(
               guard.session, &autoOpts, openJson.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &baselineAuto) ==
           SONY2FUJI_STATUS_OK);

    sony2fuji_focus_point_info fpInfo{};
    fpInfo.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
    fpInfo.struct_size = sizeof(fpInfo);
    fpInfo.available = 1;
    fpInfo.status = SONY2FUJI_FOCUS_POINT_AVAILABLE;
    fpInfo.oriented_source_width = 640;
    fpInfo.oriented_source_height = 480;
    fpInfo.norm_x = 0.25;
    fpInfo.norm_y = 0.30;

    sony2fuji_focus_point_projection baseNoLens{};
    baseNoLens.version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
    baseNoLens.struct_size = sizeof(baseNoLens);
    assert(sony2fuji_project_focus_point(&fpInfo, nullptr, nullptr, &baseNoLens) == SONY2FUJI_STATUS_OK);
    assert(baseNoLens.visible == 1);

    sony2fuji_focus_point_projection baseWithLens{};
    baseWithLens.version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
    baseWithLens.struct_size = sizeof(baseWithLens);
    assert(sony2fuji_session_project_focus_point(
               guard.session, dngPath.c_str(), &fpInfo, nullptr, nullptr, &baseWithLens) == SONY2FUJI_STATUS_OK);
    assert(baseWithLens.visible == 1);

    std::atomic<bool> done{false};
    std::atomic<bool> readerOk{true};
    std::thread reader([&]() {
        const auto near = [](double a, double b) { return std::abs(a - b) <= 1e-12; };
        while (!done.load(std::memory_order_acquire)) {
            sony2fuji_focus_point_projection proj{};
            proj.version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
            proj.struct_size = sizeof(proj);
            const auto st = sony2fuji_session_project_focus_point(
                guard.session, dngPath.c_str(), &fpInfo, nullptr, nullptr, &proj);
            const bool matchesNoLens = near(proj.norm_x, baseNoLens.norm_x) && near(proj.norm_y, baseNoLens.norm_y);
            const bool matchesLens = near(proj.norm_x, baseWithLens.norm_x) && near(proj.norm_y, baseWithLens.norm_y);
            if (st != SONY2FUJI_STATUS_OK || proj.visible != 1 || (!matchesNoLens && !matchesLens)) {
                readerOk.store(false, std::memory_order_relaxed);
                break;
            }
        }
    });

    for (int i = 0; i < 20; ++i) {
        auto res = makeResult();
        assert(sony2fuji_session_estimate_auto_adjust_json(
                   guard.session, &autoOpts, openJson.c_str(), SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
               SONY2FUJI_STATUS_OK);
        assert(std::memcmp(&res, &baselineAuto, sizeof(res)) == 0);
    }
    done.store(true, std::memory_order_release);
    reader.join();
    assert(readerOk.load(std::memory_order_relaxed));
}

int main(int argc, char** argv) {
    if (argc >= 3 && !std::strcmp(argv[1], "--dump-json")) {
        return dumpJsonMode(argv[2], argc >= 4 ? argv[3] : "auto");
    }
    if (argc >= 2 && !std::strcmp(argv[1], "--ai-no-model")) {
        return testAiDenoiseEnabledWithoutModel(SONY2FUJI_TEST_FIXTURES_DIR);
    }

    testInvalidArguments();
    testUnsupportedVersionsHdrLegacyX3fAndBlackFrame();
    testDisplayBufferMatchesCppDirtyStateAndSessionIsolation();
    testFixturesMatchCppAndDirtyRawState(SONY2FUJI_TEST_FIXTURES_DIR);
    testRawPreviewCachePreservedAcrossAutoAdjust(SONY2FUJI_TEST_FIXTURES_DIR);
    testConcurrentAutoAdjustAndFocusPointProjection(SONY2FUJI_TEST_FIXTURES_DIR);
    std::puts("auto adjust abi tests passed");
    return 0;
}
