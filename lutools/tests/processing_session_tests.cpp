#include "sony2fuji/ffi/sony2fuji_c.h"
#include "native_gpu_test_support.h"
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

static void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

using Session = std::unique_ptr<sony2fuji_session, decltype(&sony2fuji_session_destroy)>;

static Session makeSession(bool interactive, bool viewport, sony2fuji_raw_exposure_mode exposure, bool wavelet) {
    sony2fuji_session* pointer = nullptr;
    require(sony2fuji_session_create(&pointer) == SONY2FUJI_STATUS_OK, "session");
    Session session(pointer, sony2fuji_session_destroy);
    sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
    require(sony2fuji_session_set_gpu_config(pointer, &gpu) == SONY2FUJI_STATUS_OK, "GPU off");
    require(sony2fuji_session_set_interactive_preview(pointer, interactive) == SONY2FUJI_STATUS_OK, "interactive");
    require(sony2fuji_session_set_viewport_preview(pointer, viewport) == SONY2FUJI_STATUS_OK, "viewport");
    require(sony2fuji_session_set_raw_exposure_mode(pointer, exposure) == SONY2FUJI_STATUS_OK, "exposure");
    sony2fuji_wavelet_denoise_config config{SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION, sizeof(config),
        wavelet ? 1 : 0, 65, 72, 100};
    require(sony2fuji_session_set_wavelet_denoise(pointer, &config) == SONY2FUJI_STATUS_OK, "wavelet");
    sony2fuji_tone_controls_config tone{SONY2FUJI_TONE_CONTROLS_CONFIG_VERSION, sizeof(tone), -.2f, .3f, .4f};
    require(sony2fuji_session_set_tone_controls(pointer, &tone) == SONY2FUJI_STATUS_OK, "tone controls");
    sony2fuji_atmosphere_config atmosphere{SONY2FUJI_ATMOSPHERE_CONFIG_VERSION, sizeof(atmosphere), .2f, .1f};
    require(sony2fuji_session_set_atmosphere(pointer, &atmosphere) == SONY2FUJI_STATUS_OK, "atmosphere controls");
    return session;
}

static std::vector<uint8_t> render(sony2fuji_session* session, const sony2fuji_request& request) {
    sony2fuji_buffer buffer{};
    require(sony2fuji_process(session, &request, &buffer) == SONY2FUJI_STATUS_OK, "render");
    const auto* bytes = static_cast<const uint8_t*>(buffer.data);
    std::vector<uint8_t> pixels(bytes, bytes + buffer.size_bytes);
    sony2fuji_release_buffer(&buffer);
    return pixels;
}

