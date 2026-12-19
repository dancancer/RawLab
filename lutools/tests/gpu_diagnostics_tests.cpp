#include "sony2fuji/ffi/sony2fuji_c.h"
#include "native_gpu_test_support.h"
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

sony2fuji_request makeBufferRequest(const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height,
                                    sony2fuji_input_type inputType = SONY2FUJI_INPUT_BUFFER) {
    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION;
    request.struct_size = sizeof(request);
    request.input_type = inputType;
    request.input_pixels = pixels.data();
    request.input_width = width;
    request.input_height = height;
    request.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
    request.input_color_space = SONY2FUJI_COLOR_SRGB;
    request.wb_mode = SONY2FUJI_WB_CAMERA;
    request.temperature = 6500.f;
    request.brightness = 1.f;
    request.contrast = 1.f;
    request.saturation = 1.f;
    request.output_target = SONY2FUJI_TARGET_BUFFER;
    request.output_format = SONY2FUJI_OUTPUT_RGBA8;
    request.size_mode = SONY2FUJI_SIZE_NATIVE;
    request.intent = SONY2FUJI_INTENT_FINAL;
    return request;
}

void setGpuMode(sony2fuji_session* session, sony2fuji_gpu_mode mode) {
    sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), mode};
    assert(sony2fuji_session_set_gpu_config(session, &gpu) == SONY2FUJI_STATUS_OK);
}

void resetAllSessionControls(sony2fuji_session* session) {
    sony2fuji_tone_controls_config tc{SONY2FUJI_TONE_CONTROLS_CONFIG_VERSION, sizeof(tc), 0, 0, 0};
    assert(sony2fuji_session_set_tone_controls(session, &tc) == SONY2FUJI_STATUS_OK);
    sony2fuji_atmosphere_config atmo{SONY2FUJI_ATMOSPHERE_CONFIG_VERSION, sizeof(atmo), 0, 0};
    assert(sony2fuji_session_set_atmosphere(session, &atmo) == SONY2FUJI_STATUS_OK);
    sony2fuji_tone_curve_set_config curves{};
    curves.version = SONY2FUJI_TONE_CURVE_SET_CONFIG_VERSION;
    curves.struct_size = sizeof(curves);
    for (auto& c : curves.curves) {
        c.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
        c.struct_size = sizeof(c);
        c.mode = SONY2FUJI_CURVE_LEGACY;
    }
    assert(sony2fuji_session_set_tone_curves(session, &curves) == SONY2FUJI_STATUS_OK);
    sony2fuji_wavelet_denoise_config wavelet{};
    wavelet.version = SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION;
    wavelet.struct_size = sizeof(wavelet);
    assert(sony2fuji_session_set_wavelet_denoise(session, &wavelet) == SONY2FUJI_STATUS_OK);
    sony2fuji_geometry_config geom{};
    geom.version = SONY2FUJI_GEOMETRY_CONFIG_VERSION;
    geom.struct_size = sizeof(geom);
    geom.crop_width = 1.f;
    geom.crop_height = 1.f;
    assert(sony2fuji_session_set_geometry(session, &geom) == SONY2FUJI_STATUS_OK);
}

void expectFallback(sony2fuji_session* session, const sony2fuji_request& req,
                    sony2fuji_gpu_fallback_reason expectedAutoReason,
                    sony2fuji_gpu_fallback_reason expectedForceReason,
                    const char* label) {
    setGpuMode(session, SONY2FUJI_GPU_AUTO);
    sony2fuji_buffer out{};
    assert(sony2fuji_process(session, &req, &out) == SONY2FUJI_STATUS_OK);
    sony2fuji_release_buffer(&out);
    assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_CPU);
    assert(sony2fuji_session_get_gpu_fallback_reason(session) == expectedAutoReason);
    assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_NONE);

    setGpuMode(session, SONY2FUJI_GPU_FORCE);
    const auto forceStatus = sony2fuji_process(session, &req, &out);
    sony2fuji_release_buffer(&out);
    if (forceStatus != SONY2FUJI_STATUS_UNSUPPORTED) {
        std::cerr << label << ": expected UNSUPPORTED, got " << forceStatus << "\n";
        assert(false);
    }
    assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_FORCE_GPU);
    assert(sony2fuji_session_get_gpu_fallback_reason(session) == expectedForceReason);
}

