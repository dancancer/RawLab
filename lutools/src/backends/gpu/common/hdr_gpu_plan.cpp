#include "backends/gpu/common/hdr_gpu.h"

#include "domain/hdr/hdr_look.h"
#include "domain/color/photo_color_grading.h"
#include "domain/effects/photo_effects.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/tone/photo_tone_curve.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>

namespace sony2fuji::hdr {
namespace {

float outputSharpeningStrengthValue(OutputSharpening level) noexcept {
    switch (level) {
        case OutputSharpening::Low: return 0.20f;
        case OutputSharpening::Standard: return 0.40f;
        case OutputSharpening::High: return 0.70f;
        default: return 0.0f;
    }
}

ToneCurveEndpoints gpuCurveEndpoints(uint32_t processingVersion) noexcept {
    if (processingVersion >= kHdrProcessingFreeCurveXVersion) return ToneCurveEndpoints::Free;
    return processingVersion >= kHdrProcessingV2GradingCurveVersion
        ? ToneCurveEndpoints::FreeY
        : ToneCurveEndpoints::Pinned;
}

ToneCurve gpuMasterToneCurve(const HDRToneOptions& tone, ToneCurveEndpoints endpoints) {
    if (tone.curve.mode == ToneCurveMode::Custom) return ToneCurve(tone.curve, endpoints);
    if (tone.curveStrength == 0.0f) return {};
    auto config = tone.curve;
    const double offset = static_cast<double>(tone.curveStrength) / 1600.0;
    config.mode = ToneCurveMode::Custom;
    config.count = 5;
    config.points[0] = {0.0, 0.0};
    config.points[1] = {0.25, 0.25 - offset};
    config.points[2] = {0.5, 0.5};
    config.points[3] = {0.75, 0.75 + offset};
    config.points[4] = {1.0, 1.0};
    return ToneCurve(config);
}

void packToneCurveToGpu(const ToneCurve& curve, uint32_t segBase, HdrCurveGpuParams& dst, uint32_t slotIndex) noexcept {
    const uint32_t count = std::min<uint32_t>(curve.count(), 32u);
    dst.counts[slotIndex] = count;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& seg = curve.segment(i);
        dst.ranges[segBase + i][0] = static_cast<float>(seg.x0);
        dst.ranges[segBase + i][1] = static_cast<float>(seg.x1);
        dst.ranges[segBase + i][2] = static_cast<float>(seg.y0);
        dst.ranges[segBase + i][3] = static_cast<float>(seg.y1);
        dst.tangents[segBase + i][0] = static_cast<float>(seg.tangent0);
        dst.tangents[segBase + i][1] = static_cast<float>(seg.tangent1);
        dst.tangents[segBase + i][2] = static_cast<float>(seg.x1 - seg.x0);
        dst.tangents[segBase + i][3] = static_cast<float>(seg.y1 - seg.y0);
    }
}

bool hasChannelCurvesActive(const HDRRenderOptions& o) noexcept {
    if (o.processingVersion < kHdrProcessingChannelCurvesVersion) return false;
    for (const auto& ch : o.tone.channels) {
        if (ch.mode == ToneCurveMode::Custom && ch.count >= 2) return true;
    }
    return false;
}

bool hasToneOrColorEditActive(const HDRRenderOptions& o, bool isHdr) noexcept {
    if (o.temperature != 6500.0f || o.tint != 0.0f) return true;
    if (o.exposureEV != 0.0f || o.contrast != 0.0f || o.saturation != 0.0f ||
        o.highlights != 0.0f || o.shadows != 0.0f) {
        return true;
    }
    if (!isHdr && o.processingVersion >= kHdrProcessingRenditionVersion &&
        (o.rendition.sdrExposureEV != 0.0f || o.rendition.sdrContrast != 0.0f || o.rendition.sdrSaturation != 0.0f)) {
        return true;
    }
    if (o.processingVersion >= kHdrProcessingToneVersion) {
        if (o.tone.blackPoint != 0.0f || o.tone.whitePoint != 0.0f || o.tone.curveStrength != 0.0f) return true;
        if (o.tone.curve.mode == ToneCurveMode::Custom && o.tone.curve.count >= 2) return true;
        if (o.processingVersion >= kHdrProcessingV2GradingCurveVersion && o.tone.parametric.active()) return true;
        if (hasChannelCurvesActive(o)) return true;
    }
    if (o.processingVersion >= kHdrProcessingColorVersion) {
        if (o.color.vibrance != 0.0f || o.color.hsl.active() || o.color.grading.active()) return true;
    }
    if (o.processingVersion >= kHdrProcessingLookVersion && o.look && o.lookStrength > 0.0f) return true;
    if (isHdr && o.processingVersion >= kHdrProcessingRenditionVersion && o.rendition.peakLimitEV > 0.0f) return true;
    return false;
}

void populateHdrEditParams(
    int srcWidth, int srcHeight, const HDRRenderOptions& options, bool isHdr,
    const ToneCurve& masterCurve, bool hasParam, HdrGpuRenderPlan& plan) {
    auto& ep = plan.editParams;
    ep.dims[0] = static_cast<uint32_t>(srcWidth);
    ep.dims[1] = static_cast<uint32_t>(srcHeight);
    ep.dims[2] = static_cast<uint32_t>(plan.editWidth);
    ep.dims[3] = static_cast<uint32_t>(plan.editHeight);
    ep.meta[0] = options.processingVersion;
    ep.meta[1] = isHdr ? 1u : 0u;
    ep.meta[2] = plan.integerGeometry ? 1u : 0u;
    ep.meta[3] = static_cast<uint32_t>(std::lround(plan.geomParams.crop[0]));
    ep.geom[0] = static_cast<uint32_t>(std::lround(plan.geomParams.crop[1]));
    ep.geom[1] = plan.geomParams.xform[0];
    ep.geom[2] = plan.geomParams.xform[1];
    ep.geom[3] = plan.geomParams.xform[2];

    const bool useV2 = options.processingVersion >= kHdrProcessingToneVersion;
    ep.flags0[0] = useV2 ? 1u : 0u;
    ep.flags0[1] = masterCurve.active() ? 1u : 0u;
    ep.flags0[2] = hasParam ? 1u : 0u;
    ep.flags0[3] = options.tone.applyToLuminosity ? 1u : 0u;

    const bool hslActive = options.processingVersion >= kHdrProcessingColorVersion && options.color.hsl.active();
    const bool gradingActive = options.processingVersion >= kHdrProcessingColorVersion && options.color.grading.active();
    const bool gradingV2 = options.processingVersion >= kHdrProcessingV2GradingCurveVersion;
    const bool useLook = options.processingVersion >= kHdrProcessingLookVersion &&
                         options.look && options.lookStrength > 0.0f;
    ep.flags1[0] = hslActive ? 1u : 0u;
    ep.flags1[1] = gradingActive ? 1u : 0u;
    ep.flags1[2] = gradingV2 ? 1u : 0u;
    ep.flags1[3] = useLook ? 1u : 0u;

    const bool adjustBase = !isHdr && options.processingVersion >= kHdrProcessingRenditionVersion &&
        (options.rendition.sdrExposureEV != 0.0f || options.rendition.sdrContrast != 0.0f ||
         options.rendition.sdrSaturation != 0.0f);

    ep.flags2[0] = useLook ? static_cast<uint32_t>(options.look->gridSize()) : 0u;
    ep.flags2[1] = (plan.peakLimit > 0.0f) ? 1u : 0u;
    ep.flags2[2] = 1u;
    ep.flags2[3] = (hasChannelCurvesActive(options) ? 1u : 0u) | (adjustBase ? 2u : 0u);

    const RGB wb = hdrRelativeWhiteBalance(options.temperature, options.tint);
    ep.wbExp[0] = wb.r;
    ep.wbExp[1] = wb.g;
    ep.wbExp[2] = wb.b;
    ep.wbExp[3] = std::exp2(options.exposureEV);

    ep.tone0[0] = options.contrast;
    ep.tone0[1] = options.highlights;
    ep.tone0[2] = options.shadows;
    ep.tone0[3] = options.saturation;

    ep.tone1[0] = useV2 ? options.tone.blackPoint : 0.0f;
    ep.tone1[1] = useV2 ? options.tone.whitePoint : 0.0f;
    ep.tone1[2] = useV2 ? options.tone.curveStrength : 0.0f;
    ep.tone1[3] = (options.processingVersion >= kHdrProcessingColorVersion) ? options.color.vibrance : 0.0f;

    ep.rendition[0] = plan.peakLimit;
    ep.rendition[1] = adjustBase ? std::exp2(options.rendition.sdrExposureEV) : 1.0f;
    ep.rendition[2] = adjustBase ? options.rendition.sdrContrast : 0.0f;
    ep.rendition[3] = adjustBase ? options.rendition.sdrSaturation : 0.0f;

    if (useLook) {
        const RGB& dMin = options.look->domainMin();
        const RGB& dMax = options.look->domainMax();
        ep.lookScalars[0] = dMin.r;
        ep.lookScalars[1] = dMax.r;
        ep.lookScalars[2] = options.lookStrength;
        ep.lookScalars[3] = 0.0f;
        ep.domainMin[0] = dMin.r;
        ep.domainMin[1] = dMin.g;
        ep.domainMin[2] = dMin.b;
        ep.domainMax[0] = dMax.r;
        ep.domainMax[1] = dMax.g;
        ep.domainMax[2] = dMax.b;
    }

    for (size_t i = 0; i < 8u; ++i) {
        ep.hslHue[i >> 2u][i & 3u] = options.color.hsl.hue[i];
        ep.hslSat[i >> 2u][i & 3u] = options.color.hsl.saturation[i];
        ep.hslLight[i >> 2u][i & 3u] = options.color.hsl.lightness[i];
    }

    if (gradingActive) {
        const auto gp = colorGradingParameters(options.color.grading);
        for (size_t i = 0; i < 4u; ++i) {
            ep.gradingCoef[i][0] = gp.coefficients[i].r;
            ep.gradingCoef[i][1] = gp.coefficients[i].g;
            ep.gradingCoef[i][2] = gp.coefficients[i].b;
            ep.gradingMix[i] = gp.luminance[i];
        }
        ep.gradingParams[0] = gp.blending;
        ep.gradingParams[1] = gp.balance;
    }
}

void populateHdrCurveParams(
    const HDRRenderOptions& options, ToneCurveEndpoints endpoints,
    const ToneCurve& masterCurve, bool hasParam, HdrCurveGpuParams& curveParams) {
    if (masterCurve.active()) {
        packToneCurveToGpu(masterCurve, 0u, curveParams, 0u);
    }
    if (options.processingVersion >= kHdrProcessingChannelCurvesVersion) {
        for (uint32_t c = 0; c < 3u; ++c) {
            ToneCurve chCurve(options.tone.channels[c], endpoints);
            if (chCurve.active()) {
                packToneCurveToGpu(chCurve, (c + 1u) * 32u, curveParams, c + 1u);
            }
        }
    }
    curveParams.flags[0] = options.tone.applyToLuminosity ? 1u : 0u;
    curveParams.flags[1] = hasParam ? 1u : 0u;
    curveParams.flags[2] = 0u;
    if (hasParam) {
        ToneCurveParametric param(options.tone.parametric);
        const auto& amps = param.amplitudes();
        const auto& splits = param.splits();
        curveParams.parametricAmps[0] = static_cast<float>(amps[0]);
        curveParams.parametricAmps[1] = static_cast<float>(amps[1]);
        curveParams.parametricAmps[2] = static_cast<float>(amps[2]);
        curveParams.parametricAmps[3] = static_cast<float>(amps[3]);
        curveParams.parametricSplits[0] = static_cast<float>(splits[0]);
        curveParams.parametricSplits[1] = static_cast<float>(splits[1]);
        curveParams.parametricSplits[2] = static_cast<float>(splits[2]);
    }
    curveParams.parametricSplits[3] = options.tone.curveStrength;
}

void populateHdrEffectsParams(const HDRRenderOptions& options, HdrGpuRenderPlan& plan) {
    auto& fx = plan.effectsParams;
    fx.dims[0] = static_cast<uint32_t>(plan.outWidth);
    fx.dims[1] = static_cast<uint32_t>(plan.outHeight);
    fx.dims[2] = 0u;
    fx.dims[3] = 0u;
    fx.flags[0] = plan.hasEffects ? 1u : 0u;
    fx.flags[1] = (options.effects.vignetteAmount != 0.0f) ? 1u : 0u;
    fx.flags[2] = (options.effects.grainAmount > 0.0f) ? 1u : 0u;
    fx.flags[3] = static_cast<uint32_t>(options.effects.grainToneCurve);
    fx.vignette[0] = options.effects.vignetteAmount;
    fx.vignette[1] = options.effects.vignetteMidpoint;
    fx.vignette[2] = options.effects.vignetteRoundness;
    fx.vignette[3] = options.effects.vignetteFeather;
    fx.vignetteEx[0] = options.effects.vignetteHighlights;
    fx.vignetteEx[1] = 0.0f;
    fx.vignetteEx[2] = 0.0f;
    fx.vignetteEx[3] = 1.0f;
    fx.grain[0] = options.effects.grainAmount;
    fx.grain[1] = resolveGrainSize(options.effects.grainSize, options.effects.grainFormatPreset);
    fx.grain[2] = resolveGrainRoughness(options.effects.grainRoughness, options.effects.grainFormatPreset);
    fx.grain[3] = 0.0f;
    fx.grainEx[0] = 0.0f;
    fx.grainEx[1] = 0.0f;
    fx.grainEx[2] = 0.0f;
    fx.grainEx[3] = 1.0f;
    fx.extra[0] = plan.peakLimit;
}

} // namespace