static void basicControlsBackendChecks(const std::string& path, sony2fuji_processing_version version) {
    sony2fuji_session* pointer = nullptr;
    require(sony2fuji_session_create(&pointer) == SONY2FUJI_STATUS_OK, "backend session");
    Session session(pointer, sony2fuji_session_destroy);
    require(sony2fuji_session_set_processing_version(pointer, version) == SONY2FUJI_STATUS_OK,
        "backend version");
    for (int control = 0; control < 8; ++control) {
        sony2fuji_request request{};
        request.version = SONY2FUJI_REQUEST_VERSION; request.struct_size = sizeof(request);
        request.input_type = SONY2FUJI_INPUT_RAW; request.input_path = path.c_str();
        request.temperature = 6500; request.brightness = request.contrast = request.saturation = 1;
        request.wb_mode = SONY2FUJI_WB_CAMERA; request.intent = SONY2FUJI_INTENT_FINAL;
        request.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE; request.long_edge = 128;
        request.output_target = SONY2FUJI_TARGET_BUFFER; request.output_format = SONY2FUJI_OUTPUT_RGB8;
        sony2fuji_tone_controls_config tone{SONY2FUJI_TONE_CONTROLS_CONFIG_VERSION, sizeof(tone), 0, 0, 0};
        sony2fuji_atmosphere_config atmosphere{SONY2FUJI_ATMOSPHERE_CONFIG_VERSION, sizeof(atmosphere), 0, 0};
        switch (control) {
            case 0: request.highlights = .5f; break;
            case 1: request.shadows = .5f; break;
            case 2: request.contrast = 1.5f; break;
            case 3: tone.black_point = -.5f; break;
            case 4: tone.white_point = .5f; break;
            case 5: tone.vibrance = .5f; break;
            case 6: atmosphere.clarity = .5f; break;
            case 7: atmosphere.dehaze = .5f; break;
        }
        require(sony2fuji_session_set_tone_controls(pointer, &tone) == SONY2FUJI_STATUS_OK, "backend tone");
        require(sony2fuji_session_set_atmosphere(pointer, &atmosphere) == SONY2FUJI_STATUS_OK, "backend atmosphere");
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        require(sony2fuji_session_set_gpu_config(pointer, &gpu) == SONY2FUJI_STATUS_OK, "backend off");
        const auto expected = render(pointer, request);
        gpu.mode = SONY2FUJI_GPU_AUTO;
        require(sony2fuji_session_set_gpu_config(pointer, &gpu) == SONY2FUJI_STATUS_OK, "backend auto");
        const auto autoPixels = render(pointer, request);
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
        const bool gpuSupportedControl = true;
#else
        const bool gpuSupportedControl = false;
#endif
        if (gpuSupportedControl && rawlabtest::nativeGpuAvailable()) {
            require(sony2fuji_session_get_last_backend(pointer) == rawlabtest::nativeBackend,
                "GPU-supported BasicV3 control routes Auto to native GPU");
            require(autoPixels.size() == expected.size(), "BasicV3 GPU output size matches CPU");
            int maxDiff = 0;
            for (size_t i = 0; i < expected.size(); ++i) {
                maxDiff = std::max(maxDiff, std::abs(int(autoPixels[i]) - int(expected[i])));
            }
            require(maxDiff <= 2, "BasicV3 GPU output matches CPU reference within 2 DN");
            gpu.mode = SONY2FUJI_GPU_FORCE;
            require(sony2fuji_session_set_gpu_config(pointer, &gpu) == SONY2FUJI_STATUS_OK, "backend force");
            require(render(pointer, request).size() == expected.size(), "BasicV3 control succeeds under GPU Force");
        } else {
            require(autoPixels == expected &&
                sony2fuji_session_get_last_backend(pointer) == SONY2FUJI_BACKEND_CPU,
                "CPU fallback / Atmosphere control routes Auto to identical CPU output");
            gpu.mode = SONY2FUJI_GPU_FORCE;
            require(sony2fuji_session_set_gpu_config(pointer, &gpu) == SONY2FUJI_STATUS_OK, "backend force");
            sony2fuji_buffer output{};
            require(sony2fuji_process(pointer, &request, &output) == SONY2FUJI_STATUS_UNSUPPORTED,
                "CPU-only or adapterless BasicV3 control reports Force unsupported");
        }
    }
}

static size_t differingBytes(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    require(a.size() == b.size(), "compared renders have the same size");
    size_t count = 0;
    for (size_t i = 0; i < a.size(); ++i) count += a[i] != b[i];
    return count;
}

// A fresh session per render, so no cache can carry pixels from one version to another.
static std::vector<uint8_t> renderVersion(sony2fuji_processing_version version, sony2fuji_gpu_mode gpuMode,
                                          bool allControls, const sony2fuji_request& request,
                                          sony2fuji_render_backend* backend = nullptr) {
    auto session = makeSession(false, false, SONY2FUJI_EXPOSURE_SENSOR, allControls);
    if (!allControls) {
        sony2fuji_tone_controls_config tone{SONY2FUJI_TONE_CONTROLS_CONFIG_VERSION, sizeof(tone), 0, 0, 0};
        require(sony2fuji_session_set_tone_controls(session.get(), &tone) == SONY2FUJI_STATUS_OK, "neutral tone");
        sony2fuji_atmosphere_config atmosphere{SONY2FUJI_ATMOSPHERE_CONFIG_VERSION, sizeof(atmosphere), 0, 0};
        require(sony2fuji_session_set_atmosphere(session.get(), &atmosphere) == SONY2FUJI_STATUS_OK,
            "neutral atmosphere");
    }
    sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), gpuMode};
    require(sony2fuji_session_set_gpu_config(session.get(), &gpu) == SONY2FUJI_STATUS_OK, "GPU mode");
    require(sony2fuji_session_set_processing_version(session.get(), version) == SONY2FUJI_STATUS_OK, "version");
    auto pixels = render(session.get(), request);
    if (backend) *backend = sony2fuji_session_get_last_backend(session.get());
    return pixels;
}

