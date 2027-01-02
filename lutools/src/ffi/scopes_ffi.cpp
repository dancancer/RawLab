#include "sony2fuji/ffi/sony2fuji_c.h"

#include "domain/color/scopes.h"
#include "ffi/sony2fuji_c_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <new>

namespace {

static_assert(sizeof(sony2fuji_scope_probe_query_v1) == 16, "Scope probe query C ABI size");
static_assert(sizeof(sony2fuji_scope_probe_result_v1) == 96, "Scope probe result C ABI size");
static_assert(sizeof(sony2fuji_scope_waveform_col_stats_v1) == 24, "Scope waveform col stats C ABI size");
static_assert(sizeof(sony2fuji_scope_vectorscope_target_v1) == 16, "Scope vectorscope target C ABI size");
static_assert(sizeof(void*) != 8 || sizeof(sony2fuji_scopes_config_v1) == 136, "Scopes config C ABI size");
static_assert(sizeof(void*) != 8 || sizeof(sony2fuji_scopes_result_v1) == 696, "Scopes result C ABI size");

bool buildToneCurveSet(
    const sony2fuji_tone_curve_set_v2_config* cfg,
    sony2fuji::ScopeToneCurveSet& outSet
) {
    outSet = {};
    if (!cfg) {
        return true;
    }
    std::array<sony2fuji::ToneCurveConfig, 4> coreCurves{};
    sony2fuji::ToneCurveParametricConfig paramCfg;
    sony2fuji::ToneCurveAlgorithm algorithm = sony2fuji::ToneCurveAlgorithm::PerChannel;
    bool applyToLuminosity = false;
    float sCurve = 0.0f;

    if (cfg->version == SONY2FUJI_TONE_CURVE_SET_V3_CONFIG_VERSION) {
        sony2fuji::ffi_detail::CoreToneCurveSetV3 coreV3;
        if (!sony2fuji::ffi_detail::toCoreToneCurveSetV3(
                *reinterpret_cast<const sony2fuji_tone_curve_set_v3_config*>(cfg), coreV3)) {
            return false;
        }
        coreCurves = coreV3.curves;
        paramCfg = coreV3.parametric;
        algorithm = coreV3.algorithm;
        applyToLuminosity = coreV3.applyToLuminosity;
        sCurve = coreV3.sCurve;
    } else {
        if (cfg->version != SONY2FUJI_TONE_CURVE_SET_V2_CONFIG_VERSION ||
            cfg->struct_size != sizeof(*cfg) ||
            (cfg->apply_to_luminosity != 0 && cfg->apply_to_luminosity != 1) ||
            cfg->reserved != 0) {
            return false;
        }
        for (size_t i = 0; i < 4; ++i) {
            if (!sony2fuji::ffi_detail::toCoreToneCurveConfig(cfg->curves[i], coreCurves[i])) {
                return false;
            }
        }
        if (!sony2fuji::ffi_detail::toCoreParametricCurveConfig(cfg->parametric, paramCfg)) {
            return false;
        }
        applyToLuminosity = cfg->apply_to_luminosity != 0;
    }

    for (size_t i = 0; i < 4; ++i) {
        if (!sony2fuji::validToneCurve(coreCurves[i], sony2fuji::ToneCurveEndpoints::Free, algorithm)) {
            return false;
        }
    }
    outSet.algorithm = algorithm;
    outSet.applyToLuminosity = applyToLuminosity;
    outSet.sCurve = sCurve;
    outSet.parametric = sony2fuji::ToneCurveParametric(paramCfg, algorithm);
    outSet.active = outSet.parametric.active() || std::abs(outSet.sCurve) > 1e-6f;
    for (size_t i = 0; i < 4; ++i) {
        outSet.curves[i] = sony2fuji::ToneCurve(coreCurves[i], sony2fuji::ToneCurveEndpoints::Free, algorithm);
        outSet.active = outSet.active || outSet.curves[i].active();
    }
    return true;
}

bool validOutBufferNoOverlap(
    const sony2fuji_buffer* image,
    const sony2fuji_scopes_config_v1* config,
    const sony2fuji_scopes_result_v1* out
) noexcept {
    using sony2fuji::ffi_detail::overlapsBytes;
    if (overlapsBytes(image, sizeof(*image), out, sizeof(*out)) ||
        overlapsBytes(config, sizeof(*config), out, sizeof(*out))) {
        return false;
    }

    const struct {
        const void* ptr;
        uint64_t bytes;
    } outRegions[] = {
        {out->luma_waveform, static_cast<uint64_t>(out->luma_waveform_capacity) * sizeof(float)},
        {out->parade_r, static_cast<uint64_t>(out->parade_capacity) * sizeof(float)},
        {out->parade_g, static_cast<uint64_t>(out->parade_capacity) * sizeof(float)},
        {out->parade_b, static_cast<uint64_t>(out->parade_capacity) * sizeof(float)},
        {out->vectorscope, static_cast<uint64_t>(out->vectorscope_capacity) * sizeof(float)},
        {out->waveform_col_stats,
         static_cast<uint64_t>(out->waveform_col_stats_capacity) * sizeof(sony2fuji_scope_waveform_col_stats_v1)},
    };

    for (size_t i = 0; i < sizeof(outRegions) / sizeof(outRegions[0]); ++i) {
        const auto& reg = outRegions[i];
        if (!reg.ptr || reg.bytes == 0) continue;
        if (overlapsBytes(reg.ptr, reg.bytes, image->data, image->size_bytes) ||
            overlapsBytes(reg.ptr, reg.bytes, config, sizeof(*config)) ||
            overlapsBytes(reg.ptr, reg.bytes, out, sizeof(*out))) {
            return false;
        }
        for (size_t j = i + 1; j < sizeof(outRegions) / sizeof(outRegions[0]); ++j) {
            if (outRegions[j].ptr && outRegions[j].bytes > 0 &&
                overlapsBytes(reg.ptr, reg.bytes, outRegions[j].ptr, outRegions[j].bytes)) {
                return false;
            }
        }
    }
    return true;
}

}