sony2fuji_gpu_execution_report_v1 executionReport(const sony2fuji_session* session) {
    sony2fuji_gpu_execution_report_v1 report{};
    report.version = SONY2FUJI_GPU_EXECUTION_REPORT_V1_VERSION;
    report.struct_size = sizeof(report);
    report.reserved = 0xDEADBEEFu;
    assert(sony2fuji_session_get_gpu_execution_report(session, &report) == SONY2FUJI_STATUS_OK);
    assert(report.version == SONY2FUJI_GPU_EXECUTION_REPORT_V1_VERSION && report.struct_size == sizeof(report));
    assert(report.reserved == 0u);
    return report;
}

void assertNotPlanned(const sony2fuji_gpu_execution_report_v1& report) {
    assert(report.tier == SONY2FUJI_GPU_TIER_NOT_PLANNED && report.planned_tier == SONY2FUJI_GPU_TIER_NOT_PLANNED);
    assert(report.retries == 0 && report.band_height == 0 && report.halo_rows == 0 && report.work_width == 0 &&
           report.planned_peak_bytes == 0 && report.budget_bytes == 0);
}

#if defined(SONY2FUJI_ENABLE_D3D11)
// #933 G5 regression switch: D3D11 photo allocations at the listed tiers fail with E_OUTOFMEMORY.
void setDeviceOomTiers(const char* value) {
#if defined(_WIN32)
    _putenv_s("SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS", value);
#else
    if (*value) setenv("SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS", value, 1);
    else unsetenv("SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS");
#endif
}

sony2fuji_status processWithMode(sony2fuji_session* session, const sony2fuji_request& req, sony2fuji_gpu_mode mode) {
    setGpuMode(session, mode);
    sony2fuji_buffer out{};
    const auto status = sony2fuji_process(session, &req, &out);
    sony2fuji_release_buffer(&out);
    return status;
}

// Runtime device OOM steps down T0 -> T1 -> T2; with every GPU tier exhausted Auto renders on the CPU
// and Force fails, both reporting fallback reason 15 (VRAM budget) and T3 with two retries.
void deviceOomStepDown(sony2fuji_session* session, const sony2fuji_request& req) {
    setDeviceOomTiers("0");
    assert(processWithMode(session, req, SONY2FUJI_GPU_FORCE) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_D3D11);
    auto report = executionReport(session);
    assert(report.tier == SONY2FUJI_GPU_TIER_PARTIAL_RESIDENT && report.planned_tier == SONY2FUJI_GPU_TIER_RESIDENT);
    assert(report.retries == 1 && report.band_height > 0);

    setDeviceOomTiers("01");
    assert(processWithMode(session, req, SONY2FUJI_GPU_FORCE) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_D3D11);
    assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_NONE);
    report = executionReport(session);
    assert(report.tier == SONY2FUJI_GPU_TIER_BANDED && report.planned_tier == SONY2FUJI_GPU_TIER_RESIDENT);
    assert(report.retries == 2 && report.band_height > 0);

    setDeviceOomTiers("012");
    assert(processWithMode(session, req, SONY2FUJI_GPU_FORCE) == SONY2FUJI_STATUS_UNSUPPORTED);
    assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_FORCE_GPU);
    assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_VRAM_BUDGET);
    report = executionReport(session);
    assert(report.tier == SONY2FUJI_GPU_TIER_CPU && report.planned_tier == SONY2FUJI_GPU_TIER_RESIDENT);
    assert(report.retries == 2 && report.band_height == 0);

    assert(processWithMode(session, req, SONY2FUJI_GPU_AUTO) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_CPU);
    assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_VRAM_BUDGET);
    assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_NONE);
    report = executionReport(session);
    assert(report.tier == SONY2FUJI_GPU_TIER_CPU && report.retries == 2);

    // The device stays healthy: with the switch off the next render is T0 on D3D11 again.
    setDeviceOomTiers("");
    assert(processWithMode(session, req, SONY2FUJI_GPU_FORCE) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_D3D11);
    report = executionReport(session);
    assert(report.tier == SONY2FUJI_GPU_TIER_RESIDENT && report.retries == 0);
}
#endif

} // namespace