bool hdrGpuSupportsRenderOptions(const HDRRenderOptions& options, std::string* unsupportedReason) {
    if (options.processingVersion >= kHdrProcessingLookVersion && options.look && options.lookStrength > 0.0f) {
        const int n = options.look->gridSize();
        if (n < 2 || n > 65) {
            if (unsupportedReason) *unsupportedReason = "HDR look LUT dimensions out of GPU range";
            return false;
        }
    }
    return true;
}

std::vector<RGB> extractHdrLookTable(const HDRLook& look) {
    static std::mutex cacheMutex;
    struct CachedTable {
        std::string fingerprint;
        int gridSize = 0;
        std::vector<RGB> table;
    };
    static std::vector<CachedTable> cache;
    const int n = look.gridSize();
    const std::string& fp = look.fingerprint();
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        for (const auto& entry : cache) {
            if (entry.gridSize == n && entry.fingerprint == fp && !fp.empty()) {
                return entry.table;
            }
        }
    }
    const RGB& dMin = look.domainMin();
    const RGB& dMax = look.domainMax();
    const float denom = static_cast<float>(std::max(1, n - 1));
    std::vector<RGB> table(static_cast<size_t>(n) * n * n);
    for (int z = 0; z < n; ++z) {
        const float fb = dMin.b + (dMax.b - dMin.b) * (static_cast<float>(z) / denom);
        for (int y = 0; y < n; ++y) {
            const float fg = dMin.g + (dMax.g - dMin.g) * (static_cast<float>(y) / denom);
            for (int x = 0; x < n; ++x) {
                const float fr = dMin.r + (dMax.r - dMin.r) * (static_cast<float>(x) / denom);
                table[(static_cast<size_t>(z) * n + y) * n + x] = look.apply({fr, fg, fb}, 1.0f);
            }
        }
    }
    if (!fp.empty()) {
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (cache.size() >= 4u) cache.erase(cache.begin());
        cache.push_back({fp, n, table});
    }
    return table;
}