static sony2fuji_request finalRequest(bool allControls) {
    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION; request.struct_size = sizeof(request);
    request.temperature = 6500; request.brightness = request.contrast = request.saturation = 1;
    if (allControls) {
        request.highlights = .4f; request.shadows = .35f; request.contrast = 1.15f; request.saturation = 1.1f;
    }
    request.wb_mode = SONY2FUJI_WB_CAMERA; request.intent = SONY2FUJI_INTENT_FINAL;
    request.size_mode = SONY2FUJI_SIZE_NATIVE;
    request.output_target = SONY2FUJI_TARGET_BUFFER; request.output_format = SONY2FUJI_OUTPUT_RGB8;
    return request;
}

// v4 changes the Bayer demosaic and adds scene-side gamut compression inside neutral display
// (ADR-2026-12-11 D-2 #1), which is bit-identical to v3 outside the compression zone (r <= 0.90).
// Non-Bayer inputs whose pixels lie outside the compression zone must render identically to v3
// with every v3-only control and C5 active, on CPU and under GPU Auto; v2 differs, so a v4 that
// fell back to the v1/v2 controls would show.
static void nonBayerMatchesV3() {
    constexpr int width = 256, height = 192;
    std::vector<uint8_t> pixels(size_t(width) * height * 3);
    uint32_t state = 7;
    for (size_t i = 0; i < pixels.size(); ++i) {
        state = state * 1664525u + 1013904223u;
        // Keep channels in [60, 229] (min/max >= 0.26 in sRGB, well outside v4's r > 0.90 compression zone).
        pixels[i] = uint8_t(60 + ((i / 3) % width) * 110 / (width - 1) + (state >> 24) % 60);
    }
    auto buffer = finalRequest(true);
    buffer.input_type = SONY2FUJI_INPUT_BUFFER; buffer.input_pixels = pixels.data();
    buffer.input_width = width; buffer.input_height = height;
    buffer.input_pixel_format = SONY2FUJI_PIXEL_RGB8; buffer.input_color_space = SONY2FUJI_COLOR_SRGB;
    const std::string linearPath = std::string(TEST_FIXTURE_DIR) + "/linear-uncompressed.dng";
    auto linear = finalRequest(true);
    linear.input_type = SONY2FUJI_INPUT_RAW; linear.input_path = linearPath.c_str();
    for (const auto& [name, request] : {std::make_pair("buffer", buffer), std::make_pair("LinearRaw", linear)}) {
        for (const auto mode : {SONY2FUJI_GPU_OFF, SONY2FUJI_GPU_AUTO}) {
            sony2fuji_render_backend v3Backend = SONY2FUJI_BACKEND_CPU, v4Backend = SONY2FUJI_BACKEND_CPU;
            const auto v3 = renderVersion(SONY2FUJI_PROCESSING_BASIC_V3, mode, true, request, &v3Backend);
            const auto v4 = renderVersion(SONY2FUJI_PROCESSING_FRONTEND_V4, mode, true, request, &v4Backend);
            const auto v2 = renderVersion(SONY2FUJI_PROCESSING_C5_V2, mode, true, request);
            const size_t changed = differingBytes(v3, v4), controls = differingBytes(v3, v2);
            std::cout << name << (mode == SONY2FUJI_GPU_OFF ? " CPU" : " Auto") << " (backend " << int(v3Backend)
                      << "): v3-vs-v4 differing bytes " << changed << ", v3-vs-v2 " << controls << " of "
                      << v3.size() << '\n';
            require(v3Backend == v4Backend, "v3 and v4 take the same backend");
            require(controls > 0, "v3 controls change this input, so the v4 check is not vacuous");
            require(changed == 0, "in-gamut non-Bayer input outside v4 compression zone renders identically to v3");
        }
    }
}