int main() {
    assert(sony2fuji_session_get_gpu_fallback_reason(nullptr) == SONY2FUJI_GPU_FALLBACK_NONE);
    assert(std::strcmp(sony2fuji_session_get_gpu_error(nullptr), "") == 0);

    sony2fuji_session* session = nullptr;
    assert(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_set_processing_version(session, SONY2FUJI_PROCESSING_BASIC_V3) == SONY2FUJI_STATUS_OK);

    std::vector<uint8_t> pixels(16 * 16 * 4, 255);
    for (size_t i = 0; i < 16 * 16; ++i) {
        pixels[i * 4 + 0] = 128;
        pixels[i * 4 + 1] = 128;
        pixels[i * 4 + 2] = 128;
    }
    const auto bufferReq = makeBufferRequest(pixels, 16, 16, SONY2FUJI_INPUT_BUFFER);
    const auto displayReq = makeBufferRequest(pixels, 16, 16, SONY2FUJI_INPUT_DISPLAY_BUFFER);

    // 1. Display buffer (JPEG/PNG/HEIC/TIFF) runs on GPU when a native backend is available.
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    {
        setGpuMode(session, SONY2FUJI_GPU_AUTO);
        sony2fuji_buffer out{};
        assert(sony2fuji_process(session, &displayReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        if (rawlabtest::nativeGpuAvailable()) {
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
            assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_NONE);
            setGpuMode(session, SONY2FUJI_GPU_FORCE);
            assert(sony2fuji_process(session, &displayReq, &out) == SONY2FUJI_STATUS_OK);
            sony2fuji_release_buffer(&out);
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
            assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_NONE);
        } else {
            assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_CPU);
            const auto reason = sony2fuji_session_get_gpu_fallback_reason(session);
            assert(reason == SONY2FUJI_GPU_FALLBACK_GPU_DISABLED ||
                   reason == SONY2FUJI_GPU_FALLBACK_NO_ADAPTER);
        }
    }
#else
    expectFallback(session, displayReq,
                   SONY2FUJI_GPU_FALLBACK_GPU_DISABLED,
                   SONY2FUJI_GPU_FALLBACK_GPU_DISABLED,
                   "display_input_no_backend");
#endif

    // 2. BasicV3 tone controls run on GPU when a native backend is available.
    resetAllSessionControls(session);
    {
        sony2fuji_tone_controls_config tc{SONY2FUJI_TONE_CONTROLS_CONFIG_VERSION, sizeof(tc), 0.4f, 0.f, 0.f};
        assert(sony2fuji_session_set_tone_controls(session, &tc) == SONY2FUJI_STATUS_OK);
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
        setGpuMode(session, SONY2FUJI_GPU_AUTO);
        sony2fuji_buffer out{};
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        if (rawlabtest::nativeGpuAvailable()) {
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
            assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_NONE);
            setGpuMode(session, SONY2FUJI_GPU_FORCE);
            assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
            sony2fuji_release_buffer(&out);
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
        } else {
            assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_CPU);
            const auto reason = sony2fuji_session_get_gpu_fallback_reason(session);
            assert(reason == SONY2FUJI_GPU_FALLBACK_GPU_DISABLED ||
                   reason == SONY2FUJI_GPU_FALLBACK_NO_ADAPTER ||
                   reason == SONY2FUJI_GPU_FALLBACK_COOLDOWN);
        }
#else
        // 无 GPU 后端时 BasicV3 控件把整条链留在 CPU，回退原因报告具体算子而不是 GPU_DISABLED。
        expectFallback(session, bufferReq,
                       SONY2FUJI_GPU_FALLBACK_BASIC_V3_CONTROLS,
                       SONY2FUJI_GPU_FALLBACK_BASIC_V3_CONTROLS,
                       "basic_v3_controls");
