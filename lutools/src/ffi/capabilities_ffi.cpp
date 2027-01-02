#include "ffi/sony2fuji_c_internal.h"

#include "base/cpu_executor.h"
#include "codecs/hdr/jpeg_mpf.h"
#include "domain/color/photo_point_color.h"
#include "domain/effects/wavelet_denoise.h"
#include "pipeline/sdr/gpu_capabilities.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>

using sony2fuji::ffi_detail::toCoreGpuMode;
using sony2fuji::ffi_detail::toCoreParametricCurveConfig;
using sony2fuji::ffi_detail::toCoreToneCurveConfig;
using sony2fuji::ffi_detail::toCoreToneCurveSetV3;

static_assert(static_cast<int>(sony2fuji::ToneCurveAlgorithm::PerChannel) == SONY2FUJI_CURVE_ALGORITHM_PER_CHANNEL);
static_assert(static_cast<int>(sony2fuji::ToneCurveAlgorithm::HuePreserving) == SONY2FUJI_CURVE_ALGORITHM_HUE_PRESERVING);

static_assert(static_cast<int>(sony2fuji::GpuFallbackReason::VramBudget) == SONY2FUJI_GPU_FALLBACK_VRAM_BUDGET);
static_assert(static_cast<int>(sony2fuji::GpuExecutionTier::Resident) == SONY2FUJI_GPU_TIER_RESIDENT);
static_assert(static_cast<int>(sony2fuji::GpuExecutionTier::PartialResident) == SONY2FUJI_GPU_TIER_PARTIAL_RESIDENT);
static_assert(static_cast<int>(sony2fuji::GpuExecutionTier::Banded) == SONY2FUJI_GPU_TIER_BANDED);
static_assert(static_cast<int>(sony2fuji::GpuExecutionTier::Unsupported) == SONY2FUJI_GPU_TIER_CPU);
static_assert(sizeof(sony2fuji_capture_sharpening_report_v1) == 72u);
static_assert(static_cast<int>(sony2fuji::CaptureSharpeningAutoSource::None) == SONY2FUJI_CAPTURE_SHARPENING_AUTO_NONE);
static_assert(static_cast<int>(sony2fuji::CaptureSharpeningAutoSource::ExifDiffractionAndImage) == SONY2FUJI_CAPTURE_SHARPENING_AUTO_EXIF_AND_IMAGE);
static_assert(static_cast<int>(sony2fuji::CaptureSharpeningAutoSource::ExifDiffractionOnly) == SONY2FUJI_CAPTURE_SHARPENING_AUTO_EXIF_ONLY);
static_assert(static_cast<int>(sony2fuji::CaptureSharpeningAutoSource::ImageOnly) == SONY2FUJI_CAPTURE_SHARPENING_AUTO_IMAGE_ONLY);
static_assert(static_cast<int>(sony2fuji::CaptureSharpeningAutoSource::FallbackBaseline) == SONY2FUJI_CAPTURE_SHARPENING_AUTO_FALLBACK);

int32_t sony2fuji_hdr_camera_ai_available(void) {
    return sony2fuji::Pipeline::hdrCameraAiAvailable() ? 1 : 0;
}

sony2fuji_status sony2fuji_session_get_viewport_roi_result(
    const sony2fuji_session* handle,
    sony2fuji_viewport_roi_result* out_result
) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !out_result ||
        out_result->struct_size < sizeof(sony2fuji_viewport_roi_result)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint32_t size = out_result->struct_size;
    std::memset(out_result, 0, size);
    out_result->struct_size = size;
    const auto r = lease.constRaw()->pipeline.viewportRoiResult();
    out_result->active = r.active ? 1u : 0u;
    out_result->native_x0 = r.nativeX0;
    out_result->native_y0 = r.nativeY0;
    out_result->native_x1 = r.nativeX1;
    out_result->native_y1 = r.nativeY1;
    out_result->full_native_width = r.fullNativeWidth;
    out_result->full_native_height = r.fullNativeHeight;
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_render_backend sony2fuji_session_get_last_backend(const sony2fuji_session* handle) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_BACKEND_CPU;
    return static_cast<sony2fuji_render_backend>(lease.constRaw()->pipeline.lastBackend());
}