// The Bayer fixture must render differently under v4. At neutral controls v2 and v3 render the
// same pixels, so a v4 that differs from both v3 (VNG) and v1 (LibRaw AHD) took a third demosaic.
static void bayerUsesV4FrontEnd(const std::string& path) {
    auto request = finalRequest(false);
    request.input_type = SONY2FUJI_INPUT_RAW; request.input_path = path.c_str();
    for (const auto mode : {SONY2FUJI_GPU_OFF, SONY2FUJI_GPU_AUTO}) {
        const auto v1 = renderVersion(SONY2FUJI_PROCESSING_LEGACY, mode, false, request);
        const auto v2 = renderVersion(SONY2FUJI_PROCESSING_C5_V2, mode, false, request);
        const auto v3 = renderVersion(SONY2FUJI_PROCESSING_BASIC_V3, mode, false, request);
        const auto v4 = renderVersion(SONY2FUJI_PROCESSING_FRONTEND_V4, mode, false, request);
        const size_t fromV3 = differingBytes(v3, v4), fromV1 = differingBytes(v1, v4);
        std::cout << "Bayer" << (mode == SONY2FUJI_GPU_OFF ? " CPU" : " Auto") << ": v3-vs-v4 differing bytes "
                  << fromV3 << ", v1-vs-v4 " << fromV1 << ", v2-vs-v3 " << differingBytes(v2, v3) << " of "
                  << v3.size() << '\n';
        require(v2 == v3, "neutral controls render v2 and v3 identically");
        require(fromV3 > 0, "v4 Bayer decode differs from the v3 VNG decode");
        require(fromV1 > 0, "v4 Bayer decode differs from the v1 LibRaw default decode");
    }
}

