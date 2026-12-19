#include "ffi/sony2fuji_c_internal.h"

#include "domain/effects/photo_sharpen_v2.h"
#include "domain/recipe/render_params.h"
#include "base/image_stats.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

using sony2fuji::ffi_detail::overlapsBytes;
using sony2fuji::ffi_detail::overlapsRenderOptionsInput;
using sony2fuji::ffi_detail::toCoreParametricCurveConfig;
using sony2fuji::ffi_detail::toCoreRenderExecutionOptions;
using sony2fuji::ffi_detail::toCoreRenderParams;
using sony2fuji::ffi_detail::toCoreToneCurveConfig;
using sony2fuji::ffi_detail::writeViewportRoiResult;

sony2fuji_status sony2fuji_apply_params(sony2fuji_session* handle, const char* recipe_json) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !recipe_json || !*recipe_json) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.applyParams(recipe_json));
}

sony2fuji_status sony2fuji_apply_params_json(sony2fuji_session* handle, const char* edit_state_json) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !edit_state_json || !*edit_state_json) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.applyEditStateJson(edit_state_json));
}

sony2fuji_status sony2fuji_apply_params_binary(
    sony2fuji_session* handle,
    const void* frame_bytes,
    size_t byte_size
) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !frame_bytes || byte_size == 0) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.applyEditStateBinary(frame_bytes, byte_size));
}

sony2fuji_status sony2fuji_session_set_interactive_preview(sony2fuji_session* handle, int32_t enabled) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || (enabled != 0 && enabled != 1)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    lease.raw()->pipeline.setInteractivePreview(enabled != 0);
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_session_set_viewport_preview(sony2fuji_session* handle, int32_t enabled) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || (enabled != 0 && enabled != 1)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    lease.raw()->pipeline.setViewportPreview(enabled != 0);
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_session_set_viewport_roi(
    sony2fuji_session* handle,
    const sony2fuji_viewport_roi* roi
) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !roi || roi->struct_size < sizeof(sony2fuji_viewport_roi) ||
        (roi->enabled != 0 && roi->enabled != 1)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji::Pipeline::ViewportRoiConfig cfg{};
    cfg.enabled = roi->enabled != 0;
    cfg.normX0 = roi->norm_x0;
    cfg.normY0 = roi->norm_y0;
    cfg.normX1 = roi->norm_x1;
    cfg.normY1 = roi->norm_y1;
    cfg.maxOutputLongEdge = roi->max_output_long_edge;
    return toFfiStatus(lease.raw()->pipeline.setViewportRoi(cfg));
}

sony2fuji_status sony2fuji_session_prepare_ai(
    sony2fuji_session* handle, const sony2fuji_request* request,
    sony2fuji_ai_progress_callback progress, void* context
) {
    SessionLease lease;
    sony2fuji::RenderParams params;
    if (!SessionLease::acquire(handle, lease) || !toCoreRenderParams(request, params)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        sony2fuji::Pipeline::AiProgressCallback cb;
        if (progress) cb = [progress, context](int32_t phase, uint64_t done, uint64_t total) { return progress(context, phase, done, total) != 0; };
        return toFfiStatus(lease.raw()->pipeline.prepareAi(params, cb));
    } catch (const std::bad_alloc&) { return SONY2FUJI_STATUS_OUT_OF_MEMORY; }
    catch (...) { return SONY2FUJI_STATUS_PROCESSING_ERROR; }
}

sony2fuji_status sony2fuji_session_resolve_recipe_wb(
    sony2fuji_session* handle,
    const sony2fuji_recipe_wb_request* request,
    sony2fuji_recipe_wb_result* result
) {
    if (result) {
        *result = {};
        result->version = SONY2FUJI_RECIPE_WB_RESULT_VERSION;
        result->struct_size = sizeof(*result);
    }
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !request || !result ||
        request->version != SONY2FUJI_RECIPE_WB_REQUEST_VERSION ||
        request->struct_size != sizeof(*request)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji::RecipeWbRequest coreRequest;
    coreRequest.inputPath = request->input_path ? request->input_path : "";
    coreRequest.processingVersion = static_cast<sony2fuji::ProcessingVersion>(request->processing_version);
    coreRequest.x3fMode = static_cast<sony2fuji::X3fMode>(request->x3f_mode);
    coreRequest.exposureMode = static_cast<sony2fuji::RawExposureMode>(request->exposure_mode);
    coreRequest.recipeActive = request->recipe_active != 0;
    coreRequest.recipeStrength = request->recipe_strength;
    coreRequest.customWb = request->custom_wb != 0;
    coreRequest.temperature = request->temperature;
    coreRequest.tint = request->tint;

    sony2fuji::RecipeWbResult coreResult;
    const auto status = lease.raw()->pipeline.resolveRecipeWhiteBalance(coreRequest, coreResult);
    result->version = SONY2FUJI_RECIPE_WB_RESULT_VERSION;
    result->struct_size = sizeof(*result);
    result->wb_mode = coreResult.wbMode == sony2fuji::RenderWhiteBalanceMode::Temperature
        ? SONY2FUJI_WB_TEMPERATURE
        : SONY2FUJI_WB_CAMERA;
    result->temperature = coreResult.temperature;
    result->tint = coreResult.tint;
    result->camera_temperature = coreResult.cameraTemperature;
    result->camera_tint = coreResult.cameraTint;
    result->camera_calibrated = coreResult.cameraCalibrated ? 1 : 0;
    return toFfiStatus(status);
}