sony2fuji_unsupported_reason sony2fuji_session_get_unsupported_reason(const sony2fuji_session* handle) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_UNSUPPORTED_NONE;
    return static_cast<sony2fuji_unsupported_reason>(lease.constRaw()->pipeline.unsupportedReason());
}

sony2fuji_gpu_fallback_reason sony2fuji_session_get_gpu_fallback_reason(const sony2fuji_session* handle) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_GPU_FALLBACK_NONE;
    return static_cast<sony2fuji_gpu_fallback_reason>(lease.constRaw()->pipeline.gpuFallbackReason());
}

sony2fuji_status sony2fuji_session_get_gpu_execution_report(
    const sony2fuji_session* handle,
    sony2fuji_gpu_execution_report_v1* out_report
) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !out_report ||
        out_report->version != SONY2FUJI_GPU_EXECUTION_REPORT_V1_VERSION ||
        out_report->struct_size < sizeof(sony2fuji_gpu_execution_report_v1)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint32_t size = out_report->struct_size;
    std::memset(out_report, 0, size);
    out_report->version = SONY2FUJI_GPU_EXECUTION_REPORT_V1_VERSION;
    out_report->struct_size = size;
    const sony2fuji::GpuExecutionReport report = lease.constRaw()->pipeline.gpuExecutionReport();
    if (!report.planned) {
        out_report->tier = SONY2FUJI_GPU_TIER_NOT_PLANNED;
        out_report->planned_tier = SONY2FUJI_GPU_TIER_NOT_PLANNED;
        return SONY2FUJI_STATUS_OK;
    }
    out_report->tier = static_cast<sony2fuji_gpu_execution_tier>(report.tier);
    out_report->planned_tier = static_cast<sony2fuji_gpu_execution_tier>(report.plannedTier);
    out_report->retries = report.retries;
    out_report->band_height = report.bandRows;
    out_report->halo_rows = report.haloRows;
    out_report->work_width = report.workWidth;
    out_report->work_height = report.workHeight;
    out_report->planned_peak_bytes = report.plannedPeakBytes;
    out_report->budget_bytes = report.budgetBytes;
    return SONY2FUJI_STATUS_OK;
}

const char* sony2fuji_session_get_gpu_error(const sony2fuji_session* handle) {
    thread_local std::string snapshot;
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return "";
    try {
        snapshot = lease.constRaw()->pipeline.gpuError();
        return snapshot.c_str();
    } catch (...) { return ""; }
}

const char* sony2fuji_session_get_processing_error(const sony2fuji_session* handle) {
    thread_local std::string snapshot;
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return "";
    try {
        snapshot = lease.constRaw()->pipeline.processingError();
        return snapshot.c_str();
    } catch (...) { return ""; }
}

uint64_t sony2fuji_session_get_raw_decode_count(const sony2fuji_session* handle) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return 0;
    return lease.constRaw()->pipeline.rawDecodeCount();
}

sony2fuji_status sony2fuji_session_set_gpu_config(sony2fuji_session* handle, const sony2fuji_gpu_config* config) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_GPU_CONFIG_VERSION || config->struct_size < sizeof(sony2fuji_gpu_config)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        lease.raw()->pipeline.setGpuConfig(toCoreGpuMode(config->mode));
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) { return SONY2FUJI_STATUS_OUT_OF_MEMORY; }
    catch (...) { return SONY2FUJI_STATUS_PROCESSING_ERROR; }
}

sony2fuji_status sony2fuji_session_set_processing_version(sony2fuji_session* handle, sony2fuji_processing_version version) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(lease.raw()->pipeline.setProcessingVersion(static_cast<sony2fuji::ProcessingVersion>(version)));
}

int32_t sony2fuji_x3f_available(void) {
    return sony2fuji::Pipeline::x3fAvailable() ? 1 : 0;
}

sony2fuji_status sony2fuji_x3f_default_mode(const char* input_path, sony2fuji_x3f_mode* mode) {
    if (!mode) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji::X3fMode coreMode = sony2fuji::X3fMode::Legacy;
    const auto status = sony2fuji::Pipeline::x3fDefaultMode(input_path, coreMode);
    if (status == sony2fuji::RenderStatus::Ok) *mode = static_cast<sony2fuji_x3f_mode>(coreMode);
    return toFfiStatus(status);
}