HdrGeomGpuParams buildHdrGeomGpuParams(
    int srcWidth, int srcHeight, const GeometryOptions& geometry, int outWidth, int outHeight) {
    HdrGeomGpuParams p{};
    p.dims[0] = static_cast<uint32_t>(std::max(0, srcWidth));
    p.dims[1] = static_cast<uint32_t>(std::max(0, srcHeight));
    p.dims[2] = static_cast<uint32_t>(std::max(0, outWidth));
    p.dims[3] = static_cast<uint32_t>(std::max(0, outHeight));
    p.xform[0] = static_cast<uint32_t>((geometry.quarter_turns % 4 + 4) % 4);
    p.xform[1] = geometry.flip_horizontal ? 1u : 0u;
    p.xform[2] = geometry.flip_vertical ? 1u : 0u;
    p.xform[3] = geometry.active() ? 1u : 0u;

    constexpr double kRad = 3.14159265358979323846 / 180.0;
    const int rotW = (p.xform[0] % 2u) ? srcHeight : srcWidth;
    const int rotH = (p.xform[0] % 2u) ? srcWidth : srcHeight;
    const double cosine = std::cos(static_cast<double>(geometry.straighten_degrees) * kRad);
    const double sine = std::sin(static_cast<double>(geometry.straighten_degrees) * kRad);
    const double absSin = std::abs(sine);
    const double perspScale = 1.0 / (1.0 + 0.25 * std::abs(geometry.perspective_horizontal) +
        0.25 * std::abs(geometry.perspective_vertical));
    const double w = std::max(1, static_cast<int>(std::floor(rotW * perspScale)));
    const double h = std::max(1, static_cast<int>(std::floor(rotH * perspScale)));
    const double scale = std::min(w / (w * std::abs(cosine) + h * absSin), h / (w * absSin + h * std::abs(cosine)));
    const int cw = std::max(1, static_cast<int>(std::floor(w * scale)));
    const int ch = std::max(1, static_cast<int>(std::floor(h * scale)));
    const int cropX = std::clamp(static_cast<int>(std::floor(static_cast<double>(geometry.crop_x) * cw)), 0, std::max(0, cw - 1));
    const int cropY = std::clamp(static_cast<int>(std::floor(static_cast<double>(geometry.crop_y) * ch)), 0, std::max(0, ch - 1));

    p.crop[0] = static_cast<float>(cropX);
    p.crop[1] = static_cast<float>(cropY);
    p.crop[2] = static_cast<float>(cw);
    p.crop[3] = static_cast<float>(ch);
    p.coeffs[0] = static_cast<float>(cosine);
    p.coeffs[1] = static_cast<float>(sine);
    p.coeffs[2] = static_cast<float>(geometry.perspective_horizontal);
    p.coeffs[3] = static_cast<float>(geometry.perspective_vertical);
    p.canvas[0] = static_cast<float>(scale);
    p.canvas[1] = static_cast<float>(rotW);
    p.canvas[2] = static_cast<float>(rotH);
    p.canvas[3] = 0.0f;
    return p;
}