sony2fuji_status sony2fuji_session_sample_wb_probe(
    sony2fuji_session* handle,
    const sony2fuji_request* request,
    const sony2fuji_wb_probe_query* query,
    sony2fuji_wb_probe_result* out_result
) {
    SessionLease lease;
    sony2fuji::RenderParams params;
    if (!SessionLease::acquire(handle, lease) || !toCoreRenderParams(request, params) ||
        !query || !out_result ||
        query->version != SONY2FUJI_WB_PROBE_VERSION ||
        query->struct_size < sizeof(*query) ||
        query->reserved != 0 ||
        (query->window_size != 0 && query->window_size != 1 &&
         query->window_size != 3 && query->window_size != 5) ||
        out_result->version != SONY2FUJI_WB_PROBE_VERSION ||
        out_result->struct_size < sizeof(*out_result)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint32_t preservedVersion = out_result->version;
    const uint32_t preservedSize = out_result->struct_size;
    std::memset(out_result, 0, sizeof(*out_result));
    out_result->version = preservedVersion;
    out_result->struct_size = preservedSize;
    out_result->availability = SONY2FUJI_WB_PROBE_UNAVAILABLE;
    out_result->temperature = 6500.0f;
    out_result->tint = 0.0f;
    out_result->wb_mul[0] = 1.0f;
    out_result->wb_mul[1] = 1.0f;
    out_result->wb_mul[2] = 1.0f;
    try {
        const sony2fuji::WbProbeQuery coreQuery{query->norm_x, query->norm_y, query->window_size};
        sony2fuji::WbProbeResult coreResult;
        const auto status = lease.raw()->pipeline.sampleWbProbe(params, coreQuery, coreResult);
        if (status != sony2fuji::RenderStatus::Ok) {
            return toFfiStatus(status);
        }
        out_result->availability = static_cast<sony2fuji_wb_probe_availability>(coreResult.availability);
        out_result->valid_pixel_count = coreResult.validPixelCount;
        out_result->rejected_overexposed_count = coreResult.rejectedOverexposedCount;
        out_result->temperature = coreResult.temperature;
        out_result->tint = coreResult.tint;
        std::copy(coreResult.sampledRgb.begin(), coreResult.sampledRgb.end(), out_result->sampled_rgb);
        std::copy(coreResult.wbMul.begin(), coreResult.wbMul.end(), out_result->wb_mul);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_set_ai_denoise_blend(sony2fuji_session* handle, float strength) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(lease.raw()->pipeline.setAiDenoiseBlend(strength));
}

sony2fuji_status sony2fuji_session_set_photo_effects(sony2fuji_session* handle, const sony2fuji_photo_effects_config* config) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_PHOTO_EFFECTS_CONFIG_VERSION || config->struct_size != sizeof(*config)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.setPhotoEffects({
        config->vignette_amount, config->vignette_midpoint, config->vignette_roundness,
        config->vignette_feather, config->vignette_highlights,
        config->grain_amount, config->grain_size, config->grain_roughness
    }));
}

sony2fuji_status sony2fuji_session_set_hsl(sony2fuji_session* handle, const sony2fuji_hsl_config* config) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_HSL_CONFIG_VERSION || config->struct_size != sizeof(*config)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji::HslOptions options;
    std::copy(std::begin(config->hue), std::end(config->hue), options.hue.begin());
    std::copy(std::begin(config->saturation), std::end(config->saturation), options.saturation.begin());
    std::copy(std::begin(config->lightness), std::end(config->lightness), options.lightness.begin());
    return toFfiStatus(lease.raw()->pipeline.setHsl(options));
}

sony2fuji_status sony2fuji_session_set_tone_controls(sony2fuji_session* handle, const sony2fuji_tone_controls_config* config) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_TONE_CONTROLS_CONFIG_VERSION || config->struct_size != sizeof(*config)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.setToneControls({config->black_point, config->white_point, config->vibrance}));
}

sony2fuji_status sony2fuji_session_set_atmosphere(sony2fuji_session* handle, const sony2fuji_atmosphere_config* config) {
    static_assert(sizeof(sony2fuji_atmosphere_config) == 16, "Atmosphere C ABI layout");
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_ATMOSPHERE_CONFIG_VERSION || config->struct_size != sizeof(*config)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.setAtmosphere({config->clarity, config->dehaze}));
}

sony2fuji_status sony2fuji_session_set_color_grading(sony2fuji_session* handle, const sony2fuji_color_grading_config* config) {
    static_assert(sizeof(sony2fuji_color_grading_config) == 32, "Color grading C ABI layout");
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_COLOR_GRADING_CONFIG_VERSION || config->struct_size != sizeof(*config)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji::ColorGradingOptions options;
    options.wheels = {
        sony2fuji::ColorGradingWheel{config->shadows_hue, config->shadows_saturation},
        sony2fuji::ColorGradingWheel{config->midtones_hue, config->midtones_saturation},
        sony2fuji::ColorGradingWheel{config->highlights_hue, config->highlights_saturation}
    };
    return toFfiStatus(lease.raw()->pipeline.setColorGrading(options));
}

sony2fuji_status sony2fuji_session_set_color_grading_v2(
    sony2fuji_session* handle,
    const sony2fuji_color_grading_v2_config* config
) {
    static_assert(sizeof(sony2fuji_color_grading_v2_config) == 64, "Color grading v2 C ABI layout");
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_COLOR_GRADING_V2_CONFIG_VERSION ||
        config->struct_size != sizeof(*config)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji::ColorGradingOptions options;
    options.wheels = {
        sony2fuji::ColorGradingWheel{config->shadows_hue, config->shadows_saturation, config->shadows_luminance},
        sony2fuji::ColorGradingWheel{config->midtones_hue, config->midtones_saturation, config->midtones_luminance},
        sony2fuji::ColorGradingWheel{config->highlights_hue, config->highlights_saturation, config->highlights_luminance}
    };
    options.global = sony2fuji::ColorGradingWheel{config->global_hue, config->global_saturation, config->global_luminance};
    options.blending = config->blending;
    options.balance = config->balance;
    return toFfiStatus(lease.raw()->pipeline.setColorGrading(options));
}