int32_t sony2fuji_is_normal_x3f(const char* input_path, sony2fuji_x3f_mode mode) {
    if (mode != SONY2FUJI_X3F_LEGACY && mode != SONY2FUJI_X3F_NORMAL) return 0;
    return sony2fuji::Pipeline::isNormalX3f(input_path, static_cast<sony2fuji::X3fMode>(mode)) ? 1 : 0;
}

int32_t sony2fuji_inspect_sdr_jpeg_mpf(const char* path) {
    if (!path || !*path) return -1;
    try {
        return sony2fuji::inspectSdrJpegMpf(std::filesystem::u8path(path));
    } catch (...) {
        return -1;
    }
}

sony2fuji_status sony2fuji_session_set_x3f_mode(sony2fuji_session* handle, sony2fuji_x3f_mode mode) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || (mode != SONY2FUJI_X3F_LEGACY && mode != SONY2FUJI_X3F_NORMAL)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.setX3fMode(static_cast<sony2fuji::X3fMode>(mode)));
}

const char* sony2fuji_session_x3f_error(const sony2fuji_session* handle) {
    thread_local std::string snapshot;
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return "Invalid session";
    try {
        snapshot = lease.constRaw()->pipeline.x3fError();
        return snapshot.c_str();
    } catch (...) { return "Invalid session"; }
}

sony2fuji_status sony2fuji_session_set_raw_exposure_mode(sony2fuji_session* handle, sony2fuji_raw_exposure_mode mode) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || mode < SONY2FUJI_EXPOSURE_SCENE || mode > SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    lease.raw()->pipeline.setRawExposureMode(static_cast<sony2fuji::RawExposureMode>(mode));
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_session_set_raw_noise_reduction(sony2fuji_session* handle, int32_t level) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || level < 0 || level > 2) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    lease.raw()->pipeline.setRawNoiseReduction(level);
    return SONY2FUJI_STATUS_OK;
}

int32_t sony2fuji_ai_available(void) { return sony2fuji::Pipeline::aiAvailable() ? 1 : 0; }
int32_t sony2fuji_ai_hardware_available(void) { return sony2fuji::Pipeline::aiHardwareAvailable() ? 1 : 0; }

const char* sony2fuji_ai_get_devices(void) {
    thread_local std::string result;
    try {
        result = sony2fuji::Pipeline::aiDevicesJson();
        return result.c_str();
    } catch (...) {
        return "{\"version\":1,\"devices\":[],\"recommended_id\":\"\",\"error\":\"Device enumeration failed\"}";
    }
}

sony2fuji_status sony2fuji_session_set_ai_device(sony2fuji_session* handle, const char* device_id) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(lease.raw()->pipeline.setAiDevice(device_id));
}

const char* sony2fuji_session_get_ai_diagnostics(const sony2fuji_session* handle) {
    thread_local std::string snapshot;
    SessionLease lease;
    try {
        if (SessionLease::acquire(handle, lease)) {
            snapshot = lease.constRaw()->pipeline.aiDiagnosticsJson();
            return snapshot.c_str();
        }
    } catch (...) { return "{\"version\":1,\"error\":\"Diagnostic snapshot unavailable\"}"; }
    return "{\"version\":1,\"logs\":[]}";
}

sony2fuji_status sony2fuji_session_set_ai_denoise(sony2fuji_session* handle, const sony2fuji_ai_denoise_config* config) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_AI_DENOISE_CONFIG_VERSION || config->struct_size < sizeof(*config) ||
        (config->enabled != 0 && config->enabled != 1) ||
        config->backend < SONY2FUJI_AI_CPU || config->backend > SONY2FUJI_AI_DIRECTML ||
        (config->enabled && (!config->model_directory || !*config->model_directory || !config->cache_directory || !*config->cache_directory))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::AiDenoiseConfig coreConfig{
            config->enabled != 0,
            static_cast<sony2fuji::AiBackendPreference>(config->backend),
            config->model_directory ? config->model_directory : "",
            config->cache_directory ? config->cache_directory : ""
        };
        return toFfiStatus(lease.raw()->pipeline.setAiDenoise(coreConfig));
    } catch (const std::bad_alloc&) { return SONY2FUJI_STATUS_OUT_OF_MEMORY; }
    catch (...) { return SONY2FUJI_STATUS_PROCESSING_ERROR; }
}