static void rawSourceInfoChecks(const std::string& bayerPath) {
    auto session = makeSession(false, false, SONY2FUJI_EXPOSURE_SENSOR, false);
    sony2fuji_raw_source_info_v1 info{};
    require(sony2fuji_session_get_raw_source_info(session.get(), nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "null raw_source_info rejected");
    require(sony2fuji_session_get_raw_source_info(session.get(), &info) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "uninitialized version/struct_size rejected");
    info.version = SONY2FUJI_RAW_SOURCE_INFO_VERSION;
    info.struct_size = sizeof(info) - 4;
    require(sony2fuji_session_get_raw_source_info(session.get(), &info) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "wrong struct_size rejected");
    info.struct_size = sizeof(info);
    require(sony2fuji_session_get_raw_source_info(session.get(), &info) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "query before first render returns INVALID_ARGUMENT");

    // Bayer DNG: full-size v4, half-size preview, and raw_detail=off all report Bayer + all 3 capabilities.
    require(sony2fuji_session_set_processing_version(session.get(), SONY2FUJI_PROCESSING_FRONTEND_V4) ==
            SONY2FUJI_STATUS_OK, "set v4");
    auto bayerReq = finalRequest(false);
    bayerReq.input_type = SONY2FUJI_INPUT_RAW;
    bayerReq.input_path = bayerPath.c_str();
    (void)render(session.get(), bayerReq);
    require(sony2fuji_session_get_raw_source_info(session.get(), &info) == SONY2FUJI_STATUS_OK,
            "bayer raw_source_info ok");
    const uint32_t allCaps = SONY2FUJI_RAW_CAP_NOISE_REDUCTION |
                             SONY2FUJI_RAW_CAP_CAPTURE_SHARPENING |
                             SONY2FUJI_RAW_CAP_DUAL_DEMOSAIC;
    require(info.cfa_kind == SONY2FUJI_RAW_CFA_BAYER && info.capabilities == allCaps,
            "bayer source reports BAYER and all 3 capabilities");

    // Half-size interactive preview keeps source-level capture sharpening capability true.
    auto interactiveSession = makeSession(true, false, SONY2FUJI_EXPOSURE_SENSOR, false);
    require(sony2fuji_session_set_processing_version(interactiveSession.get(), SONY2FUJI_PROCESSING_FRONTEND_V4) ==
            SONY2FUJI_STATUS_OK, "interactive set v4");
    auto previewReq = bayerReq;
    previewReq.intent = SONY2FUJI_INTENT_PREVIEW;
    previewReq.size_mode = SONY2FUJI_SIZE_FIT_LONG_EDGE;
    previewReq.preview_long_edge = 128;
    (void)render(interactiveSession.get(), previewReq);
    require(sony2fuji_session_get_raw_source_info(interactiveSession.get(), &info) == SONY2FUJI_STATUS_OK,
            "interactive bayer raw_source_info ok");
    require(info.cfa_kind == SONY2FUJI_RAW_CFA_BAYER &&
            (info.capabilities & SONY2FUJI_RAW_CAP_CAPTURE_SHARPENING) != 0,
            "half-size preview preserves source capture sharpening capability");

    // Turning raw_detail off keeps source-level capture sharpening capability true.
    const char* v4OffJson =
        R"({"schema_version":23,"processing":{"family":"rawlab","version":4,"quality":"standard"},"raw_detail":"off"})";
    require(sony2fuji_apply_params_json(session.get(), v4OffJson) == SONY2FUJI_STATUS_OK,
            "apply v4 raw_detail=off");
    (void)render(session.get(), bayerReq);
    require(sony2fuji_session_get_raw_source_info(session.get(), &info) == SONY2FUJI_STATUS_OK,
            "v4 raw_detail=off raw_source_info ok");
    require(info.cfa_kind == SONY2FUJI_RAW_CFA_BAYER &&
            (info.capabilities & SONY2FUJI_RAW_CAP_CAPTURE_SHARPENING) != 0,
            "raw_detail=off preserves source capture sharpening capability");

    // LinearRaw DNG: reports LINEAR_RAW and clears capture sharpening / dual demosaic / NR bits.
    const std::string linearPath = std::string(TEST_FIXTURE_DIR) + "/linear-uncompressed.dng";
    auto linearSession = makeSession(false, false, SONY2FUJI_EXPOSURE_SENSOR, false);
    require(sony2fuji_session_set_processing_version(linearSession.get(), SONY2FUJI_PROCESSING_FRONTEND_V4) ==
            SONY2FUJI_STATUS_OK, "linear set v4");
    auto linearReq = finalRequest(false);
    linearReq.input_type = SONY2FUJI_INPUT_RAW;
    linearReq.input_path = linearPath.c_str();
    (void)render(linearSession.get(), linearReq);
    require(sony2fuji_session_get_raw_source_info(linearSession.get(), &info) == SONY2FUJI_STATUS_OK,
            "linear raw_source_info ok");
    require(info.cfa_kind == SONY2FUJI_RAW_CFA_LINEAR_RAW && info.capabilities == 0,
            "LinearRaw DNG reports LINEAR_RAW with zero Bayer/sharpening capabilities");

    // Raster input: returns UNSUPPORTED and zeroes cfa_kind & capabilities.
    std::vector<uint8_t> pixels(16 * 16 * 3, 128);
    auto rasterReq = finalRequest(false);
    rasterReq.input_type = SONY2FUJI_INPUT_BUFFER;
    rasterReq.input_pixels = pixels.data();
    rasterReq.input_width = 16;
    rasterReq.input_height = 16;
    rasterReq.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    rasterReq.input_color_space = SONY2FUJI_COLOR_SRGB;
    (void)render(session.get(), rasterReq);
    info.cfa_kind = SONY2FUJI_RAW_CFA_BAYER;
    info.capabilities = allCaps;
    require(sony2fuji_session_get_raw_source_info(session.get(), &info) == SONY2FUJI_STATUS_UNSUPPORTED,
            "raster render returns UNSUPPORTED for raw_source_info");
    require(info.cfa_kind == SONY2FUJI_RAW_CFA_UNKNOWN && info.capabilities == 0,
            "raster UNSUPPORTED zeroes cfa_kind and capabilities");
}

int main(int argc, char** argv) {
    try {
        const std::string path = argc > 1 ? argv[1] : std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        rawSourceInfoChecks(path);
        nonBayerMatchesV3();
        bayerUsesV4FrontEnd(path);
        // v4 shares the v3 controls, so every backend must take the same branches for both.
        basicControlsBackendChecks(path, SONY2FUJI_PROCESSING_BASIC_V3);
        basicControlsBackendChecks(path, SONY2FUJI_PROCESSING_FRONTEND_V4);
        require(sony2fuji_session_set_processing_version(nullptr, SONY2FUJI_PROCESSING_LEGACY) ==
                SONY2FUJI_STATUS_INVALID_ARGUMENT, "null setter");
        for (int mode = 0; mode < 4; ++mode) for (bool wavelet : {false, true}) {
            const bool interactive = mode == 1, viewport = mode == 2;
            const auto exposure = mode == 3 ? SONY2FUJI_EXPOSURE_PREVIEW : SONY2FUJI_EXPOSURE_SENSOR;
            auto session = makeSession(interactive, viewport, exposure, wavelet);
            sony2fuji_request request{};
            request.version = SONY2FUJI_REQUEST_VERSION; request.struct_size = sizeof(request);
            request.input_type = SONY2FUJI_INPUT_RAW; request.input_path = path.c_str();
            request.temperature = 8000; request.brightness = request.contrast = request.saturation = 1;
            request.highlights = .4f; request.shadows = .35f; request.contrast = 1.15f; request.saturation = 1.1f;
            request.wb_mode = mode == 3 ? SONY2FUJI_WB_TEMPERATURE : SONY2FUJI_WB_CAMERA;
            request.intent = mode == 0 ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW;
            request.size_mode = SONY2FUJI_SIZE_NATIVE; request.preview_long_edge = 128;
            request.output_target = SONY2FUJI_TARGET_BUFFER; request.output_format = SONY2FUJI_OUTPUT_RGB8;
            const auto defaultPixels = render(session.get(), request);
            for (const auto version : {SONY2FUJI_PROCESSING_LEGACY, SONY2FUJI_PROCESSING_C5_V2,
                                       SONY2FUJI_PROCESSING_BASIC_V3, SONY2FUJI_PROCESSING_FRONTEND_V4,
                                       SONY2FUJI_PROCESSING_C5_V2, SONY2FUJI_PROCESSING_LEGACY}) {
                require(sony2fuji_session_set_processing_version(session.get(), version) == SONY2FUJI_STATUS_OK, "version");
                auto fresh = makeSession(interactive, viewport, exposure, wavelet);
                require(sony2fuji_session_set_processing_version(fresh.get(), version) == SONY2FUJI_STATUS_OK, "fresh version");
                const auto expected = render(fresh.get(), request);
                require(render(session.get(), request) == expected, "version switch must equal fresh session");
                if (version == SONY2FUJI_PROCESSING_LEGACY)
                    require(defaultPixels == expected, "default session must remain legacy");
                for (int invalid : {-1, 0, 5, 99})
                    require(sony2fuji_session_set_processing_version(session.get(),
                        static_cast<sony2fuji_processing_version>(invalid)) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                        "unknown version");
                require(render(session.get(), request) == expected, "invalid setter must not change session");
            }
        }
        std::cout << "Processing session default, invalid setters, exact/proxy/WB and version switches passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