sony2fuji_status sony2fuji_session_set_tone_curve(sony2fuji_session* handle, const sony2fuji_tone_curve_config* config) {
    static_assert(sizeof(sony2fuji_tone_curve_config) == 544, "Tone curve C ABI layout");
    SessionLease lease;
    sony2fuji::ToneCurveConfig coreConfig;
    if (!SessionLease::acquire(handle, lease) || !config || !toCoreToneCurveConfig(*config, coreConfig)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.setToneCurve(coreConfig));
}

sony2fuji_status sony2fuji_session_set_tone_curves(sony2fuji_session* handle, const sony2fuji_tone_curve_set_config* config) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_TONE_CURVE_SET_CONFIG_VERSION || config->struct_size != sizeof(*config)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji::ToneCurveConfig master;
    std::array<sony2fuji::ToneCurveConfig, 3> channels;
    if (!toCoreToneCurveConfig(config->curves[0], master) ||
        !toCoreToneCurveConfig(config->curves[1], channels[0]) ||
        !toCoreToneCurveConfig(config->curves[2], channels[1]) ||
        !toCoreToneCurveConfig(config->curves[3], channels[2])) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.setToneCurves(master, channels));
}

sony2fuji_status sony2fuji_session_set_tone_curves_v2(
    sony2fuji_session* handle,
    const sony2fuji_tone_curve_set_v2_config* config
) {
    static_assert(sizeof(sony2fuji_tone_curve_parametric_config) == 40, "Parametric tone curve C ABI layout");
    static_assert(sizeof(sony2fuji_tone_curve_set_v2_config) == 2232, "Tone curve set v2 C ABI layout");
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_TONE_CURVE_SET_V2_CONFIG_VERSION ||
        config->struct_size != sizeof(*config) ||
        (config->apply_to_luminosity != 0 && config->apply_to_luminosity != 1) ||
        config->reserved != 0) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji::ToneCurveConfig master;
    std::array<sony2fuji::ToneCurveConfig, 3> channels;
    sony2fuji::ToneCurveParametricConfig parametric;
    if (!toCoreToneCurveConfig(config->curves[0], master) ||
        !toCoreToneCurveConfig(config->curves[1], channels[0]) ||
        !toCoreToneCurveConfig(config->curves[2], channels[1]) ||
        !toCoreToneCurveConfig(config->curves[3], channels[2]) ||
        !toCoreParametricCurveConfig(config->parametric, parametric)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.setToneCurvesV2(
        master, channels, config->apply_to_luminosity != 0, parametric));
}

sony2fuji_status sony2fuji_session_set_geometry(sony2fuji_session* handle, const sony2fuji_geometry_config* config) {
    static_assert(sizeof(sony2fuji_geometry_config) == 40, "Geometry C ABI layout");
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_GEOMETRY_CONFIG_VERSION || config->struct_size != sizeof(*config) ||
        config->flip_horizontal < 0 || config->flip_horizontal > 1 ||
        config->flip_vertical < 0 || config->flip_vertical > 1) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.setGeometry({
        config->crop_x, config->crop_y, config->crop_width, config->crop_height,
        config->quarter_turns, config->flip_horizontal != 0, config->flip_vertical != 0,
        config->straighten_degrees, 0.0f, 0.0f
    }));
}

sony2fuji_status sony2fuji_session_set_perspective(sony2fuji_session* handle, const sony2fuji_perspective_config* config) {
    static_assert(sizeof(sony2fuji_perspective_config) == 16, "Perspective C ABI layout");
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease) || !config ||
        config->version != SONY2FUJI_PERSPECTIVE_CONFIG_VERSION || config->struct_size != sizeof(*config)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.setPerspective(config->horizontal, config->vertical));
}

sony2fuji_status sony2fuji_session_estimate_auto_exposure(sony2fuji_session* handle, const sony2fuji_request* request, float* exposure_ev) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    lease.raw()->pipeline.clearX3fError();
    sony2fuji::RenderParams params;
    if (!exposure_ev || !toCoreRenderParams(request, params)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (request->input_type == SONY2FUJI_INPUT_BUFFER &&
        (request->input_color_space < SONY2FUJI_COLOR_SRGB || request->input_color_space > SONY2FUJI_COLOR_ADOBE_RGB)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return toFfiStatus(lease.raw()->pipeline.estimateAutoExposure(params, *exposure_ev));
}

sony2fuji_status sony2fuji_session_migrate_processing(
    const sony2fuji_session* handle, const sony2fuji_request* request, sony2fuji_processing_migration_result* result
) {
    if (result) *result = {};
    SessionLease lease;
    sony2fuji::RenderParams params;
    if (!SessionLease::acquire(handle, lease) || !result || !toCoreRenderParams(request, params)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::ProcessingMigrationResult coreResult;
        const auto status = lease.constRaw()->pipeline.migrateProcessing(params, coreResult);
        if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
        *result = {
            SONY2FUJI_PROCESSING_MIGRATION_VERSION, sizeof(*result),
            coreResult.sourceVersion, coreResult.targetVersion,
            static_cast<int32_t>(coreResult.disposition), coreResult.evaluationCount,
            coreResult.fitted[0], coreResult.fitted[1], coreResult.fitted[2], coreResult.fitted[3], coreResult.fitted[4],
            coreResult.fitted[5], coreResult.fitted[6], coreResult.fitted[7], coreResult.fitted[8], coreResult.fitted[9],
            coreResult.quality.rgbRMSE, coreResult.quality.p99Error,
            coreResult.quality.worstTileRMSE, coreResult.quality.detailRMSE
        };
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) { return SONY2FUJI_STATUS_OUT_OF_MEMORY; }
    catch (...) { return SONY2FUJI_STATUS_PROCESSING_ERROR; }
}

sony2fuji_status sony2fuji_process(sony2fuji_session* handle, const sony2fuji_request* request, sony2fuji_buffer* buffer) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    lease.raw()->pipeline.clearGeometrySize();
    lease.raw()->pipeline.clearX3fError();
    sony2fuji::RenderParams params;
    if (!toCoreRenderParams(request, params)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        sony2fuji::OwnedPixelBuffer owned;
        const auto status = lease.raw()->pipeline.process(params, buffer ? &owned : nullptr);
        if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
        if (buffer && params.outputTarget == sony2fuji::RenderOutputTarget::Buffer) *buffer = toFfiBuffer(owned);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) { return SONY2FUJI_STATUS_OUT_OF_MEMORY; }
    catch (...) { return SONY2FUJI_STATUS_PROCESSING_ERROR; }
}