#endif
    }

    // 3. Atmosphere (clarity/dehaze) runs on GPU when a native backend is available.
    resetAllSessionControls(session);
    {
        sony2fuji_atmosphere_config atmo{SONY2FUJI_ATMOSPHERE_CONFIG_VERSION, sizeof(atmo), 0.4f, 0.f};
        assert(sony2fuji_session_set_atmosphere(session, &atmo) == SONY2FUJI_STATUS_OK);
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
        setGpuMode(session, SONY2FUJI_GPU_AUTO);
        sony2fuji_buffer out{};
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        if (rawlabtest::nativeGpuAvailable()) {
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
            assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_NONE);
            setGpuMode(session, SONY2FUJI_GPU_FORCE);
            assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
            sony2fuji_release_buffer(&out);
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
        } else {
            assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_CPU);
            const auto reason = sony2fuji_session_get_gpu_fallback_reason(session);
            assert(reason == SONY2FUJI_GPU_FALLBACK_GPU_DISABLED ||
                   reason == SONY2FUJI_GPU_FALLBACK_NO_ADAPTER ||
                   reason == SONY2FUJI_GPU_FALLBACK_COOLDOWN);
        }
#else
        expectFallback(session, bufferReq,
                       SONY2FUJI_GPU_FALLBACK_ATMOSPHERE,
                       SONY2FUJI_GPU_FALLBACK_ATMOSPHERE,
                       "atmosphere");
#endif
    }

    // 4. GPU-supported channel curves run on native GPU; precision-limited channel curve falls back with CURVES.
    resetAllSessionControls(session);
    {
        sony2fuji_tone_curve_set_config curves{};
        curves.version = SONY2FUJI_TONE_CURVE_SET_CONFIG_VERSION;
        curves.struct_size = sizeof(curves);
        for (auto& c : curves.curves) {
            c.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
            c.struct_size = sizeof(c);
            c.mode = SONY2FUJI_CURVE_LEGACY;
        }
        curves.curves[1].mode = SONY2FUJI_CURVE_CUSTOM;
        curves.curves[1].count = 3;
        curves.curves[1].points[0] = {0.0, 0.0};
        curves.curves[1].points[1] = {0.5, 0.6};
        curves.curves[1].points[2] = {1.0, 1.0};
        assert(sony2fuji_session_set_tone_curves(session, &curves) == SONY2FUJI_STATUS_OK);
        if (rawlabtest::nativeGpuAvailable()) {
            setGpuMode(session, SONY2FUJI_GPU_FORCE);
            sony2fuji_buffer out{};
            assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
            sony2fuji_release_buffer(&out);
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
            assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_NONE);
        }

        curves.curves[1].count = 4;
        curves.curves[1].points[0] = {0.0, 0.0};
        curves.curves[1].points[1] = {0.5, 0.1};
        curves.curves[1].points[2] = {std::nextafter(0.5, 1.0), 0.9};
        curves.curves[1].points[3] = {1.0, 1.0};
        assert(sony2fuji_session_set_tone_curves(session, &curves) == SONY2FUJI_STATUS_OK);
        expectFallback(session, bufferReq,
                       SONY2FUJI_GPU_FALLBACK_CURVES,
                       SONY2FUJI_GPU_FALLBACK_CURVES,
                       "curves");
    }

    // 5. C5 wavelet denoise: runs on GPU when native GPU is available; no-GPU build rejects Force with C5_WAVELET.
    resetAllSessionControls(session);
    {
        sony2fuji_wavelet_denoise_config wavelet{};
        wavelet.version = SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION;
        wavelet.struct_size = sizeof(wavelet);
        wavelet.enabled = 1;
        wavelet.luma = 12.f;
        wavelet.chroma = 50.f;
        wavelet.coarse = 50.f;
        assert(sony2fuji_session_set_wavelet_denoise(session, &wavelet) == SONY2FUJI_STATUS_OK);

#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_GLES)
        setGpuMode(session, SONY2FUJI_GPU_AUTO);
        sony2fuji_buffer out{};
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_NONE);
        if (rawlabtest::nativeGpuAvailable()) {
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
            assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_NONE);
            setGpuMode(session, SONY2FUJI_GPU_FORCE);
            assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
            sony2fuji_release_buffer(&out);
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
            assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_NONE);
            assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_NONE);
        } else {
            assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_CPU);
        }
