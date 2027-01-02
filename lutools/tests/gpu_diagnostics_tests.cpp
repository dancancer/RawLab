#include "sony2fuji/auto_adjust.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "native_gpu_test_support.h"
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#if defined(__linux__) && !defined(__ANDROID__) && defined(SONY2FUJI_ENABLE_GLES)
#include "../../Shared/tests/linux_software_egl_dmabuf_probe.h"
#endif
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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

    setDeviceOomTiers("");
    assert(processWithMode(session, req, SONY2FUJI_GPU_FORCE) == SONY2FUJI_STATUS_OK);
    assert(sony2fuji_session_get_last_backend(session) == SONY2FUJI_BACKEND_D3D11);
    report = executionReport(session);
    assert(report.tier == SONY2FUJI_GPU_TIER_RESIDENT && report.retries == 0);
}
#endif

}

int main() {
    assert(sony2fuji_session_get_gpu_fallback_reason(nullptr) == SONY2FUJI_GPU_FALLBACK_NONE);
    assert(std::strcmp(sony2fuji_session_get_gpu_error(nullptr), "") == 0);
    assert(std::strcmp(sony2fuji_session_get_processing_error(nullptr), "") == 0);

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
        expectFallback(session, bufferReq,
                       SONY2FUJI_GPU_FALLBACK_BASIC_V3_CONTROLS,
                       SONY2FUJI_GPU_FALLBACK_BASIC_V3_CONTROLS,
                       "basic_v3_controls");
#endif
    }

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

        assertNotPlanned(executionReport(session));
        resetAllSessionControls(session);
        setGpuMode(session, SONY2FUJI_GPU_OFF);
        sony2fuji_buffer out{};
        assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        assertNotPlanned(executionReport(session));