HdrDetailGpuParams buildHdrDetailGpuParams(
    int width, int height, const HDRDetailOptions& detail, float veil, float peakLimit) {
    HdrDetailGpuParams p{};
    const int halo = detail.halo(width, height);
    p.dims[0] = static_cast<uint32_t>(std::max(0, width));
    p.dims[1] = static_cast<uint32_t>(std::max(0, height));
    p.dims[2] = static_cast<uint32_t>(std::max(0, halo));
    p.dims[3] = 0u;
    p.scalars[0] = detail.sharpening;
    p.scalars[1] = detail.clarity;
    p.scalars[2] = detail.dehaze;
    p.scalars[3] = detail.denoise;
    p.extra[0] = veil;
    p.extra[1] = peakLimit;
    p.extra[2] = 0.0f;
    p.extra[3] = 0.0f;
    return p;
}

HdrDetailGpuParams buildHdrOutputSharpenGpuParams(
    int width, int height, OutputSharpening level, float peakLimit) {
    HdrDetailGpuParams p{};
    p.dims[0] = static_cast<uint32_t>(std::max(0, width));
    p.dims[1] = static_cast<uint32_t>(std::max(0, height));
    p.dims[2] = 0u;
    p.dims[3] = 4u;
    p.extra[1] = peakLimit;
    p.extra[2] = outputSharpeningStrengthValue(level);
    return p;
}

