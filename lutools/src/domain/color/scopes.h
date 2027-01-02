#pragma once

#include "domain/tone/photo_tone_curve.h"
#include "base/pixel_buffer.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <array>
#include <cstdint>

namespace sony2fuji {

inline constexpr uint32_t kScopesMaxDimension = 512u;

struct ScopeToneCurveSet {
    bool active = false;
    bool applyToLuminosity = false;
    ToneCurveAlgorithm algorithm = ToneCurveAlgorithm::PerChannel;
    float sCurve = 0.0f;
    ToneCurveParametric parametric;
    std::array<ToneCurve, 4> curves{};

    double evaluateChannel(size_t channel, double x) const noexcept;
    double invertChannel(size_t channel, double y) const noexcept;
};

struct ScopesRequest {
    uint32_t flags = 0;
    uint32_t sampleStride = 0;
    uint32_t waveformCols = 0;
    uint32_t waveformRows = 0;
    uint32_t paradeCols = 0;
    uint32_t paradeRows = 0;
    uint32_t vectorscopeSize = 0;
    sony2fuji_scope_tone_curve_sample_mode toneCurveSampleMode =
        SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT;
    const ScopeToneCurveSet* toneCurve = nullptr;
    uint32_t anchorCount = 0;
    std::array<sony2fuji_scope_probe_query_v1, SONY2FUJI_SCOPES_MAX_PINNED_ANCHORS> anchors{};
    sony2fuji_scope_probe_query_v1 liveProbe{};
};

struct ScopesOutputViews {
    float* lumaWaveform = nullptr;
    uint32_t lumaWaveformCapacity = 0;
    float* paradeR = nullptr;
    float* paradeG = nullptr;
    float* paradeB = nullptr;
    uint32_t paradeCapacity = 0;
    float* vectorscope = nullptr;
    uint32_t vectorscopeCapacity = 0;
    sony2fuji_scope_waveform_col_stats_v1* waveformColStats = nullptr;
    uint32_t waveformColStatsCapacity = 0;
};

struct ScopesMetadata {
    uint32_t sampledWidth = 0;
    uint32_t sampledHeight = 0;
    uint32_t effectiveStride = 0;
    uint64_t sampledPixels = 0;
    std::array<sony2fuji_scope_vectorscope_target_v1, 6> vectorscopeTargets{};
    float skinLineX0 = 0.5f;
    float skinLineY0 = 0.5f;
    float skinLineX1 = 0.5f;
    float skinLineY1 = 0.5f;
    std::array<sony2fuji_scope_probe_result_v1, SONY2FUJI_SCOPES_MAX_PINNED_ANCHORS> anchors{};
    sony2fuji_scope_probe_result_v1 liveProbe{};
};

void fillVectorscopeGraticule(
    std::array<sony2fuji_scope_vectorscope_target_v1, 6>& outTargets,
    float& outSkinX0,
    float& outSkinY0,
    float& outSkinX1,
    float& outSkinY1
) noexcept;

void projectScopeRgb(
    double r,
    double g,
    double b,
    double normX,
    uint32_t sampleCount,
    const ScopeToneCurveSet* toneCurve,
    sony2fuji_scope_tone_curve_sample_mode sampleMode,
    sony2fuji_scope_probe_result_v1& outProbe
) noexcept;

RenderStatus computeScopesBuffer(
    const PixelBufferView& view,
    const ScopesRequest& request,
    const ScopesOutputViews& outputs,
    ScopesMetadata& outMeta
);

RenderStatus renderScopeTrace(
    sony2fuji_scope_trace_kind kind,
    sony2fuji_scope_trace_pixel_format pixelFormat,
    uint32_t width,
    uint32_t height,
    const float* plane0,
    const float* plane1,
    const float* plane2,
    uint8_t* outPixels,
    size_t outSizeBytes
) noexcept;

}