#else
        setGpuMode(session, SONY2FUJI_GPU_FORCE);
        sony2fuji_buffer out{};
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_UNSUPPORTED);
        sony2fuji_release_buffer(&out);
        assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_FORCE_GPU);
        assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_C5_WAVELET);

        setGpuMode(session, SONY2FUJI_GPU_AUTO);
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_NONE);
        assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_CPU);
#endif
    }

    // 6. Active geometry: Metal/D3D11/GLES support non-ROI geometry on Force GPU; no-GPU rejects with GEOMETRY.
    resetAllSessionControls(session);
    {
        sony2fuji_geometry_config geom{};
        geom.version = SONY2FUJI_GEOMETRY_CONFIG_VERSION;
        geom.struct_size = sizeof(geom);
        geom.crop_width = 1.f;
        geom.crop_height = 1.f;
        geom.straighten_degrees = 12.f;
        assert(sony2fuji_session_set_geometry(session, &geom) == SONY2FUJI_STATUS_OK);
        setGpuMode(session, SONY2FUJI_GPU_FORCE);
        sony2fuji_buffer out{};
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_GLES)
        if (rawlabtest::nativeGpuAvailable()) {
            assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
            sony2fuji_release_buffer(&out);
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
            assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_NONE);
            assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_NONE);
        } else {
            assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_UNSUPPORTED);
            sony2fuji_release_buffer(&out);
            assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_FORCE_GPU);
            const auto reason = sony2fuji_session_get_gpu_fallback_reason(session);
            assert(reason == SONY2FUJI_GPU_FALLBACK_GPU_DISABLED ||
                   reason == SONY2FUJI_GPU_FALLBACK_NO_ADAPTER ||
                   reason == SONY2FUJI_GPU_FALLBACK_COOLDOWN);
        }
#else
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_UNSUPPORTED);
        sony2fuji_release_buffer(&out);
        assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_FORCE_GPU);
        assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_GEOMETRY);