const char* sony2fuji_session_get_ai_error(const sony2fuji_session* handle) {
    thread_local std::string snapshot;
    SessionLease lease;
    try {
        if (SessionLease::acquire(handle, lease)) {
            snapshot = lease.constRaw()->pipeline.aiError();
            return snapshot.c_str();
        }
    } catch (...) { return ""; }
    return "";
}

const char* sony2fuji_session_get_ai_backend(const sony2fuji_session* handle) {
    thread_local std::string snapshot;
    SessionLease lease;
    try {
        if (SessionLease::acquire(handle, lease)) {
            snapshot = lease.constRaw()->pipeline.aiBackend();
            return snapshot.c_str();
        }
    } catch (...) { return ""; }
    return "";
}

sony2fuji_status sony2fuji_session_set_chroma_denoise(sony2fuji_session* handle, int32_t mode) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(lease.raw()->pipeline.setChromaDenoise(mode));
}

int32_t sony2fuji_wavelet_denoise_available(void) {
    return sony2fuji::waveletDenoiseAvailable() ? 1 : 0;
}

sony2fuji_status sony2fuji_session_set_wavelet_denoise(sony2fuji_session* handle, const sony2fuji_wavelet_denoise_config* config) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION || config->struct_size < sizeof(*config) ||
        (config->enabled != 0 && config->enabled != 1)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.setWaveletDenoise(config->enabled != 0, config->luma, config->chroma, config->coarse));
}

sony2fuji_status sony2fuji_session_get_raw_noise_reduction_support(const sony2fuji_session* handle, int32_t* supported) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !supported) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(lease.constRaw()->pipeline.getRawNoiseReductionSupport(*supported));
}

sony2fuji_status sony2fuji_session_get_raw_exposure(const sony2fuji_session* handle, float* baseline_ev, float* metadata_ev) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !baseline_ev || !metadata_ev) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(lease.constRaw()->pipeline.getRawExposure(*baseline_ev, *metadata_ev));
}

sony2fuji_status sony2fuji_session_get_raw_white_balance(const sony2fuji_session* handle, float* temperature, float* tint) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !temperature || !tint) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(lease.constRaw()->pipeline.getRawWhiteBalance(*temperature, *tint));
}

sony2fuji_status sony2fuji_session_get_effective_raw_white_balance(
    const sony2fuji_session* handle, float* temperature, float* tint
) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !temperature || !tint) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(lease.constRaw()->pipeline.getEffectiveRawWhiteBalance(*temperature, *tint));
}