extern "C" {

sony2fuji_status sony2fuji_compute_scopes(
    const sony2fuji_buffer* image,
    const sony2fuji_scopes_config_v1* config,
    sony2fuji_scopes_result_v1* out_result
) {
    if (!image || !config || !out_result ||
        config->version != SONY2FUJI_SCOPES_CONFIG_VERSION ||
        config->struct_size != sizeof(*config) ||
        config->reserved0 != 0 ||
        out_result->version != SONY2FUJI_SCOPES_RESULT_VERSION ||
        out_result->struct_size != sizeof(*out_result) ||
        out_result->reserved0 != 0 ||
        out_result->reserved1 != 0 ||
        out_result->reserved2 != 0) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    if (!validOutBufferNoOverlap(image, config, out_result)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    try {
        sony2fuji::ScopeToneCurveSet toneCurveSet;
        if (!buildToneCurveSet(config->tone_curve, toneCurveSet)) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }

        const sony2fuji::PixelBufferView view{
            image->data,
            image->size_bytes,
            image->width,
            image->height,
            image->stride_bytes,
            static_cast<sony2fuji::PixelBufferFormat>(image->pixel_format),
        };

        sony2fuji::ScopesRequest req;
        req.flags = config->flags;
        req.sampleStride = config->sample_stride;
        req.waveformCols = config->waveform_cols;
        req.waveformRows = config->waveform_rows;
        req.paradeCols = config->parade_cols;
        req.paradeRows = config->parade_rows;
        req.vectorscopeSize = config->vectorscope_size;
        req.toneCurveSampleMode = config->tone_curve_sample_mode;
        req.toneCurve = config->tone_curve ? &toneCurveSet : nullptr;
        req.anchorCount = config->anchor_count;
        if (config->anchor_count > SONY2FUJI_SCOPES_MAX_PINNED_ANCHORS) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        for (uint32_t i = 0; i < SONY2FUJI_SCOPES_MAX_PINNED_ANCHORS; ++i) {
            req.anchors[i] = config->anchors[i];
        }
        req.liveProbe = config->live_probe;

        sony2fuji::ScopesOutputViews outViews;
        outViews.lumaWaveform = out_result->luma_waveform;
        outViews.lumaWaveformCapacity = out_result->luma_waveform_capacity;
        outViews.paradeR = out_result->parade_r;
        outViews.paradeG = out_result->parade_g;
        outViews.paradeB = out_result->parade_b;
        outViews.paradeCapacity = out_result->parade_capacity;
        outViews.vectorscope = out_result->vectorscope;
        outViews.vectorscopeCapacity = out_result->vectorscope_capacity;
        outViews.waveformColStats = out_result->waveform_col_stats;
        outViews.waveformColStatsCapacity = out_result->waveform_col_stats_capacity;

        sony2fuji::ScopesMetadata meta;
        const sony2fuji::RenderStatus status = sony2fuji::computeScopesBuffer(view, req, outViews, meta);
        if (status != sony2fuji::RenderStatus::Ok) {
            return toFfiStatus(status);
        }

        out_result->sampled_width = meta.sampledWidth;
        out_result->sampled_height = meta.sampledHeight;
        out_result->effective_stride = meta.effectiveStride;
        out_result->sampled_pixels = meta.sampledPixels;
        for (size_t i = 0; i < 6; ++i) {
            out_result->vectorscope_targets[i] = meta.vectorscopeTargets[i];
        }
        out_result->skin_line_x0 = meta.skinLineX0;
        out_result->skin_line_y0 = meta.skinLineY0;
        out_result->skin_line_x1 = meta.skinLineX1;
        out_result->skin_line_y1 = meta.skinLineY1;
        for (size_t i = 0; i < SONY2FUJI_SCOPES_MAX_PINNED_ANCHORS; ++i) {
            out_result->anchors[i] = meta.anchors[i];
        }
        out_result->live_probe = meta.liveProbe;
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_scopes_project_rgb(
    float r,
    float g,
    float b,
    float norm_x,
    const sony2fuji_tone_curve_set_v2_config* tone_curve,
    sony2fuji_scope_tone_curve_sample_mode sample_mode,
    sony2fuji_scope_probe_result_v1* out_probe
) {
    if (!out_probe ||
        !std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b) || !std::isfinite(norm_x) ||
        norm_x < 0.0f || norm_x > 1.0f ||
        (sample_mode != SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT &&
         sample_mode != SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_INPUT)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::ScopeToneCurveSet toneCurveSet;
        if (!buildToneCurveSet(tone_curve, toneCurveSet)) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        *out_probe = {};
        sony2fuji::projectScopeRgb(
            static_cast<double>(r),
            static_cast<double>(g),
            static_cast<double>(b),
            static_cast<double>(norm_x),
            1u,
            tone_curve ? &toneCurveSet : nullptr,
            sample_mode,
            *out_probe);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_scopes_render_trace(
    sony2fuji_scope_trace_kind kind,
    sony2fuji_scope_trace_pixel_format pixel_format,
    uint32_t width,
    uint32_t height,
    const float* plane0,
    const float* plane1,
    const float* plane2,
    uint8_t* out_pixels,
    size_t out_size_bytes
) {
    if (pixel_format != SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8 &&
        pixel_format != SONY2FUJI_SCOPE_TRACE_PIXEL_PBGRA8) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (width == 0 || width > sony2fuji::kScopesMaxDimension ||
        height == 0 || height > sony2fuji::kScopesMaxDimension ||
        !plane0 || !out_pixels) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    size_t requiredBytes = 0;
    if (kind == SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM) {
        if (plane1 != nullptr || plane2 != nullptr) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        requiredBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    } else if (kind == SONY2FUJI_SCOPE_TRACE_RGB_PARADE) {
        if (!plane1 || !plane2) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        requiredBytes = static_cast<size_t>(width) * 3u * static_cast<size_t>(height) * 4u;
    } else if (kind == SONY2FUJI_SCOPE_TRACE_VECTORSCOPE) {
        if (width != height || plane1 != nullptr || plane2 != nullptr) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        requiredBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    } else {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    if (out_size_bytes < requiredBytes) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    const uint64_t planeBytes =
        static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * sizeof(float);
    using sony2fuji::ffi_detail::overlapsBytes;
    if (overlapsBytes(plane0, planeBytes, out_pixels, requiredBytes) ||
        (plane1 && overlapsBytes(plane1, planeBytes, out_pixels, requiredBytes)) ||
        (plane2 && overlapsBytes(plane2, planeBytes, out_pixels, requiredBytes))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    return toFfiStatus(sony2fuji::renderScopeTrace(
        kind,
        pixel_format,
        width,
        height,
        plane0,
        plane1,
        plane2,
        out_pixels,
        out_size_bytes));
}

}