#endif
    }

    // 7. Resetting back to GPU-capable controls clears Force GPU / fallback state.
    resetAllSessionControls(session);
    setGpuMode(session, SONY2FUJI_GPU_AUTO);
    {
        sony2fuji_buffer out{};
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_NONE);
        if (rawlabtest::nativeGpuAvailable()) {
            assert(sony2fuji_session_get_last_backend(session) == rawlabtest::nativeBackend);
            assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_NONE);
            assert(std::strcmp(sony2fuji_session_get_gpu_error(session), "") == 0);
        } else {
            assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_CPU);
            const auto reason = sony2fuji_session_get_gpu_fallback_reason(session);
            assert(reason == SONY2FUJI_GPU_FALLBACK_GPU_DISABLED ||
                   reason == SONY2FUJI_GPU_FALLBACK_NO_ADAPTER ||
                   reason == SONY2FUJI_GPU_FALLBACK_COOLDOWN);
        }
    }

    // 8. Non-GPU control diagnostics survive an HSL probe without clearing or leaking errors.
    resetAllSessionControls(session);
    {
        sony2fuji_tone_curve_set_config curves{};
        curves.version = SONY2FUJI_TONE_CURVE_SET_CONFIG_VERSION;
        curves.struct_size = sizeof(curves);
        for (auto& c : curves.curves) {
            c.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
            c.struct_size = sizeof(c);
            c.mode = SONY2FUJI_CURVE_LEGACY;
        }
        curves.curves[1].mode = SONY2FUJI_CURVE_CUSTOM;
        curves.curves[1].count = 4;
        curves.curves[1].points[0] = {0.0, 0.0};
        curves.curves[1].points[1] = {0.5, 0.1};
        curves.curves[1].points[2] = {std::nextafter(0.5, 1.0), 0.9};
        curves.curves[1].points[3] = {1.0, 1.0};
        assert(sony2fuji_session_set_tone_curves(session, &curves) == SONY2FUJI_STATUS_OK);
        setGpuMode(session, SONY2FUJI_GPU_AUTO);
        sony2fuji_buffer out{};
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_CURVES);

        sony2fuji_hsl_probe* probe = nullptr;
        assert(sony2fuji_session_create_hsl_probe(session, &bufferReq, 1, 1, &probe) == SONY2FUJI_STATUS_OK);
        sony2fuji_hsl_probe_destroy(probe);
        assert(sony2fuji_session_get_gpu_fallback_reason(session) == SONY2FUJI_GPU_FALLBACK_CURVES);
        assert(sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_NONE);
    }

    // 9. GPU execution-tier report (#933 G5). A render that never reached the planner reports NOT_PLANNED.
    {
        static_assert(SONY2FUJI_GPU_FALLBACK_VRAM_BUDGET == 15, "fallback reason 15 is VRAM budget");
        sony2fuji_gpu_execution_report_v1 report{};
        report.version = SONY2FUJI_GPU_EXECUTION_REPORT_V1_VERSION;
        report.struct_size = sizeof(report);
        assert(sony2fuji_session_get_gpu_execution_report(nullptr, &report) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        assert(sony2fuji_session_get_gpu_execution_report(session, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        report.struct_size = sizeof(report) - 1u;
        assert(sony2fuji_session_get_gpu_execution_report(session, &report) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        report.struct_size = sizeof(report);
        report.version = SONY2FUJI_GPU_EXECUTION_REPORT_V1_VERSION + 1u;
        assert(sony2fuji_session_get_gpu_execution_report(session, &report) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

        // Section 8 left the curves fallback in place: the chain ran on the CPU without a plan.
        assertNotPlanned(executionReport(session));
        resetAllSessionControls(session);
        setGpuMode(session, SONY2FUJI_GPU_OFF);
        sony2fuji_buffer out{};
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        assertNotPlanned(executionReport(session));
#if defined(SONY2FUJI_ENABLE_D3D11)
        if (rawlabtest::nativeGpuAvailable()) {
            setGpuMode(session, SONY2FUJI_GPU_FORCE);
            assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
            sony2fuji_release_buffer(&out);
            const auto planned = executionReport(session);
            assert(planned.tier == SONY2FUJI_GPU_TIER_RESIDENT && planned.planned_tier == SONY2FUJI_GPU_TIER_RESIDENT);
            assert(planned.retries == 0 && planned.band_height == 0 && planned.halo_rows == 0);
            assert(planned.work_width == 16u && planned.work_height == 16u);
            assert(planned.planned_peak_bytes > 0 && planned.budget_bytes > 0);
            // HSL probe must preserve the preceding render's execution report instead of wiping it to NOT_PLANNED.
            sony2fuji_hsl_probe* probe = nullptr;
            assert(sony2fuji_session_create_hsl_probe(session, &bufferReq, 1, 1, &probe) == SONY2FUJI_STATUS_OK);
            sony2fuji_hsl_probe_destroy(probe);
            const auto afterProbe = executionReport(session);
            assert(afterProbe.tier == planned.tier && afterProbe.planned_tier == planned.planned_tier &&
                   afterProbe.work_width == planned.work_width &&
                   afterProbe.planned_peak_bytes == planned.planned_peak_bytes);
            deviceOomStepDown(session, bufferReq);
        }
#elif defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES)
        // Metal and GLES do not plan tiers yet (#933 scope: Direct3D 11 first).
        setGpuMode(session, SONY2FUJI_GPU_AUTO);
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        assertNotPlanned(executionReport(session));
#endif
    }

    sony2fuji_session_destroy(session);
    std::cout << "PASS: gpu_diagnostics\n";
    return 0;
}