HdrDisplayGpuParams buildHdrDisplayGpuParams(
    int width, int height, float displayHeadroom, float contentHeadroom, uint32_t flags, uint32_t strideBytes) {
    HdrDisplayGpuParams p{};
    const uint32_t w = static_cast<uint32_t>(std::max(0, width));
    const uint32_t h = static_cast<uint32_t>(std::max(0, height));
    p.dims[0] = w;
    p.dims[1] = h;
    p.dims[2] = w * h;
    p.dims[3] = flags;
    p.strides[0] = strideBytes;
    const float dh = std::isfinite(displayHeadroom) ? std::min(65504.0f, std::max(1.0f, displayHeadroom)) : 1.0f;
    const float ch = contentHeadroom;
    float shoulderA = 0.0f;
    const bool showHdr = (flags & kDisplaySdr) == 0u && dh > 1.0f;
    if (showHdr && ch > dh) {
        shoulderA = (ch - dh) / ((dh - 1.0f) * (ch - 1.0f));
    }
    p.headroom[0] = dh;
    p.headroom[1] = ch;
    p.headroom[2] = shoulderA;
    p.headroom[3] = showHdr ? 0.0f : 1.0f;
    return p;
}

HdrGpuRenderPlan buildHdrGpuRenderPlan(
    int srcWidth, int srcHeight, const HDRRenderOptions& options, bool isHdr) {
    HdrGpuRenderPlan plan{};
    plan.isHdr = isHdr;
    plan.srcWidth = srcWidth;
    plan.srcHeight = srcHeight;

    const bool geomActive = options.geometry.active();
    const bool integerGeom = geomActive &&
        options.geometry.straighten_degrees == 0.0f &&
        options.geometry.perspective_horizontal == 0.0f &&
        options.geometry.perspective_vertical == 0.0f;
    plan.integerGeometry = integerGeom;
    plan.hasNonIntegerGeometry = geomActive && !integerGeom;

    const auto geomSize = geometryOutputSize(srcWidth, srcHeight, options.geometry);
    plan.geomWidth = geomSize.first;
    plan.geomHeight = geomSize.second;
    plan.editWidth = integerGeom ? plan.geomWidth : srcWidth;
    plan.editHeight = integerGeom ? plan.geomHeight : srcHeight;

    const auto outSize = hdrResizeSize(plan.geomWidth, plan.geomHeight, options.longEdge);
    plan.outWidth = outSize.first;
    plan.outHeight = outSize.second;
    plan.needsResize = (plan.outWidth != plan.geomWidth || plan.outHeight != plan.geomHeight);

    plan.hasEdit = hasToneOrColorEditActive(options, isHdr);
    plan.hasDetail = options.hasDetail();
    plan.hasEffects = options.hasPhotoEffects();
    plan.outputSharpenStrength = outputSharpeningStrengthValue(options.outputSharpening);
    plan.hasOutputSharpening = plan.outputSharpenStrength > 0.0f && plan.outWidth > 1 && plan.outHeight > 1;
    plan.peakLimit = (isHdr && options.processingVersion >= kHdrProcessingRenditionVersion &&
                      options.rendition.peakLimitEV > 0.0f)
        ? std::exp2(options.rendition.peakLimitEV)
        : 0.0f;

    plan.geomParams = buildHdrGeomGpuParams(srcWidth, srcHeight, options.geometry, plan.geomWidth, plan.geomHeight);

    const bool useV2 = options.processingVersion >= kHdrProcessingToneVersion;
    const auto endpoints = gpuCurveEndpoints(options.processingVersion);
    ToneCurve masterCurve = useV2 ? gpuMasterToneCurve(options.tone, endpoints) : ToneCurve();
    const bool hasParam = options.processingVersion >= kHdrProcessingV2GradingCurveVersion &&
                          options.tone.parametric.active();

    populateHdrEditParams(srcWidth, srcHeight, options, isHdr, masterCurve, hasParam, plan);
    populateHdrCurveParams(options, endpoints, masterCurve, hasParam, plan.curveParams);

    plan.resampleParams.dims[0] = static_cast<uint32_t>(plan.geomWidth);
    plan.resampleParams.dims[1] = static_cast<uint32_t>(plan.geomHeight);
    plan.resampleParams.dims[2] = static_cast<uint32_t>(plan.outWidth);
    plan.resampleParams.dims[3] = static_cast<uint32_t>(plan.outHeight);

    plan.detailParams = buildHdrDetailGpuParams(
        plan.outWidth, plan.outHeight, options.detail, 0.0f, plan.peakLimit);

    populateHdrEffectsParams(options, plan);

    plan.outputSharpenParams = buildHdrOutputSharpenGpuParams(
        plan.outWidth, plan.outHeight, options.outputSharpening, plan.peakLimit);
    return plan;
}

} // namespace sony2fuji::hdr