#if defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES)
        if (rawlabtest::nativeGpuAvailable()) {
            setGpuMode(session, SONY2FUJI_GPU_FORCE);
            assert(sony2fuji_process(session, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
            sony2fuji_release_buffer(&out);
            const auto planned = executionReport(session);
            assert(planned.tier == SONY2FUJI_GPU_TIER_RESIDENT && planned.planned_tier == SONY2FUJI_GPU_TIER_RESIDENT);
            assert(planned.retries == 0 && planned.band_height == 0 && planned.halo_rows == 0);
            assert(planned.work_width == 16u && planned.work_height == 16u);
            assert(planned.planned_peak_bytes > 0 && planned.budget_bytes > 0);
            sony2fuji_hsl_probe* probe = nullptr;
            assert(sony2fuji_session_create_hsl_probe(session, &bufferReq, 1, 1, &probe) == SONY2FUJI_STATUS_OK);
            sony2fuji_hsl_probe_destroy(probe);
            const auto afterProbe = executionReport(session);
            assert(afterProbe.tier == planned.tier && afterProbe.planned_tier == planned.planned_tier &&
                   afterProbe.work_width == planned.work_width &&
                   afterProbe.planned_peak_bytes == planned.planned_peak_bytes);
#if defined(SONY2FUJI_ENABLE_D3D11)
            deviceOomStepDown(session, bufferReq);
#endif
        }
#endif
    }

    {
        resetAllSessionControls(session);
        setGpuMode(session, SONY2FUJI_GPU_OFF);
        const auto fixturePath = std::filesystem::path(__FILE__).parent_path() / "fixtures" / "bayer-demosaic.dng";
        assert(std::filesystem::is_regular_file(fixturePath));
        std::ifstream in(fixturePath, std::ios::binary);
        std::vector<char> rawBytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(rawBytes.size() > 1024);
        const auto truncPath = std::filesystem::temp_directory_path() / "rawlab_trunc_diag_test.arw";
        struct TempFileGuard {
            std::filesystem::path path;
            ~TempFileGuard() {
                std::error_code ec;
                std::filesystem::remove(path, ec);
            }
        } guard{truncPath};
        {
            std::ofstream out(truncPath, std::ios::binary | std::ios::trunc);
            out.write(rawBytes.data(), static_cast<std::streamsize>(rawBytes.size() - 128));
            assert(out.good());
        }
        const auto truncPathUtf8 = truncPath.u8string();
        const std::string truncPathStr(reinterpret_cast<const char*>(truncPathUtf8.data()), truncPathUtf8.size());
        sony2fuji_request rawReq{};
        rawReq.version = SONY2FUJI_REQUEST_VERSION;
        rawReq.struct_size = sizeof(rawReq);
        rawReq.input_type = SONY2FUJI_INPUT_RAW;
        rawReq.input_path = truncPathStr.c_str();
        rawReq.wb_mode = SONY2FUJI_WB_CAMERA;
        rawReq.temperature = 6500.f;
        rawReq.brightness = 1.f;
        rawReq.contrast = 1.f;
        rawReq.saturation = 1.f;
        rawReq.output_target = SONY2FUJI_TARGET_BUFFER;
        rawReq.output_format = SONY2FUJI_OUTPUT_RGBA8;
        rawReq.size_mode = SONY2FUJI_SIZE_NATIVE;
        rawReq.intent = SONY2FUJI_INTENT_FINAL;
        sony2fuji_buffer rawOut{};
        const auto truncStatus = sony2fuji_process(session, &rawReq, &rawOut);
        sony2fuji_release_buffer(&rawOut);
        assert(truncStatus == SONY2FUJI_STATUS_PROCESSING_ERROR || truncStatus == SONY2FUJI_STATUS_IO_ERROR);
        assert(std::strcmp(sony2fuji_session_x3f_error(session), "") == 0);
        const std::string procErr = sony2fuji_session_get_processing_error(session);
        assert(!procErr.empty());
        assert(procErr.find("raw_") != std::string::npos);
        assert(procErr.find("rawlab_trunc_diag_test") == std::string::npos);

        const auto missingWbUtf8 = (std::filesystem::temp_directory_path() / "rawlab_missing_wb_diag_test.arw").u8string();
        const std::string missingWbStr(reinterpret_cast<const char*>(missingWbUtf8.data()), missingWbUtf8.size());
        sony2fuji_recipe_wb_request wbReq{};
        wbReq.version = SONY2FUJI_RECIPE_WB_REQUEST_VERSION;
        wbReq.struct_size = sizeof(wbReq);
        wbReq.input_path = missingWbStr.c_str();
        wbReq.processing_version = SONY2FUJI_PROCESSING_BASIC_V3;
        wbReq.x3f_mode = SONY2FUJI_X3F_LEGACY;
        wbReq.exposure_mode = SONY2FUJI_EXPOSURE_PREVIEW;
        wbReq.recipe_active = 1;
        wbReq.recipe_strength = 1.0f;
        wbReq.custom_wb = 0;
        wbReq.temperature = 6500.0f;
        wbReq.tint = 10.0f;
        sony2fuji_recipe_wb_result wbRes{};
        wbRes.version = SONY2FUJI_RECIPE_WB_RESULT_VERSION;
        wbRes.struct_size = sizeof(wbRes);
        assert(sony2fuji_session_resolve_recipe_wb(session, &wbReq, &wbRes) == SONY2FUJI_STATUS_IO_ERROR);
        assert(std::strcmp(sony2fuji_session_get_processing_error(session), "") == 0);

        // Re-populate photo A's failure and verify estimateAutoAdjust also clears stale error text.
        sony2fuji_buffer rawOut2{};
        const auto truncStatus2 = sony2fuji_process(session, &rawReq, &rawOut2);
        sony2fuji_release_buffer(&rawOut2);
        assert(truncStatus2 == SONY2FUJI_STATUS_PROCESSING_ERROR || truncStatus2 == SONY2FUJI_STATUS_IO_ERROR);
        assert(std::strlen(sony2fuji_session_get_processing_error(session)) > 0);
        sony2fuji_request unsupportedAutoReq = rawReq;
        unsupportedAutoReq.wb_mode = SONY2FUJI_WB_TEMPERATURE;
        sony2fuji::AutoAdjustReport autoReport{};
        assert(sony2fuji::sessionEstimateAutoAdjust(
                   session, &unsupportedAutoReq, sony2fuji::AutoAdjustScene::Auto, autoReport) ==
               SONY2FUJI_STATUS_UNSUPPORTED);
        assert(std::strcmp(sony2fuji_session_get_processing_error(session), "") == 0);

        sony2fuji_buffer okOut{};
        assert(sony2fuji_process(session, &bufferReq, &okOut) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&okOut);
        assert(std::strcmp(sony2fuji_session_get_processing_error(session), "") == 0);
    }

    {
        resetAllSessionControls(session);
        const auto fixturePath = std::filesystem::path(__FILE__).parent_path() / "fixtures" / "bayer-demosaic.dng";
        assert(std::filesystem::is_regular_file(fixturePath));
        // UTF-8 byte sequences that fail MultiByteToWideChar(MB_ERR_INVALID_CHARS) under DBCS
        // code pages CP936 (E5 B9 + B4 31) and CP932 (E5 90 + 8D 31), and cannot round-trip via
        // WideCharToMultiByte under CP936, CP932, or CP1252 (non-BMP U+1F4F7 + Hangul).
        const std::string unicodeDirName =
            "rawlab_u8_2026\xE5\xB9\xB4" "10\xE6\x9C\x88_\xE5\x90\x8D" "1_\xF0\x9F\x93\xB7_test";
        const std::string unicodeFileName =
            "2026\xE5\xB9\xB4" "10\xE6\x9C\x88_\xE5\x90\x8D" "1_\xED\x95\x9C\xEA\xB8\x80_DSC0004.dng";
#if defined(_WIN32)
        for (const std::string& utf8Part : {unicodeDirName, unicodeFileName}) {
            for (const UINT cp : {936u, 932u}) {
                if (!::IsValidCodePage(cp)) continue;
                const int converted = ::MultiByteToWideChar(
                    cp, MB_ERR_INVALID_CHARS, utf8Part.data(), static_cast<int>(utf8Part.size()), nullptr, 0);
                assert(converted == 0 && ::GetLastError() == ERROR_NO_UNICODE_TRANSLATION);
            }
            const std::wstring wide = std::filesystem::u8path(utf8Part).wstring();
            for (const UINT cp : {936u, 932u, 1252u}) {
                if (!::IsValidCodePage(cp)) continue;
                BOOL usedDefault = FALSE;
                const int mbLen = ::WideCharToMultiByte(
                    cp, WC_NO_BEST_FIT_CHARS, wide.data(), static_cast<int>(wide.size()),
                    nullptr, 0, nullptr, &usedDefault);
                assert(mbLen > 0 && usedDefault == TRUE);
            }
        }
#endif
        const auto unicodeDir = std::filesystem::temp_directory_path() /
            std::filesystem::u8path(unicodeDirName);
        struct TempDirGuard {
            std::filesystem::path dir;
            ~TempDirGuard() {
                std::error_code ec;
                std::filesystem::remove_all(dir, ec);
            }
        } dirGuard{unicodeDir};
        std::filesystem::create_directories(unicodeDir);
        const auto unicodeFile = unicodeDir / std::filesystem::u8path(unicodeFileName);
        std::filesystem::copy_file(fixturePath, unicodeFile, std::filesystem::copy_options::overwrite_existing);
        const auto u8 = unicodeFile.u8string();
        const std::string u8Str(reinterpret_cast<const char*>(u8.data()), u8.size());

        sony2fuji_request unicodeReq{};
        unicodeReq.version = SONY2FUJI_REQUEST_VERSION;
        unicodeReq.struct_size = sizeof(unicodeReq);
        unicodeReq.input_type = SONY2FUJI_INPUT_RAW;
        unicodeReq.input_path = u8Str.c_str();
        unicodeReq.wb_mode = SONY2FUJI_WB_CAMERA;
        unicodeReq.temperature = 6500.f;
        unicodeReq.brightness = 1.f;
        unicodeReq.contrast = 1.f;
        unicodeReq.saturation = 1.f;
        unicodeReq.output_target = SONY2FUJI_TARGET_BUFFER;
        unicodeReq.output_format = SONY2FUJI_OUTPUT_RGBA8;
        unicodeReq.size_mode = SONY2FUJI_SIZE_NATIVE;
        unicodeReq.intent = SONY2FUJI_INTENT_FINAL;

        for (const auto mode : {SONY2FUJI_GPU_OFF, SONY2FUJI_GPU_AUTO}) {
            setGpuMode(session, mode);
            sony2fuji_buffer u8Out{};
            const auto st = sony2fuji_process(session, &unicodeReq, &u8Out);
            assert(st == SONY2FUJI_STATUS_OK);
            const auto expectedW = u8Out.width;
            const auto expectedH = u8Out.height;
            assert(expectedW > 0 && expectedH > 0);
            assert(std::strcmp(sony2fuji_session_get_processing_error(session), "") == 0);
            sony2fuji_release_buffer(&u8Out);

            sony2fuji_buffer switchOut{};
            assert(sony2fuji_process(session, &bufferReq, &switchOut) == SONY2FUJI_STATUS_OK);
            sony2fuji_release_buffer(&switchOut);

            sony2fuji_buffer returnOut{};
            const auto st2 = sony2fuji_process(session, &unicodeReq, &returnOut);
            assert(st2 == SONY2FUJI_STATUS_OK);
            assert(returnOut.width == expectedW && returnOut.height == expectedH);
            assert(std::strcmp(sony2fuji_session_get_processing_error(session), "") == 0);
            sony2fuji_release_buffer(&returnOut);
        }
    }

    sony2fuji_session_destroy(session);

#if defined(__linux__) && !defined(__ANDROID__) && defined(SONY2FUJI_ENABLE_GLES)
    if (const char* sw = std::getenv("LIBGL_ALWAYS_SOFTWARE"); sw && *sw && *sw != '0') {
        struct ScopedAllowSwReset {
            bool hadPrev = false;
            std::string prev;
            ScopedAllowSwReset() {
                if (const char* cur = std::getenv("RAWLAB_ALLOW_SOFTWARE_GLES")) {
                    hadPrev = true;
                    prev = cur;
                }
                ::unsetenv("RAWLAB_ALLOW_SOFTWARE_GLES");
            }
            ~ScopedAllowSwReset() {
                if (hadPrev) ::setenv("RAWLAB_ALLOW_SOFTWARE_GLES", prev.c_str(), 1);
                else ::unsetenv("RAWLAB_ALLOW_SOFTWARE_GLES");
            }
        } clearAllowSw;

        const bool expectSwDmabuf = rawlab::test::softwareEglExpectsDmabuf("gpu_diagnostics");
        const uint32_t dmabufBit = 1u << static_cast<uint32_t>(SONY2FUJI_GPU_SURFACE_LINUX_DMABUF);
        sony2fuji_gpu_surface_caps_v1 autoCaps{SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION, sizeof(autoCaps), 0u, 0u, 0};
        assert(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_AUTO, &autoCaps) == SONY2FUJI_STATUS_OK);
        assert((autoCaps.supported_surface_kinds & dmabufBit) == 0u);
        sony2fuji_gpu_surface_caps_v1 forceCaps{SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION, sizeof(forceCaps), 0u, 0u, 0};
        assert(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_FORCE, &forceCaps) == SONY2FUJI_STATUS_OK);
        if (expectSwDmabuf) {
            assert((forceCaps.supported_surface_kinds & dmabufBit) != 0u);
        } else {
            assert((forceCaps.supported_surface_kinds & dmabufBit) == 0u);
        }

        sony2fuji_session* swSess = nullptr;
        assert(sony2fuji_session_create(&swSess) == SONY2FUJI_STATUS_OK);
        sony2fuji_buffer out{};
        assert(sony2fuji_process(swSess, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        assert(out.data != nullptr && out.width == bufferReq.input_width && out.height == bufferReq.input_height);
        sony2fuji_release_buffer(&out);
        assert(sony2fuji_session_get_last_backend(swSess) == SONY2FUJI_BACKEND_CPU);

        setGpuMode(swSess, SONY2FUJI_GPU_FORCE);
        assert(sony2fuji_process(swSess, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        assert(out.data != nullptr && out.width == bufferReq.input_width && out.height == bufferReq.input_height);
        sony2fuji_release_buffer(&out);
        assert(sony2fuji_session_get_last_backend(swSess) == SONY2FUJI_BACKEND_GLES);

        setGpuMode(swSess, SONY2FUJI_GPU_AUTO);
        assert(sony2fuji_process(swSess, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        assert(sony2fuji_session_get_last_backend(swSess) == SONY2FUJI_BACKEND_CPU);

        ::setenv("RAWLAB_ALLOW_SOFTWARE_GLES", "1", 1);
        setGpuMode(swSess, SONY2FUJI_GPU_AUTO);
        assert(sony2fuji_process(swSess, &bufferReq, &out) == SONY2FUJI_STATUS_OK);
        sony2fuji_release_buffer(&out);
        assert(sony2fuji_session_get_last_backend(swSess) == SONY2FUJI_BACKEND_GLES);
        sony2fuji_session_destroy(swSess);
    }
#endif

    std::cout << "PASS: gpu_diagnostics\n";
    return 0;
}