sony2fuji_status sony2fuji_session_get_raw_source_info(
    const sony2fuji_session* handle,
    sony2fuji_raw_source_info_v1* out_info
) {
    if (!out_info ||
        out_info->version != SONY2FUJI_RAW_SOURCE_INFO_VERSION ||
        out_info->struct_size != sizeof(*out_info)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    out_info->cfa_kind = SONY2FUJI_RAW_CFA_UNKNOWN;
    out_info->capabilities = 0;
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji::RawCfaKind cfaKind = sony2fuji::RawCfaKind::Unknown;
    uint32_t capabilities = 0;
    const auto status = lease.constRaw()->pipeline.getRawSourceInfo(cfaKind, capabilities);
    if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
    out_info->cfa_kind = static_cast<sony2fuji_raw_cfa_kind>(cfaKind);
    out_info->capabilities = capabilities;
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sample_tone_curve(const sony2fuji_tone_curve_config* config, const double* x, double* y, uint32_t count) {
    sony2fuji::ToneCurveConfig coreConfig;
    if (!config || !toCoreToneCurveConfig(*config, coreConfig)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(sony2fuji::Pipeline::sampleToneCurve(coreConfig, x, y, count));
}

sony2fuji_status sony2fuji_sample_tone_curve_v2(
    const sony2fuji_tone_curve_config* config,
    const sony2fuji_tone_curve_parametric_config* parametric,
    const double* x,
    double* y,
    uint32_t count
) {
    sony2fuji::ToneCurveConfig coreConfig;
    if (!config || !toCoreToneCurveConfig(*config, coreConfig)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji::ToneCurveParametricConfig coreParametric;
    if (parametric && !toCoreParametricCurveConfig(*parametric, coreParametric)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(sony2fuji::Pipeline::sampleToneCurveV2(
        coreConfig, parametric ? &coreParametric : nullptr, x, y, count));
}

sony2fuji_tone_curve_algorithm sony2fuji_default_new_tone_curve_algorithm(void) {
    return static_cast<sony2fuji_tone_curve_algorithm>(sony2fuji::defaultNewToneCurveAlgorithm());
}

sony2fuji_status sony2fuji_sample_tone_curve_v3(
    const sony2fuji_tone_curve_set_v3_config* config,
    uint32_t channel,
    int32_t include_parametric,
    const double* x,
    double* y,
    uint32_t count
) {
    if (!config || (include_parametric != 0 && include_parametric != 1)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji::ffi_detail::CoreToneCurveSetV3 coreSet;
    if (!toCoreToneCurveSetV3(*config, coreSet)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(sony2fuji::Pipeline::sampleToneCurveV3(
        coreSet.curves,
        coreSet.parametric,
        coreSet.algorithm,
        coreSet.applyToLuminosity,
        coreSet.sCurve,
        channel,
        include_parametric != 0,
        x,
        y,
        count));
}

sony2fuji_status sony2fuji_session_get_geometry_size(const sony2fuji_session* handle, uint32_t* width, uint32_t* height) {
    if (width) *width = 0;
    if (height) *height = 0;
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !width || !height) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(lease.constRaw()->pipeline.getGeometrySize(*width, *height));
}

sony2fuji_status sony2fuji_session_set_cancellation_callback(
    sony2fuji_session* handle, sony2fuji_cancel_callback callback, void* context
) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    lease.raw()->pipeline.setCancellation(callback, context);
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_session_set_hdr_progress_callback(
    sony2fuji_session* handle, sony2fuji_hdr_progress_callback callback, void* context
) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    lease.raw()->pipeline.setHdrProgress(callback, context);
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_session_supports_fast_full_res_gpu(
    sony2fuji_session* handle,
    const sony2fuji_fast_gpu_query_v1* query,
    const char* edit_state_json,
    int32_t* out_supported
) {
    if (out_supported) {
        *out_supported = 0;
    }
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !query || !out_supported ||
        query->version != SONY2FUJI_FAST_GPU_QUERY_V1_VERSION ||
        query->struct_size < sizeof(*query)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::Pipeline::FastFullResGpuQuery coreQuery{};
        coreQuery.inputType = static_cast<sony2fuji::RenderInputType>(query->input_type);
        coreQuery.inputWidth = query->input_width;
        coreQuery.inputHeight = query->input_height;
        coreQuery.maxPixels = query->max_pixels;
        coreQuery.inputPath = query->input_path ? query->input_path : "";
        bool supported = false;
        const auto status = lease.raw()->pipeline.supportsFastFullResGpu(coreQuery, edit_state_json, supported);
        if (status != sony2fuji::RenderStatus::Ok) {
            return toFfiStatus(status);
        }
        *out_supported = supported ? 1 : 0;
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_point_color_preview_swatch(
    float src_hue,
    float src_saturation,
    float src_luminance,
    float hue_shift,
    float saturation_shift,
    float luminance_shift,
    float* out_src_rgb,
    float* out_shifted_rgb
) {
    if (!out_src_rgb || !out_shifted_rgb) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (!std::isfinite(src_hue) || src_hue < 0.0f || src_hue >= 360.0f ||
        !std::isfinite(src_saturation) || src_saturation < 0.0f || src_saturation > 1.0f ||
        !std::isfinite(src_luminance) || src_luminance < 0.0f || src_luminance > 1.0f ||
        !std::isfinite(hue_shift) || hue_shift < -100.0f || hue_shift > 100.0f ||
        !std::isfinite(saturation_shift) || saturation_shift < -100.0f || saturation_shift > 100.0f ||
        !std::isfinite(luminance_shift) || luminance_shift < -100.0f || luminance_shift > 100.0f) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return sony2fuji::pointColorPreviewSwatch(
               src_hue,
               src_saturation,
               src_luminance,
               hue_shift,
               saturation_shift,
               luminance_shift,
               out_src_rgb,
               out_shifted_rgb
           )
        ? SONY2FUJI_STATUS_OK
        : SONY2FUJI_STATUS_INVALID_ARGUMENT;
}

sony2fuji_status sony2fuji_gpu_query_surface_caps(
    uint32_t gpu_mode,
    sony2fuji_gpu_surface_caps_v1* out_caps
) {
    if (!out_caps ||
        out_caps->version != SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION ||
        out_caps->struct_size < sizeof(*out_caps) ||
        gpu_mode > static_cast<uint32_t>(SONY2FUJI_GPU_FORCE)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint32_t structSize = out_caps->struct_size;
    std::memset(out_caps, 0, structSize);
    out_caps->version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    out_caps->struct_size = structSize;
    if (sony2fuji::Pipeline::resolveEffectiveGpuMode(
            toCoreGpuMode(static_cast<sony2fuji_gpu_mode>(gpu_mode))) == sony2fuji::GpuMode::Off) {
        return SONY2FUJI_STATUS_OK;
    }
    const auto caps = sony2fuji::queryPhotoGpuSurfaceCaps();
    if (caps.metalSupported) {
        out_caps->supported_surface_kinds |= (1u << SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE);
    }
    if (caps.d3d11Supported) {
        out_caps->supported_surface_kinds |= (1u << SONY2FUJI_GPU_SURFACE_D3D11_SHARED_HANDLE);
        out_caps->adapter_luid_low = caps.d3d11AdapterLuidLow;
        out_caps->adapter_luid_high = caps.d3d11AdapterLuidHigh;
    }
    if (caps.glesSupported) {
        out_caps->supported_surface_kinds |= (1u << SONY2FUJI_GPU_SURFACE_ANDROID_HARDWARE_BUFFER);
    }
    if (caps.linuxDmabufSupported) {
        out_caps->supported_surface_kinds |= (1u << SONY2FUJI_GPU_SURFACE_LINUX_DMABUF);
    }
    return SONY2FUJI_STATUS_OK;
}

uint32_t sony2fuji_executor_recommended_concurrency(uint32_t stage_kind) {
    return sony2fuji::CpuExecutor::recommendedConcurrency(stage_kind);
}

sony2fuji_status sony2fuji_session_get_capture_sharpening_report(
    const sony2fuji_session* handle,
    sony2fuji_capture_sharpening_report_v1* out_report
) {
    if (!out_report ||
        out_report->version != SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION ||
        out_report->struct_size != sizeof(*out_report)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    std::memset(out_report, 0, sizeof(*out_report));
    out_report->version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    out_report->struct_size = sizeof(*out_report);
    sony2fuji::RAWCaptureSharpeningReport report{};
    const auto status = lease.constRaw()->pipeline.getCaptureSharpeningReport(report);
    if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
    out_report->requested = report.requested ? 1u : 0u;
    out_report->eligible = report.eligible ? 1u : 0u;
    out_report->applied = report.applied ? 1u : 0u;
    out_report->auto_source = static_cast<sony2fuji_capture_sharpening_auto_source>(report.autoSource);
    out_report->noise_tiles = static_cast<int32_t>(report.noiseTiles);
    out_report->iterations = static_cast<int32_t>(report.iterations);
    out_report->clipped_pixels = static_cast<uint64_t>(report.clippedPixels);
    out_report->applied_sigma = report.appliedSigma;
    out_report->estimated_auto_sigma = report.estimatedAutoSigma;
    out_report->diffraction_sigma = report.diffractionSigma;
    out_report->image_sigma = report.imageSigma;
    out_report->pixel_pitch_um = report.pixelPitchUm;
    out_report->aperture = report.aperture;
    out_report->corner_boost = report.cornerBoost;
    out_report->mean_mask = static_cast<float>(report.meanMask);
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_session_render_capture_sharpening_mask_preview(
    sony2fuji_session* handle,
    const char* input_path,
    float norm_x0,
    float norm_y0,
    float norm_x1,
    float norm_y1,
    uint32_t max_output_long_edge,
    sony2fuji_buffer* out_rgba8
) {
    if (out_rgba8) *out_rgba8 = sony2fuji_buffer{};
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !input_path || !*input_path || !out_rgba8) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::OwnedPixelBuffer owned;
        const auto status = lease.raw()->pipeline.renderCaptureSharpeningMaskPreview(
            input_path, norm_x0, norm_y0, norm_x1, norm_y1, max_output_long_edge, owned);
        if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
        *out_rgba8 = toFfiBuffer(owned);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}