sony2fuji_status sony2fuji_session_render_rgba16(
    sony2fuji_session* handle,
    const sony2fuji_request* request,
    sony2fuji_buffer* out_rgba16
) {
    if (!out_rgba16 || !request ||
        overlapsBytes(request, sizeof(*request), out_rgba16, sizeof(*out_rgba16))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (request->version == SONY2FUJI_REQUEST_VERSION &&
        request->struct_size >= sizeof(*request) &&
        request->input_type != SONY2FUJI_INPUT_RAW &&
        request->input_pixels && request->input_width > 0 && request->input_height > 0) {
        const uint64_t bpp = request->input_pixel_format == SONY2FUJI_PIXEL_RGBA16 ? 8ull
            : (request->input_pixel_format == SONY2FUJI_PIXEL_RGBA8 ? 4ull : 3ull);
        const uint64_t pixels = static_cast<uint64_t>(request->input_width) * request->input_height;
        if (pixels <= UINT64_MAX / bpp &&
            overlapsBytes(request->input_pixels, pixels * bpp, out_rgba16, sizeof(*out_rgba16))) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
    }
    *out_rgba16 = {};
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    lease.raw()->pipeline.clearGeometrySize();
    lease.raw()->pipeline.clearX3fError();
    sony2fuji::RenderParams params;
    if (!toCoreRenderParams(request, params)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        sony2fuji::ImageData renderedImage;
        const auto status = lease.raw()->pipeline.processToImageData(params, renderedImage);
        if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
        sony2fuji::OwnedPixelBuffer rgba16 =
            sony2fuji::encodeRgba16BufferFromImageData(renderedImage, /*linearToSrgb=*/false);
        if (!rgba16.data) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
        *out_rgba16 = toFfiBuffer(rgba16);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_preview_lut_compatibility(
    sony2fuji_session* handle, const sony2fuji_request* request, const char* configuration, sony2fuji_buffer* buffer
) {
    if (!buffer) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji_release_buffer(buffer);
    SessionLease lease;
    sony2fuji::RenderParams params;
    if (!SessionLease::acquire(handle, lease) || !toCoreRenderParams(request, params)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        sony2fuji::OwnedPixelBuffer owned;
        const auto status = lease.raw()->pipeline.previewLutCompatibility(params, configuration, owned);
        if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
        *buffer = toFfiBuffer(owned);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) { return SONY2FUJI_STATUS_OUT_OF_MEMORY; }
    catch (...) { return SONY2FUJI_STATUS_PROCESSING_ERROR; }
}

sony2fuji_status sony2fuji_session_create_hsl_probe(
    sony2fuji_session* handle, const sony2fuji_request* request,
    uint64_t source_revision, uint64_t request_revision, sony2fuji_hsl_probe** out_probe
) {
    if (out_probe) *out_probe = nullptr;
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    lease.raw()->pipeline.clearX3fError();
    sony2fuji::RenderParams params;
    if (!out_probe || !toCoreRenderParams(request, params)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto probe = std::make_unique<sony2fuji_hsl_probe>();
        const auto status = lease.raw()->pipeline.createHslProbe(params, source_revision, request_revision, probe->data);
        if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
        *out_probe = probe.release();
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) { return SONY2FUJI_STATUS_OUT_OF_MEMORY; }
    catch (...) { return SONY2FUJI_STATUS_PROCESSING_ERROR; }
}

sony2fuji_status sony2fuji_hsl_probe_sample(
    const sony2fuji_hsl_probe* probe, const sony2fuji_hsl_probe_query* query, sony2fuji_hsl_probe_result* result
) {
    if (result) *result = {};
    if (!probe || !query || !result || query->version != SONY2FUJI_HSL_PROBE_VERSION || query->struct_size != sizeof(*query)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const auto sampled = sony2fuji::sampleHslProbe(
        probe->data, query->source_revision, query->request_revision, query->x, query->y);
    result->version = SONY2FUJI_HSL_PROBE_VERSION;
    result->struct_size = sizeof(*result);
    result->source_revision = sampled.sourceRevision;
    result->request_revision = sampled.requestRevision;
    result->width = sampled.width;
    result->height = sampled.height;
    result->availability = static_cast<sony2fuji_hsl_probe_availability>(sampled.availability);
    result->quality = static_cast<sony2fuji_hsl_probe_quality>(sampled.quality);
    std::copy(sampled.rgb.begin(), sampled.rgb.end(), result->rgb);
    std::copy(sampled.hsl.begin(), sampled.hsl.end(), result->hsl);
    std::copy(sampled.weights.begin(), sampled.weights.end(), result->weights);
    return SONY2FUJI_STATUS_OK;
}

void sony2fuji_hsl_probe_destroy(sony2fuji_hsl_probe* probe) { delete probe; }

sony2fuji_status sony2fuji_session_render(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    sony2fuji_buffer* out_buffer,
    sony2fuji_viewport_roi_result* out_roi
) {
    if (!options) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (out_buffer && overlapsRenderOptionsInput(options, out_buffer, sizeof(*out_buffer))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (out_roi) {
        if (out_roi->struct_size < sizeof(*out_roi) ||
            overlapsRenderOptionsInput(options, out_roi, out_roi->struct_size) ||
            (out_buffer && overlapsBytes(out_buffer, sizeof(*out_buffer), out_roi, out_roi->struct_size))) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
    }
    if (out_buffer) *out_buffer = {};
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    lease.raw()->pipeline.clearX3fError();
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!toCoreRenderExecutionOptions(options, execOpts)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (execOpts.outputTarget == sony2fuji::RenderOutputTarget::Buffer && !out_buffer) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    lease.raw()->pipeline.clearGeometrySize();
    try {
        sony2fuji::OwnedPixelBuffer owned;
        sony2fuji::Pipeline::ViewportRoiResult roiRes{};
        const auto status = lease.raw()->pipeline.renderWithOptions(
            execOpts,
            edit_state_json,
            out_buffer ? &owned : nullptr,
            out_roi ? &roiRes : nullptr);
        if (status != sony2fuji::RenderStatus::Ok) {
            if (out_roi) writeViewportRoiResult(out_roi, {});
            return toFfiStatus(status);
        }
        if (out_buffer && execOpts.outputTarget == sony2fuji::RenderOutputTarget::Buffer) {
            *out_buffer = toFfiBuffer(owned);
        }
        if (out_roi) {
            writeViewportRoiResult(out_roi, roiRes);
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_render_rgba16_with_options(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    sony2fuji_buffer* out_rgba16
) {
    if (!out_rgba16 || !options || overlapsRenderOptionsInput(options, out_rgba16, sizeof(*out_rgba16))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    *out_rgba16 = {};
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    lease.raw()->pipeline.clearX3fError();
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!toCoreRenderExecutionOptions(options, execOpts)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    lease.raw()->pipeline.clearGeometrySize();
    try {
        sony2fuji::ImageData renderedImage;
        const auto status = lease.raw()->pipeline.renderToImageDataWithOptions(
            execOpts, edit_state_json, renderedImage);
        if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
        sony2fuji::OwnedPixelBuffer rgba16 =
            sony2fuji::encodeRgba16BufferFromImageData(renderedImage, /*linearToSrgb=*/false);
        if (!rgba16.data) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
        *out_rgba16 = toFfiBuffer(rgba16);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_create_hsl_probe_json(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    uint64_t source_revision,
    uint64_t request_revision,
    sony2fuji_hsl_probe** out_probe
) {
    if (out_probe) *out_probe = nullptr;
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    lease.raw()->pipeline.clearX3fError();
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!out_probe || !toCoreRenderExecutionOptions(options, execOpts)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto probe = std::make_unique<sony2fuji_hsl_probe>();
        const auto status = lease.raw()->pipeline.createHslProbeWithOptions(
            execOpts, edit_state_json, source_revision, request_revision, probe->data);
        if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
        *out_probe = probe.release();
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_render_committed(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    sony2fuji_buffer* out_buffer,
    sony2fuji_viewport_roi_result* out_roi
) {
    return sony2fuji_session_render(handle, options, nullptr, out_buffer, out_roi);
}

sony2fuji_status sony2fuji_session_create_hsl_probe_committed(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    uint64_t source_revision,
    uint64_t request_revision,
    sony2fuji_hsl_probe** out_probe
) {
    return sony2fuji_session_create_hsl_probe_json(
        handle, options, nullptr, source_revision, request_revision, out_probe);
}

sony2fuji_status sony2fuji_session_estimate_auto_exposure_json(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    float* exposure_ev
) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    lease.raw()->pipeline.clearX3fError();
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!exposure_ev || !toCoreRenderExecutionOptions(options, execOpts)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (options->input_type == SONY2FUJI_INPUT_BUFFER &&
        (options->input_color_space < SONY2FUJI_COLOR_SRGB || options->input_color_space > SONY2FUJI_COLOR_ADOBE_RGB)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        return toFfiStatus(lease.raw()->pipeline.estimateAutoExposureWithOptions(
            execOpts, edit_state_json, *exposure_ev));
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_sample_wb_probe_json(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    const sony2fuji_wb_probe_query* query,
    sony2fuji_wb_probe_result* out_result
) {
    SessionLease lease;
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!SessionLease::acquire(handle, lease) || !toCoreRenderExecutionOptions(options, execOpts) ||
        !query || !out_result ||
        query->version != SONY2FUJI_WB_PROBE_VERSION ||
        query->struct_size < sizeof(*query) ||
        query->reserved != 0 ||
        (query->window_size != 0 && query->window_size != 1 &&
         query->window_size != 3 && query->window_size != 5) ||
        out_result->version != SONY2FUJI_WB_PROBE_VERSION ||
        out_result->struct_size < sizeof(*out_result)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint32_t preservedVersion = out_result->version;
    const uint32_t preservedSize = out_result->struct_size;
    std::memset(out_result, 0, sizeof(*out_result));
    out_result->version = preservedVersion;
    out_result->struct_size = preservedSize;
    out_result->availability = SONY2FUJI_WB_PROBE_UNAVAILABLE;
    out_result->temperature = 6500.0f;
    out_result->tint = 0.0f;
    out_result->wb_mul[0] = 1.0f;
    out_result->wb_mul[1] = 1.0f;
    out_result->wb_mul[2] = 1.0f;
    try {
        const sony2fuji::WbProbeQuery coreQuery{query->norm_x, query->norm_y, query->window_size};
        sony2fuji::WbProbeResult coreResult;
        const auto status = lease.raw()->pipeline.sampleWbProbeWithOptions(
            execOpts, edit_state_json, coreQuery, coreResult);
        if (status != sony2fuji::RenderStatus::Ok) {
            return toFfiStatus(status);
        }
        out_result->availability = static_cast<sony2fuji_wb_probe_availability>(coreResult.availability);
        out_result->valid_pixel_count = coreResult.validPixelCount;
        out_result->rejected_overexposed_count = coreResult.rejectedOverexposedCount;
        out_result->temperature = coreResult.temperature;
        out_result->tint = coreResult.tint;
        std::copy(coreResult.sampledRgb.begin(), coreResult.sampledRgb.end(), out_result->sampled_rgb);
        std::copy(coreResult.wbMul.begin(), coreResult.wbMul.end(), out_result->wb_mul);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_prepare_ai_json(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    sony2fuji_ai_progress_callback progress,
    void* context
) {
    SessionLease lease;
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!SessionLease::acquire(handle, lease) || !toCoreRenderExecutionOptions(options, execOpts)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::Pipeline::AiProgressCallback cb;
        if (progress) {
            cb = [progress, context](int32_t phase, uint64_t done, uint64_t total) {
                return progress(context, phase, done, total) != 0;
            };
        }
        return toFfiStatus(lease.raw()->pipeline.prepareAiWithOptions(execOpts, edit_state_json, cb));
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_preview_lut_compatibility_json(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    const char* configuration_json,
    sony2fuji_buffer* buffer
) {
    if (!buffer) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji_release_buffer(buffer);
    SessionLease lease;
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!SessionLease::acquire(handle, lease) || !toCoreRenderExecutionOptions(options, execOpts)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::OwnedPixelBuffer owned;
        const auto status = lease.raw()->pipeline.previewLutCompatibilityWithOptions(
            execOpts, edit_state_json, configuration_json, owned);
        if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
        *buffer = toFfiBuffer(owned);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_migrate_processing_json(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    sony2fuji_processing_migration_result* result
) {
    if (result) *result = {};
    SessionLease lease;
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!SessionLease::acquire(handle, lease) || !result || !toCoreRenderExecutionOptions(options, execOpts)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::ProcessingMigrationResult coreResult;
        const auto status = lease.raw()->pipeline.migrateProcessingWithOptions(
            execOpts, edit_state_json, coreResult);
        if (status != sony2fuji::RenderStatus::Ok) return toFfiStatus(status);
        *result = {
            SONY2FUJI_PROCESSING_MIGRATION_VERSION, sizeof(*result),
            coreResult.sourceVersion, coreResult.targetVersion,
            static_cast<int32_t>(coreResult.disposition), coreResult.evaluationCount,
            coreResult.fitted[0], coreResult.fitted[1], coreResult.fitted[2], coreResult.fitted[3], coreResult.fitted[4],
            coreResult.fitted[5], coreResult.fitted[6], coreResult.fitted[7], coreResult.fitted[8], coreResult.fitted[9],
            coreResult.quality.rgbRMSE, coreResult.quality.p99Error,
            coreResult.quality.worstTileRMSE, coreResult.quality.detailRMSE
        };
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_render_sharpen_mask_preview(
    const sony2fuji_buffer* source,
    float radius,
    float masking,
    sony2fuji_buffer* out_mask
) {
    if (out_mask) {
        *out_mask = sony2fuji_buffer{};
    }
    if (!source || !source->data || source->width == 0 || source->height == 0 || !out_mask ||
        sony2fuji::exceedsOutputPixelCap(source->width, source->height)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (!std::isfinite(radius) || radius < 0.5f || radius > 3.0f ||
        !std::isfinite(masking) || masking < 0.0f || masking > 100.0f) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const auto fmt = source->pixel_format;
    if (fmt != SONY2FUJI_PIXEL_RGB8 && fmt != SONY2FUJI_PIXEL_RGBA8 &&
        fmt != SONY2FUJI_PIXEL_RGBA16 && fmt != SONY2FUJI_PIXEL_BGRA8) {
        return SONY2FUJI_STATUS_UNSUPPORTED;
    }
    const uint64_t srcBpp = fmt == SONY2FUJI_PIXEL_RGBA16 ? 8ull
        : ((fmt == SONY2FUJI_PIXEL_RGBA8 || fmt == SONY2FUJI_PIXEL_BGRA8) ? 4ull : 3ull);
    const uint64_t minStride = uint64_t(source->width) * srcBpp;
    const uint64_t srcStride = source->stride_bytes > 0 ? uint64_t(source->stride_bytes) : minStride;
    if (srcStride < minStride || source->size_bytes < uint64_t(source->height) * srcStride) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    try {
        const int w = static_cast<int>(source->width);
        const int h = static_cast<int>(source->height);
        const size_t pixelCount = static_cast<size_t>(w) * static_cast<size_t>(h);
        std::vector<float> luma(pixelCount, 0.0f);
        const auto* srcBytes = static_cast<const uint8_t*>(source->data);

        for (int y = 0; y < h; ++y) {
            const uint8_t* row = srcBytes + size_t(y) * size_t(srcStride);
            const size_t outRow = size_t(y) * size_t(w);
            for (int x = 0; x < w; ++x) {
                const uint8_t* px = row + size_t(x) * size_t(srcBpp);
                float r = 0.0f, g = 0.0f, b = 0.0f;
                if (fmt == SONY2FUJI_PIXEL_BGRA8) {
                    b = px[0] / 255.0f; g = px[1] / 255.0f; r = px[2] / 255.0f;
                } else if (fmt == SONY2FUJI_PIXEL_RGBA16) {
                    r = (px[0] | (px[1] << 8)) / 65535.0f;
                    g = (px[2] | (px[3] << 8)) / 65535.0f;
                    b = (px[4] | (px[5] << 8)) / 65535.0f;
                } else {
                    r = px[0] / 255.0f; g = px[1] / 255.0f; b = px[2] / 255.0f;
                }
                luma[outRow + size_t(x)] = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            }
        }

        std::vector<float> mask;
        sony2fuji::computeSharpenEdgeMask(luma, w, h, radius, masking, mask);
        if (mask.size() != pixelCount) {
            return SONY2FUJI_STATUS_PROCESSING_ERROR;
        }

        const auto outFormat = fmt == SONY2FUJI_PIXEL_RGB8 ? sony2fuji::PixelBufferFormat::RGB8
            : (fmt == SONY2FUJI_PIXEL_BGRA8 ? sony2fuji::PixelBufferFormat::BGRA8 : sony2fuji::PixelBufferFormat::RGBA8);
        const size_t dstBpp = outFormat == sony2fuji::PixelBufferFormat::RGB8 ? 3u : 4u;
        sony2fuji::OwnedPixelBuffer owned;
        owned.width = source->width;
        owned.height = source->height;
        owned.strideBytes = static_cast<uint32_t>(size_t(source->width) * dstBpp);
        owned.format = outFormat;
        owned.sizeBytes = size_t(source->height) * size_t(owned.strideBytes);
        owned.data = std::malloc(owned.sizeBytes);
        if (!owned.data) {
            return SONY2FUJI_STATUS_OUT_OF_MEMORY;
        }
        auto* dst = static_cast<uint8_t*>(owned.data);
        for (size_t i = 0; i < pixelCount; ++i) {
            const uint8_t v = static_cast<uint8_t>(std::lround(std::clamp(mask[i], 0.0f, 1.0f) * 255.0f));
            uint8_t* px = dst + i * dstBpp;
            px[0] = v;
            px[1] = v;
            px[2] = v;
            if (dstBpp == 4u) px[3] = 255u;
        }
        *out_mask = toFfiBuffer(owned);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_render_surface(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    const sony2fuji_gpu_surface_desc_v1* target_surface,
    sony2fuji_image_stats_result_v1* out_stats,
    sony2fuji_viewport_roi_result* out_roi
) {
    if (!options || !target_surface ||
        target_surface->version != SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION ||
        target_surface->struct_size < sizeof(*target_surface) ||
        target_surface->width == 0 ||
        target_surface->height == 0 ||
        !target_surface->native_handle) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (overlapsRenderOptionsInput(options, target_surface, target_surface->struct_size)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    uint32_t requestedStatsFlags = 0;
    uint32_t outStatsSize = 0;
    if (out_stats) {
        if (out_stats->version != SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION ||
            out_stats->struct_size < sizeof(*out_stats) ||
            (out_stats->flags & ~(SONY2FUJI_STATS_HISTOGRAM | SONY2FUJI_STATS_CLIPPING)) != 0u ||
            overlapsRenderOptionsInput(options, out_stats, out_stats->struct_size) ||
            overlapsBytes(target_surface, target_surface->struct_size, out_stats, out_stats->struct_size)) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        requestedStatsFlags = out_stats->flags;
        outStatsSize = out_stats->struct_size;
        std::memset(out_stats, 0, outStatsSize);
        out_stats->version = SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION;
        out_stats->struct_size = outStatsSize;
        out_stats->flags = requestedStatsFlags;
    }
    if (out_roi) {
        if (out_roi->struct_size < sizeof(*out_roi) ||
            overlapsRenderOptionsInput(options, out_roi, out_roi->struct_size) ||
            overlapsBytes(target_surface, target_surface->struct_size, out_roi, out_roi->struct_size) ||
            (out_stats && overlapsBytes(out_stats, outStatsSize, out_roi, out_roi->struct_size))) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
    }

    SessionLease lease;
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!SessionLease::acquire(handle, lease) || !toCoreRenderExecutionOptions(options, execOpts)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (execOpts.outputFormat == sony2fuji::RenderOutputFormat::DNG ||
        execOpts.outputFormat == sony2fuji::RenderOutputFormat::TIFF) {
        return SONY2FUJI_STATUS_UNSUPPORTED;
    }

    sony2fuji::GpuSurfaceDesc coreSurface;
    coreSurface.kind = static_cast<sony2fuji::GpuSurfaceKind>(target_surface->surface_kind);
    coreSurface.pixelFormat = target_surface->pixel_format;
    coreSurface.width = target_surface->width;
    coreSurface.height = target_surface->height;
    coreSurface.strideBytes = target_surface->stride_bytes;
    coreSurface.flags = target_surface->flags;
    coreSurface.nativeHandle = target_surface->native_handle;
    coreSurface.resourceOffset = target_surface->resource_offset;
    coreSurface.usageFlags = target_surface->usage_flags;
    coreSurface.adapterLuidLow = target_surface->adapter_luid_low;
    coreSurface.adapterLuidHigh = target_surface->adapter_luid_high;

    execOpts.outputTarget = sony2fuji::RenderOutputTarget::GpuSurface;
    execOpts.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
    execOpts.gpuSurface = &coreSurface;

    sony2fuji::ImageStats statsStorage;
    sony2fuji::GpuRenderStatsRequest statsReq;
    const bool wantClip = out_stats && (requestedStatsFlags & SONY2FUJI_STATS_CLIPPING) != 0u;
    const bool wantHist = out_stats && ((requestedStatsFlags & SONY2FUJI_STATS_HISTOGRAM) != 0u || wantClip);
    if (wantHist) {
        statsReq.computeHistogram = true;
        statsReq.computeClipping = wantClip;
        statsReq.output = &statsStorage;
        execOpts.gpuStats = &statsReq;
    }

    lease.raw()->pipeline.clearGeometrySize();
    try {
        sony2fuji::Pipeline::ViewportRoiResult roiRes{};
        const auto status = lease.raw()->pipeline.renderWithOptions(
            execOpts,
            edit_state_json,
            nullptr,
            out_roi ? &roiRes : nullptr);
        if (status != sony2fuji::RenderStatus::Ok) {
            if (out_roi) writeViewportRoiResult(out_roi, {});
            return toFfiStatus(status);
        }
        if (out_stats && statsReq.computed) {
            out_stats->width = target_surface->width;
            out_stats->height = target_surface->height;
            std::copy(statsStorage.histogram.begin(), statsStorage.histogram.end(), out_stats->bins);
            out_stats->shadows = statsStorage.shadows;
            out_stats->highlights = statsStorage.highlights;
            out_stats->clipping_computed = statsReq.clippingComputed ? 1u : 0u;
            if (statsReq.clippingComputed && !statsStorage.clipping.empty()) {
                void* clipData = std::malloc(statsStorage.clipping.size());
                if (!clipData) {
                    return SONY2FUJI_STATUS_OUT_OF_MEMORY;
                }
                std::memcpy(clipData, statsStorage.clipping.data(), statsStorage.clipping.size());
                out_stats->clipping_mask = {
                    clipData,
                    statsStorage.clipping.size(),
                    target_surface->width,
                    target_surface->height,
                    target_surface->width * 4u,
                    SONY2FUJI_PIXEL_RGBA8
                };
            }
        }
        if (out_roi) {
            writeViewportRoiResult(out_roi, roiRes);
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_render_surface_committed(
    sony2fuji_session* handle,
    const sony2fuji_render_options_v1* options,
    const sony2fuji_gpu_surface_desc_v1* target_surface,
    sony2fuji_image_stats_result_v1* out_stats,
    sony2fuji_viewport_roi_result* out_roi
) {
    return sony2fuji_session_render_surface(
        handle, options, nullptr, target_surface, out_stats, out_roi);
}

sony2fuji_status sony2fuji_session_render_mask_overlay(
    sony2fuji_session* session,
    const sony2fuji_render_options_v1* render_options,
    const sony2fuji_mask_overlay_options_v1* overlay_options,
    const sony2fuji_buffer* base_image,
    sony2fuji_buffer* out_overlay
) {
    if (!session || !render_options || !overlay_options || !out_overlay) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (overlapsRenderOptionsInput(render_options, out_overlay, sizeof(*out_overlay)) ||
        overlapsBytes(overlay_options, sizeof(*overlay_options), out_overlay, sizeof(*out_overlay))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (base_image != nullptr) {
        if (base_image == out_overlay ||
            overlapsBytes(base_image, sizeof(*base_image), out_overlay, sizeof(*out_overlay)) ||
            overlapsRenderOptionsInput(render_options, base_image, sizeof(*base_image))) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        if (base_image->data != nullptr && base_image->size_bytes > 0u) {
            const size_t checkSize = static_cast<size_t>(std::min<uint64_t>(base_image->size_bytes, SIZE_MAX));
            if (overlapsBytes(base_image->data, checkSize, out_overlay, sizeof(*out_overlay))) {
                return SONY2FUJI_STATUS_INVALID_ARGUMENT;
            }
        }
    }
    *out_overlay = sony2fuji_buffer{};

    if (overlay_options->version != SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION ||
        overlay_options->struct_size != sizeof(*overlay_options) ||
        overlay_options->reserved0 != 0u ||
        overlay_options->apply_geometry > 1u ||
        !std::isfinite(overlay_options->opacity) || overlay_options->opacity < 0.0f || overlay_options->opacity > 1.0f ||
        !std::isfinite(overlay_options->tint_r) || overlay_options->tint_r < 0.0f || overlay_options->tint_r > 1.0f ||
        !std::isfinite(overlay_options->tint_g) || overlay_options->tint_g < 0.0f || overlay_options->tint_g > 1.0f ||
        !std::isfinite(overlay_options->tint_b) || overlay_options->tint_b < 0.0f || overlay_options->tint_b > 1.0f) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    SessionLease lease;
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!SessionLease::acquire(session, lease) || !toCoreRenderExecutionOptions(render_options, execOpts)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (execOpts.outputTarget != sony2fuji::RenderOutputTarget::Buffer) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (overlay_options->apply_geometry == 0u && execOpts.viewportRoi.enabled) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    sony2fuji::Pipeline::MaskOverlayBaseView baseView{};
    const sony2fuji::Pipeline::MaskOverlayBaseView* basePtr = nullptr;
    if (base_image != nullptr) {
        if (!base_image->data || base_image->width == 0u || base_image->height == 0u ||
            sony2fuji::exceedsOutputPixelCap(base_image->width, base_image->height)) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        sony2fuji::PixelBufferFormat fmt = sony2fuji::PixelBufferFormat::RGBA8;
        uint64_t bpp = 4ull;
        switch (base_image->pixel_format) {
        case SONY2FUJI_PIXEL_RGB8:
            fmt = sony2fuji::PixelBufferFormat::RGB8;
            bpp = 3ull;
            break;
        case SONY2FUJI_PIXEL_RGBA8:
            fmt = sony2fuji::PixelBufferFormat::RGBA8;
            bpp = 4ull;
            break;
        case SONY2FUJI_PIXEL_BGRA8:
            fmt = sony2fuji::PixelBufferFormat::BGRA8;
            bpp = 4ull;
            break;
        default:
            return SONY2FUJI_STATUS_UNSUPPORTED;
        }
        const uint64_t minStride = uint64_t(base_image->width) * bpp;
        const uint64_t effStride = base_image->stride_bytes > 0u ? uint64_t(base_image->stride_bytes) : minStride;
        if (effStride < minStride || effStride > SIZE_MAX / uint64_t(base_image->height)) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        const uint64_t reqBytes = uint64_t(base_image->height) * effStride;
        if (base_image->size_bytes < reqBytes ||
            overlapsRenderOptionsInput(render_options, base_image->data, static_cast<size_t>(reqBytes))) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        baseView.data = base_image->data;
        baseView.sizeBytes = static_cast<size_t>(base_image->size_bytes);
        baseView.width = base_image->width;
        baseView.height = base_image->height;
        baseView.strideBytes = static_cast<uint32_t>(effStride);
        baseView.format = fmt;
        basePtr = &baseView;
    }

    sony2fuji::Pipeline::MaskOverlayOptions coreOverlay{};
    coreOverlay.layerIndex = overlay_options->layer_index;
    coreOverlay.layerId = overlay_options->layer_id;
    coreOverlay.opacity = overlay_options->opacity;
    coreOverlay.tintR = overlay_options->tint_r;
    coreOverlay.tintG = overlay_options->tint_g;
    coreOverlay.tintB = overlay_options->tint_b;
    coreOverlay.applyGeometry = overlay_options->apply_geometry != 0u;

    try {
        sony2fuji::OwnedPixelBuffer owned;
        const auto status = lease.raw()->pipeline.renderMaskOverlayWithOptions(
            execOpts, coreOverlay, basePtr, owned);
        if (status != sony2fuji::RenderStatus::Ok) {
            return toFfiStatus(status);
        }
        *out_overlay = toFfiBuffer(owned);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}
