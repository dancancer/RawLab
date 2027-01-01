#include "sony2fuji/auto_adjust.h"
#include "sony2fuji/ffi/sony2fuji_auto_adjust.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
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
    auto req = makeBaseRequest();
    auto res = makeResult();

    assert(sony2fuji_session_estimate_auto_adjust(nullptr, &req, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_session_estimate_auto_adjust(guard.session, nullptr, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);
    assert(sony2fuji_session_estimate_auto_adjust(guard.session, &req, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, nullptr) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);

    auto badVersion = makeResult();
    badVersion.version = 99u;
    assert(sony2fuji_session_estimate_auto_adjust(guard.session, &req, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &badVersion) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);

    auto badSize = makeResult();
    badSize.struct_size = sizeof(sony2fuji_auto_adjust_result_v1) - 4u;
    assert(sony2fuji_session_estimate_auto_adjust(guard.session, &req, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &badSize) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);

    auto badScene = static_cast<sony2fuji_auto_adjust_scene>(99);
    assert(sony2fuji_session_estimate_auto_adjust(guard.session, &req, badScene, &res) ==
           SONY2FUJI_STATUS_INVALID_ARGUMENT);
}

void testUnsupportedVersionsAndBlackFrame() {
    SessionGuard guard;
    constexpr uint32_t w = 64, h = 48;
    std::vector<uint8_t> pixels(size_t(w) * h * 3u, 64u);
    auto req = makeBaseRequest();
    req.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    req.input_pixels = pixels.data();
    req.input_width = w;
    req.input_height = h;
    req.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    req.input_color_space = SONY2FUJI_COLOR_SRGB;
    req.input_is_linear = 0;

    // 处理版本 v1 和 v2 不支持自动调整。
    for (int ver : {1, 2}) {
        const auto recipe = startingRecipeJson(ver, true);
        assert(sony2fuji_apply_params(guard.session, recipe.c_str()) == SONY2FUJI_STATUS_OK);
        auto res = makeResult();
        res.exposure_ev = 1.25f;
        assert(sony2fuji_session_estimate_auto_adjust(guard.session, &req, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
               SONY2FUJI_STATUS_UNSUPPORTED);
        // 失败时清零输出，不残留脏值。
        assert(res.exposure_ev == 0.0f);
        assert(res.white_balance == SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE);
    }

    // 非拍摄时白平衡起点不支持自动调整。
    const auto v5 = startingRecipeJson(5, true);
    assert(sony2fuji_apply_params(guard.session, v5.c_str()) == SONY2FUJI_STATUS_OK);
    auto badWbReq = req;
    badWbReq.wb_mode = SONY2FUJI_WB_TEMPERATURE;
    auto res = makeResult();
    assert(sony2fuji_session_estimate_auto_adjust(guard.session, &badWbReq, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_UNSUPPORTED);

    // 全黑图无测光信息，返回 UNSUPPORTED。
    std::vector<uint8_t> black(size_t(w) * h * 3u, 0u);
    auto blackReq = req;
    blackReq.input_pixels = black.data();
    res = makeResult();
    res.highlights = -0.3f;
    assert(sony2fuji_session_estimate_auto_adjust(guard.session, &blackReq, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &res) ==
           SONY2FUJI_STATUS_UNSUPPORTED);
    assert(res.highlights == 0.0f);
}

void testDisplayBufferMatchesCppAndRepeatability() {
    SessionGuard guard;
    const auto v5 = startingRecipeJson(5, true);
    assert(sony2fuji_apply_params(guard.session, v5.c_str()) == SONY2FUJI_STATUS_OK);

    // 合成偏暗带绿偏色的显示参考 sRGB 画面。
    constexpr uint32_t w = 160, h = 120;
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

    auto req = makeBaseRequest();
    req.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    req.input_pixels = rgb.data();
    req.input_width = w;
    req.input_height = h;
    req.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    req.input_color_space = SONY2FUJI_COLOR_SRGB;
    req.input_is_linear = 0;

    auto cRes1 = makeResult();
    auto cRes2 = makeResult();
    sony2fuji::AutoAdjustReport cppRep{};
    assert(sony2fuji_session_estimate_auto_adjust(guard.session, &req, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cRes1) ==
           SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_estimate_auto_adjust(guard.session, &req, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cRes2) ==
           SONY2FUJI_STATUS_OK);
    assert(sony2fuji::sessionEstimateAutoAdjust(guard.session, &req, sony2fuji::AutoAdjustScene::Auto, cppRep) ==
           SONY2FUJI_STATUS_OK);

    assertMatchesCppReport(cRes1, cppRep);
    assert(std::memcmp(&cRes1, &cRes2, sizeof(cRes1)) == 0);
    assert(cRes1.white_balance == SONY2FUJI_AUTO_ADJUST_WB_RELATIVE);
    assert(cRes1.exposure_ev > 0.0f);
    assert(cRes1.tint > 0.0f);  // 画面偏绿，色调向洋红（正方向）校正

    // 舞台提示抑制白平衡与提亮。
    auto stageRes = makeResult();
    sony2fuji::AutoAdjustReport stageCpp{};
    assert(sony2fuji_session_estimate_auto_adjust(guard.session, &req, SONY2FUJI_AUTO_ADJUST_SCENE_STAGE, &stageRes) ==
           SONY2FUJI_STATUS_OK);
    assert(sony2fuji::sessionEstimateAutoAdjust(guard.session, &req, sony2fuji::AutoAdjustScene::Stage, stageCpp) ==
           SONY2FUJI_STATUS_OK);
    assertMatchesCppReport(stageRes, stageCpp);
    assert(stageRes.tint == 0.0f && stageRes.temperature == 6500.0f);
}

void testFixturesMatchCpp(const std::string& fixturesDir) {
    SessionGuard guard;
    // 1. 栅格 PNG 固件
    {
        const std::string pngPath = fixturesDir + "/golden-raster.png";
        BufferGuard decoded;
        assert(sony2fuji_load_display_image(pngPath.c_str(), &decoded.buf) == SONY2FUJI_STATUS_OK);
        const auto v5 = startingRecipeJson(5, true);
        assert(sony2fuji_apply_params(guard.session, v5.c_str()) == SONY2FUJI_STATUS_OK);
        auto req = makeBaseRequest();
        req.input_path = pngPath.c_str();
        req.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        req.input_pixels = decoded.buf.data;
        req.input_width = decoded.buf.width;
        req.input_height = decoded.buf.height;
        req.input_pixel_format = decoded.buf.pixel_format;
        req.input_color_space = SONY2FUJI_COLOR_SRGB;
        req.input_is_linear = 0;
        auto cRes = makeResult();
        sony2fuji::AutoAdjustReport cppRep{};
        assert(sony2fuji_session_estimate_auto_adjust(guard.session, &req, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cRes) ==
               SONY2FUJI_STATUS_OK);
        assert(sony2fuji::sessionEstimateAutoAdjust(guard.session, &req, sony2fuji::AutoAdjustScene::Auto, cppRep) ==
               SONY2FUJI_STATUS_OK);
        assertMatchesCppReport(cRes, cppRep);
        assert(cRes.white_balance == SONY2FUJI_AUTO_ADJUST_WB_RELATIVE);
    }

    // 2. RAW DNG 固件
    for (const char* name : {"bayer-demosaic.dng", "linear-uncompressed.dng"}) {
        const std::string dngPath = fixturesDir + "/" + name;
        const auto v5 = startingRecipeJson(5, false);
        assert(sony2fuji_apply_params(guard.session, v5.c_str()) == SONY2FUJI_STATUS_OK);
        auto req = makeBaseRequest();
        req.input_path = dngPath.c_str();
        req.input_type = SONY2FUJI_INPUT_RAW;
        auto cRes = makeResult();
        sony2fuji::AutoAdjustReport cppRep{};
        assert(sony2fuji_session_estimate_auto_adjust(guard.session, &req, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, &cRes) ==
               SONY2FUJI_STATUS_OK);
        assert(sony2fuji::sessionEstimateAutoAdjust(guard.session, &req, sony2fuji::AutoAdjustScene::Auto, cppRep) ==
               SONY2FUJI_STATUS_OK);
        assertMatchesCppReport(cRes, cppRep);
        if (cRes.as_shot_temperature <= 0.0f) {
            assert(cRes.white_balance == SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE);
        }
    }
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
    if (sony2fuji_apply_params(guard.session, recipe.c_str()) != SONY2FUJI_STATUS_OK) {
        std::fprintf(stderr, "apply_params failed\n");
        return 4;
    }
    auto req = makeBaseRequest();
    req.input_path = imagePath;
    BufferGuard decoded;
    if (raster) {
        const auto loadStatus = sony2fuji_load_display_image(imagePath, &decoded.buf);
        if (loadStatus != SONY2FUJI_STATUS_OK) {
            std::fprintf(stderr, "load_display_image failed: %d\n", static_cast<int>(loadStatus));
            return 5;
        }
        req.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        req.input_pixels = decoded.buf.data;
        req.input_width = decoded.buf.width;
        req.input_height = decoded.buf.height;
        req.input_pixel_format = decoded.buf.pixel_format;
        req.input_color_space = SONY2FUJI_COLOR_SRGB;
        req.input_is_linear = 0;
    }

    auto res = makeResult();
    const auto status = sony2fuji_session_estimate_auto_adjust(guard.session, &req, scene, &res);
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

int main(int argc, char** argv) {
    if (argc >= 3 && !std::strcmp(argv[1], "--dump-json")) {
        return dumpJsonMode(argv[2], argc >= 4 ? argv[3] : "auto");
    }

    testInvalidArguments();
    testUnsupportedVersionsAndBlackFrame();
    testDisplayBufferMatchesCppAndRepeatability();
#ifdef SONY2FUJI_TEST_FIXTURES_DIR
    testFixturesMatchCpp(SONY2FUJI_TEST_FIXTURES_DIR);
#endif
    std::puts("auto adjust abi tests passed");
    return 0;
}
