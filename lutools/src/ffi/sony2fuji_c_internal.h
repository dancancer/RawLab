#pragma once

#include "ffi/session_internal.h"
#include "domain/recipe/bsh_diagnostics.h"
#include "domain/recipe/edit_recipe_params.h"
#include "pipeline/hdr/hdr_pipeline.h"
#include "domain/color/hsl_probe.h"
#include "pipeline/sdr/pipeline.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>

struct sony2fuji_hsl_probe {
    sony2fuji::HslProbeData data;
};

namespace sony2fuji {
namespace ffi_detail {

inline sony2fuji::ColorSpace toCoreColorSpace(sony2fuji_color_space space) noexcept {
    switch (space) {
        case SONY2FUJI_COLOR_SRGB: return sony2fuji::ColorSpace::sRGB;
        case SONY2FUJI_COLOR_FGAMUT: return sony2fuji::ColorSpace::FujiFilm_FGamut;
        case SONY2FUJI_COLOR_SONY_NATIVE: return sony2fuji::ColorSpace::SonyNative;
        case SONY2FUJI_COLOR_ACESCG: return sony2fuji::ColorSpace::ACEScg;
        case SONY2FUJI_COLOR_ADOBE_RGB: return sony2fuji::ColorSpace::AdobeRGB;
        case SONY2FUJI_COLOR_DISPLAY_P3: return sony2fuji::ColorSpace::DisplayP3;
        case SONY2FUJI_COLOR_PROPHOTO_RGB: return sony2fuji::ColorSpace::ProPhotoRGB;
        default: return sony2fuji::ColorSpace::SonyNative;
    }
}

inline sony2fuji::GpuMode toCoreGpuMode(sony2fuji_gpu_mode mode) noexcept {
    switch (mode) {
        case SONY2FUJI_GPU_OFF: return sony2fuji::GpuMode::Off;
        case SONY2FUJI_GPU_AUTO: return sony2fuji::GpuMode::Auto;
        case SONY2FUJI_GPU_FORCE: return sony2fuji::GpuMode::Force;
        default: return sony2fuji::GpuMode::Auto;
    }
}

inline bool toCoreRenderParams(const sony2fuji_request* request, sony2fuji::RenderParams& out) {
    if (!request || request->version != SONY2FUJI_REQUEST_VERSION ||
        request->struct_size < sizeof(sony2fuji_request)) {
        return false;
    }
    out = {};
    out.inputType = static_cast<sony2fuji::RenderInputType>(request->input_type);
    out.inputPath = request->input_path ? request->input_path : "";
    out.inputPixels = request->input_pixels;
    out.inputWidth = request->input_width;
    out.inputHeight = request->input_height;
    out.inputPixelFormat = static_cast<sony2fuji::PixelBufferFormat>(request->input_pixel_format);
    out.inputColorSpace = toCoreColorSpace(request->input_color_space);
    out.inputIsLinear = request->input_is_linear != 0;
    out.wbMode = static_cast<sony2fuji::RenderWhiteBalanceMode>(request->wb_mode);
    out.temperature = request->temperature;
    out.tint = request->tint;
    std::copy(std::begin(request->wb_mul), std::end(request->wb_mul), out.wbMul.begin());
    out.exposureEV = request->exposure_ev;
    out.brightness = request->brightness;
    out.contrast = request->contrast;
    out.saturation = request->saturation;
    out.highlights = request->highlights;
    out.shadows = request->shadows;
    out.toneCurve = request->tone_curve;
    out.noiseReduction = request->noise_reduction;
    out.sharpening = request->sharpening;
    out.lutPath = request->lut_path ? request->lut_path : "";
    out.lutStrength = request->lut_strength;
    out.outputTarget = static_cast<sony2fuji::RenderOutputTarget>(request->output_target);
    out.outputFormat = static_cast<sony2fuji::RenderOutputFormat>(request->output_format);
    out.outputPath = request->output_path ? request->output_path : "";
    out.jpegQuality = request->jpeg_quality;
    out.sizeMode = static_cast<sony2fuji::RenderSizeMode>(request->size_mode);
    out.targetWidth = request->target_width;
    out.targetHeight = request->target_height;
    out.longEdge = request->long_edge;
    out.shortEdge = request->short_edge;
    out.previewLongEdge = request->preview_long_edge;
    out.intent = static_cast<sony2fuji::RenderIntent>(request->intent);
    return true;
}

inline bool toCoreToneCurveConfig(const sony2fuji_tone_curve_config& src, sony2fuji::ToneCurveConfig& out) noexcept {
    if (src.version != SONY2FUJI_TONE_CURVE_CONFIG_VERSION || src.struct_size != sizeof(src)) {
        return false;
    }
    static_assert(SONY2FUJI_TONE_CURVE_MAX_POINTS == sony2fuji::kToneCurveMaxPoints, "Tone curve capacity mismatch");
    out.mode = static_cast<sony2fuji::ToneCurveMode>(src.mode);
    out.count = src.count;
    for (uint32_t i = 0; i < sony2fuji::kToneCurveMaxPoints; ++i) {
        out.points[i] = {src.points[i].x, src.points[i].y};
    }
    return true;
}

inline bool toCoreParametricCurveConfig(
    const sony2fuji_tone_curve_parametric_config& src,
    sony2fuji::ToneCurveParametricConfig& out
) noexcept {
    if (src.version != SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION ||
        src.struct_size != sizeof(src) ||
        src.reserved != 0) {
        return false;
    }
    out.highlights = src.highlights;
    out.lights = src.lights;
    out.darks = src.darks;
    out.shadows = src.shadows;
    out.splitShadow = src.split_shadow;
    out.splitMidtone = src.split_midtone;
    out.splitHighlight = src.split_highlight;
    return out.valid();
}

struct CoreToneCurveSetV3 {
    std::array<sony2fuji::ToneCurveConfig, 4> curves{};
    sony2fuji::ToneCurveParametricConfig parametric{};
    sony2fuji::ToneCurveAlgorithm algorithm = sony2fuji::ToneCurveAlgorithm::PerChannel;
    bool applyToLuminosity = false;
    float sCurve = 0.0f;
};

inline bool toCoreToneCurveSetV3(
    const sony2fuji_tone_curve_set_v3_config& src,
    CoreToneCurveSetV3& out
) noexcept {
    if (src.base.version != SONY2FUJI_TONE_CURVE_SET_V3_CONFIG_VERSION ||
        src.base.struct_size < sizeof(sony2fuji_tone_curve_set_v3_config) ||
        (src.base.apply_to_luminosity != 0 && src.base.apply_to_luminosity != 1) ||
        src.base.reserved != 0) {
        return false;
    }
    if (src.algorithm != SONY2FUJI_CURVE_ALGORITHM_PER_CHANNEL &&
        src.algorithm != SONY2FUJI_CURVE_ALGORITHM_HUE_PRESERVING) {
        return false;
    }
    if (!std::isfinite(src.s_curve) || src.s_curve < -1.0f || src.s_curve > 1.0f) {
        return false;
    }
    out.algorithm = static_cast<sony2fuji::ToneCurveAlgorithm>(src.algorithm);
    out.applyToLuminosity = src.base.apply_to_luminosity != 0;
    out.sCurve = src.s_curve;
    if (out.algorithm == sony2fuji::ToneCurveAlgorithm::HuePreserving &&
        (out.applyToLuminosity || out.sCurve != 0.0f)) {
        return false;
    }
    for (size_t i = 0; i < 4; ++i) {
        if (!toCoreToneCurveConfig(src.base.curves[i], out.curves[i])) {
            return false;
        }
    }
    if (out.sCurve != 0.0f && out.curves[0].mode != sony2fuji::ToneCurveMode::Legacy) {
        return false;
    }
    return toCoreParametricCurveConfig(src.base.parametric, out.parametric);
}

inline bool overlapsBytes(const void* a, uint64_t aSize, const void* b, uint64_t bSize) noexcept {
    if (!a || !b || !aSize || !bSize) return false;
    const auto ap = reinterpret_cast<uintptr_t>(a);
    const auto bp = reinterpret_cast<uintptr_t>(b);
    return ap <= bp ? aSize > bp - ap : bSize > ap - bp;
}

inline bool toCoreRenderExecutionOptions(
    const sony2fuji_render_options_v1* options,
    sony2fuji::Pipeline::RenderExecutionOptions& out
) {
    constexpr uint32_t kPrivacyMask =
        SONY2FUJI_METADATA_PRIVACY_INCLUDE_LOCATION |
        SONY2FUJI_METADATA_PRIVACY_INCLUDE_SERIAL_NUMBERS;
    if (!options || options->version != SONY2FUJI_RENDER_OPTIONS_V1_VERSION ||
        options->struct_size < sizeof(*options) ||
        options->reserved != 0 ||
        (options->metadata_privacy_flags & ~kPrivacyMask) != 0 ||
        (options->interactive_preview != 0 && options->interactive_preview != 1) ||
        (options->viewport_preview != 0 && options->viewport_preview != 1)) {
        return false;
    }
    if (options->viewport_roi) {
        if (options->viewport_roi->struct_size < sizeof(*options->viewport_roi) ||
            (options->viewport_roi->enabled != 0 && options->viewport_roi->enabled != 1)) {
            return false;
        }
    }
    out = {};
    out.inputType = static_cast<sony2fuji::RenderInputType>(options->input_type);
    out.inputPixelFormat = static_cast<sony2fuji::PixelBufferFormat>(options->input_pixel_format);
    out.inputPath = options->input_path ? options->input_path : "";
    out.inputPixels = options->input_pixels;
    out.inputWidth = options->input_width;
    out.inputHeight = options->input_height;
    out.inputColorSpace = toCoreColorSpace(options->input_color_space);
    out.inputIsLinear = options->input_is_linear != 0;
    out.intent = static_cast<sony2fuji::RenderIntent>(options->intent);
    out.sizeMode = static_cast<sony2fuji::RenderSizeMode>(options->size_mode);
    out.targetWidth = options->target_width;
    out.targetHeight = options->target_height;
    out.longEdge = options->long_edge;
    out.shortEdge = options->short_edge;
    out.previewLongEdge = options->preview_long_edge;
    out.interactivePreview = options->interactive_preview != 0;
    out.viewportPreview = options->viewport_preview != 0;
    if (options->viewport_roi && options->viewport_roi->enabled != 0) {
        out.viewportRoi.enabled = true;
        out.viewportRoi.normX0 = options->viewport_roi->norm_x0;
        out.viewportRoi.normY0 = options->viewport_roi->norm_y0;
        out.viewportRoi.normX1 = options->viewport_roi->norm_x1;
        out.viewportRoi.normY1 = options->viewport_roi->norm_y1;
        out.viewportRoi.maxOutputLongEdge = options->viewport_roi->max_output_long_edge;
    }
    out.outputTarget = static_cast<sony2fuji::RenderOutputTarget>(options->output_target);
    out.outputFormat = static_cast<sony2fuji::RenderOutputFormat>(options->output_format);
    out.outputPath = options->output_path ? options->output_path : "";
    out.jpegQuality = options->jpeg_quality;
    out.includeLocation = (options->metadata_privacy_flags & SONY2FUJI_METADATA_PRIVACY_INCLUDE_LOCATION) != 0;
    out.includeSerialNumbers = (options->metadata_privacy_flags & SONY2FUJI_METADATA_PRIVACY_INCLUDE_SERIAL_NUMBERS) != 0;
    return true;
}

inline bool overlapsRenderOptionsInput(
    const sony2fuji_render_options_v1* options,
    const void* outPtr,
    uint64_t outSize
) noexcept {
    if (!options || !outPtr || !outSize) return false;
    if (overlapsBytes(options, sizeof(*options), outPtr, outSize)) return true;
    if (options->viewport_roi &&
        overlapsBytes(options->viewport_roi, sizeof(*options->viewport_roi), outPtr, outSize)) {
        return true;
    }
    if (options->version == SONY2FUJI_RENDER_OPTIONS_V1_VERSION &&
        options->struct_size >= sizeof(*options) &&
        options->input_type != SONY2FUJI_INPUT_RAW &&
        options->input_pixels && options->input_width > 0 && options->input_height > 0) {
        const uint64_t bpp = options->input_pixel_format == SONY2FUJI_PIXEL_RGBA16 ? 8ull
            : ((options->input_pixel_format == SONY2FUJI_PIXEL_RGBA8 ||
                options->input_pixel_format == SONY2FUJI_PIXEL_BGRA8) ? 4ull : 3ull);
        const uint64_t pixels = static_cast<uint64_t>(options->input_width) * options->input_height;
        if (pixels <= UINT64_MAX / bpp &&
            overlapsBytes(options->input_pixels, pixels * bpp, outPtr, outSize)) {
            return true;
        }
    }
    return false;
}

inline void writeViewportRoiResult(
    sony2fuji_viewport_roi_result* outResult,
    const sony2fuji::Pipeline::ViewportRoiResult& r
) noexcept {
    if (!outResult) return;
    const uint32_t size = outResult->struct_size;
    std::memset(outResult, 0, size);
    outResult->struct_size = size;
    outResult->active = r.active ? 1u : 0u;
    outResult->native_x0 = r.nativeX0;
    outResult->native_y0 = r.nativeY0;
    outResult->native_x1 = r.nativeX1;
    outResult->native_y1 = r.nativeY1;
    outResult->full_native_width = r.fullNativeWidth;
    outResult->full_native_height = r.fullNativeHeight;
}

}
}
