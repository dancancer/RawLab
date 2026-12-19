#include "domain/color/scopes.h"

#include "base/parallel_pixels.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace sony2fuji {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kLumaR = 0.2126;
constexpr double kLumaG = 0.7152;
constexpr double kLumaB = 0.0722;
constexpr double kCbDiv = 2.0 * (1.0 - kLumaB); // 1.8556
constexpr double kCrDiv = 2.0 * (1.0 - kLumaR); // 1.5748
constexpr double kYCbCrToGCb = (kLumaB * kCbDiv) / kLumaG; // 0.187324...
constexpr double kYCbCrToGCr = (kLumaR * kCrDiv) / kLumaG; // 0.468124...
constexpr double kVectorscopeScale = 0.8;       // [-0.625, +0.625] -> [0, 1]
constexpr double kWaveformTraceGamma = 0.45;
constexpr double kVectorscopeTraceGamma = 0.42;
constexpr double kVectorscopeTraceYBase = 0.72;
constexpr double kSkinToneAngleRad = 123.0 * (kPi / 180.0);
constexpr uint64_t kAutoExactPixelLimit = 2100000ull;

inline uint8_t clampTraceByte(double v) noexcept {
    return static_cast<uint8_t>(std::clamp<long long>(std::llround(v), 0ll, 255ll));
}

inline void writeTracePixel(
    uint8_t* dst,
    sony2fuji_scope_trace_pixel_format pixelFormat,
    uint8_t r,
    uint8_t g,
    uint8_t b,
    uint8_t a
) noexcept {
    if (pixelFormat == SONY2FUJI_SCOPE_TRACE_PIXEL_PBGRA8) {
        const uint32_t au = static_cast<uint32_t>(a);
        dst[0] = static_cast<uint8_t>((static_cast<uint32_t>(b) * au + 127u) / 255u);
        dst[1] = static_cast<uint8_t>((static_cast<uint32_t>(g) * au + 127u) / 255u);
        dst[2] = static_cast<uint8_t>((static_cast<uint32_t>(r) * au + 127u) / 255u);
        dst[3] = a;
    } else {
        dst[0] = r;
        dst[1] = g;
        dst[2] = b;
        dst[3] = a;
    }
}

enum class PixelFormatKind : uint8_t {
    Rgb8,
    Rgba8,
    Bgra8,
    Rgba16
};

inline bool validateScopesBuffer(
    const PixelBufferView& view,
    PixelFormatKind& outKind,
    size_t& outBpp
) noexcept {
    if (!view.data || view.width == 0 || view.height == 0 || view.strideBytes == 0 ||
        view.width > static_cast<uint32_t>(INT_MAX) ||
        view.height > static_cast<uint32_t>(INT_MAX) ||
        view.width > UINT32_MAX / 8u ||
        static_cast<uint64_t>(view.width) * view.height > UINT32_MAX) {
        return false;
    }
    switch (view.format) {
        case PixelBufferFormat::RGB8:
            outKind = PixelFormatKind::Rgb8;
            outBpp = 3;
            break;
        case PixelBufferFormat::RGBA8:
            outKind = PixelFormatKind::Rgba8;
            outBpp = 4;
            break;
        case PixelBufferFormat::BGRA8:
            outKind = PixelFormatKind::Bgra8;
            outBpp = 4;
            break;
        case PixelBufferFormat::RGBA16:
            outKind = PixelFormatKind::Rgba16;
            outBpp = 8;
            break;
        default:
            return false;
    }
    const uint64_t rowBytes = static_cast<uint64_t>(view.width) * outBpp;
    if (rowBytes > static_cast<uint64_t>(view.strideBytes)) {
        return false;
    }
    const uint64_t requiredBytes =
        static_cast<uint64_t>(view.strideBytes) * (view.height - 1u) + rowBytes;
    return requiredBytes <= view.sizeBytes;
}

inline void decodeRgb(
    const uint8_t* px,
    PixelFormatKind kind,
    double& r,
    double& g,
    double& b
) noexcept {
    switch (kind) {
        case PixelFormatKind::Rgb8:
        case PixelFormatKind::Rgba8:
            r = static_cast<double>(px[0]) / 255.0;
            g = static_cast<double>(px[1]) / 255.0;
            b = static_cast<double>(px[2]) / 255.0;
            return;
        case PixelFormatKind::Bgra8:
            r = static_cast<double>(px[2]) / 255.0;
            g = static_cast<double>(px[1]) / 255.0;
            b = static_cast<double>(px[0]) / 255.0;
            return;
        case PixelFormatKind::Rgba16: {
            const uint16_t r16 = static_cast<uint16_t>(px[0]) | (static_cast<uint16_t>(px[1]) << 8);
            const uint16_t g16 = static_cast<uint16_t>(px[2]) | (static_cast<uint16_t>(px[3]) << 8);
            const uint16_t b16 = static_cast<uint16_t>(px[4]) | (static_cast<uint16_t>(px[5]) << 8);
            r = static_cast<double>(r16) / 65535.0;
            g = static_cast<double>(g16) / 65535.0;
            b = static_cast<double>(b16) / 65535.0;
            return;
        }
    }
}

inline void rgbToRec709YCbCr(
    double r,
    double g,
    double b,
    double& outY,
    double& outCb,
    double& outCr,
    double& outVx,
    double& outVy
) noexcept {
    const double rc = std::clamp(r, 0.0, 1.0);
    const double gc = std::clamp(g, 0.0, 1.0);
    const double bc = std::clamp(b, 0.0, 1.0);
    const double y = std::clamp(kLumaR * rc + kLumaG * gc + kLumaB * bc, 0.0, 1.0);
    const double cb = std::clamp((bc - y) / kCbDiv, -0.5, 0.5);
    const double cr = std::clamp((rc - y) / kCrDiv, -0.5, 0.5);
    outY = y;
    outCb = cb;
    outCr = cr;
    outVx = std::clamp(0.5 + cb * kVectorscopeScale, 0.0, 1.0);
    outVy = std::clamp(0.5 - cr * kVectorscopeScale, 0.0, 1.0);
}

inline uint32_t unitToBin(double v, uint32_t binCount) noexcept {
    if (binCount <= 1u) return 0u;
    const double vc = std::clamp(v, 0.0, 1.0);
    const double scaled = std::floor(vc * static_cast<double>(binCount));
    const int64_t idx = static_cast<int64_t>(scaled);
    return static_cast<uint32_t>(std::clamp<int64_t>(idx, 0, static_cast<int64_t>(binCount) - 1));
}

inline RenderStatus sampleProbe(
    const PixelBufferView& view,
    PixelFormatKind kind,
    size_t bpp,
    const sony2fuji_scope_probe_query_v1& query,
    const ScopeToneCurveSet* toneCurve,
    sony2fuji_scope_tone_curve_sample_mode sampleMode,
    sony2fuji_scope_probe_result_v1& outProbe
) noexcept {
    outProbe = {};
    if (query.active == 0) {
        return RenderStatus::Ok;
    }
    if (!std::isfinite(query.norm_x) || !std::isfinite(query.norm_y) ||
        query.norm_x < 0.0f || query.norm_x > 1.0f ||
        query.norm_y < 0.0f || query.norm_y > 1.0f) {
        return RenderStatus::InvalidArgument;
    }

    const int64_t w = static_cast<int64_t>(view.width);
    const int64_t h = static_cast<int64_t>(view.height);
    const double nx = static_cast<double>(query.norm_x);
    const double ny = static_cast<double>(query.norm_y);
    const int64_t cx = w == 1 ? 0 : std::clamp<int64_t>(std::llround(nx * static_cast<double>(w - 1)), 0, w - 1);
    const int64_t cy = h == 1 ? 0 : std::clamp<int64_t>(std::llround(ny * static_cast<double>(h - 1)), 0, h - 1);
    const int64_t rad = static_cast<int64_t>(std::min<uint32_t>(query.radius_px, std::max(view.width, view.height)));
    const int64_t x0 = std::max<int64_t>(0, cx - rad);
    const int64_t x1 = std::min<int64_t>(w - 1, cx + rad);
    const int64_t y0 = std::max<int64_t>(0, cy - rad);
    const int64_t y1 = std::min<int64_t>(h - 1, cy + rad);

    const auto* base = static_cast<const uint8_t*>(view.data);
    double sumR = 0.0;
    double sumG = 0.0;
    double sumB = 0.0;
    uint64_t count = 0;
    for (int64_t y = y0; y <= y1; ++y) {
        const uint8_t* row = base + static_cast<size_t>(y) * view.strideBytes;
        for (int64_t x = x0; x <= x1; ++x) {
            double r = 0.0, g = 0.0, b = 0.0;
            decodeRgb(row + static_cast<size_t>(x) * bpp, kind, r, g, b);
            sumR += r;
            sumG += g;
            sumB += b;
            ++count;
        }
    }
    if (count == 0) {
        return RenderStatus::InvalidArgument;
    }

    const double inv = 1.0 / static_cast<double>(count);
    const uint32_t clampedCount = static_cast<uint32_t>(
        std::min<uint64_t>(count, std::numeric_limits<uint32_t>::max()));
    projectScopeRgb(sumR * inv, sumG * inv, sumB * inv, nx, clampedCount, toneCurve, sampleMode, outProbe);
    return RenderStatus::Ok;
}

inline double quantileFromSortedOrNth(std::vector<float>& vals, double q) {
    if (vals.empty()) return 0.0;
    const int64_t n = static_cast<int64_t>(vals.size());
    int64_t idx = static_cast<int64_t>(std::nearbyint(q * static_cast<double>(n - 1)));
    idx = std::clamp<int64_t>(idx, 0, n - 1);
    std::nth_element(vals.begin(), vals.begin() + idx, vals.end());
    return static_cast<double>(vals[static_cast<size_t>(idx)]);
}

} // namespace

double ScopeToneCurveSet::evaluateChannel(size_t channel, double x) const noexcept {
    double v = std::clamp(x, 0.0, 1.0);
    if (!active) return v;
    if (channel == 0) {
        if (parametric.active()) {
            v = parametric.evaluate(v);
        }
        if (curves[0].active()) {
            v = curves[0].evaluate(v);
        }
        return std::clamp(v, 0.0, 1.0);
    }
    if (channel < curves.size() && curves[channel].active()) {
        return std::clamp(curves[channel].evaluate(v), 0.0, 1.0);
    }
    return v;
}

double ScopeToneCurveSet::invertChannel(size_t channel, double y) const noexcept {
    const double yc = std::clamp(y, 0.0, 1.0);
    if (!active) return yc;
    const bool isChActive = channel == 0
        ? (parametric.active() || curves[0].active())
        : (channel < curves.size() && curves[channel].active());
    if (!isChActive) return yc;

    const double yMin = evaluateChannel(channel, 0.0);
    const double yMax = evaluateChannel(channel, 1.0);
    if (yc <= yMin) {
        if (channel < curves.size() && curves[channel].active() && curves[channel].count() > 0 &&
            !(channel == 0 && parametric.active())) {
            return std::clamp(curves[channel].segment(0).x0, 0.0, 1.0);
        }
        return 0.0;
    }
    if (yc >= yMax) {
        if (channel < curves.size() && curves[channel].active() && curves[channel].count() > 0 &&
            !(channel == 0 && parametric.active())) {
            return std::clamp(curves[channel].segment(curves[channel].count() - 1).x1, 0.0, 1.0);
        }
        return 1.0;
    }

    double lo = 0.0;
    double hi = 1.0;
    for (int iter = 0; iter < 48; ++iter) {
        const double mid = 0.5 * (lo + hi);
        if (evaluateChannel(channel, mid) < yc) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return 0.5 * (lo + hi);
}

void fillVectorscopeGraticule(
    std::array<sony2fuji_scope_vectorscope_target_v1, 6>& outTargets,
    float& outSkinX0,
    float& outSkinY0,
    float& outSkinX1,
    float& outSkinY1
) noexcept {
    constexpr std::array<std::array<double, 3>, 6> kPrimaries = {{
        {1.0, 0.0, 0.0}, // Red
        {1.0, 1.0, 0.0}, // Yellow
        {0.0, 1.0, 0.0}, // Green
        {0.0, 1.0, 1.0}, // Cyan
        {0.0, 0.0, 1.0}, // Blue
        {1.0, 0.0, 1.0}, // Magenta
    }};
    for (size_t i = 0; i < kPrimaries.size(); ++i) {
        const auto& p = kPrimaries[i];
        double y75 = 0.0, cb75 = 0.0, cr75 = 0.0, vx75 = 0.0, vy75 = 0.0;
        double y100 = 0.0, cb100 = 0.0, cr100 = 0.0, vx100 = 0.0, vy100 = 0.0;
        rgbToRec709YCbCr(0.75 * p[0], 0.75 * p[1], 0.75 * p[2], y75, cb75, cr75, vx75, vy75);
        rgbToRec709YCbCr(p[0], p[1], p[2], y100, cb100, cr100, vx100, vy100);
        outTargets[i].x_75 = static_cast<float>(vx75);
        outTargets[i].y_75 = static_cast<float>(vy75);
        outTargets[i].x_100 = static_cast<float>(vx100);
        outTargets[i].y_100 = static_cast<float>(vy100);
    }
    outSkinX0 = 0.5f;
    outSkinY0 = 0.5f;
    outSkinX1 = static_cast<float>(0.5 + 0.5 * std::cos(kSkinToneAngleRad));
    outSkinY1 = static_cast<float>(0.5 - 0.5 * std::sin(kSkinToneAngleRad));
}

void projectScopeRgb(
    double r,
    double g,
    double b,
    double normX,
    uint32_t sampleCount,
    const ScopeToneCurveSet* toneCurve,
    sony2fuji_scope_tone_curve_sample_mode sampleMode,
    sony2fuji_scope_probe_result_v1& outProbe
) noexcept {
    const double rc = std::clamp(r, 0.0, 1.0);
    const double gc = std::clamp(g, 0.0, 1.0);
    const double bc = std::clamp(b, 0.0, 1.0);
    const double nx = std::clamp(normX, 0.0, 1.0);

    double y = 0.0, cb = 0.0, cr = 0.0, vx = 0.0, vy = 0.0;
    rgbToRec709YCbCr(rc, gc, bc, y, cb, cr, vx, vy);

    outProbe.valid = 1;
    outProbe.sample_count = sampleCount;
    outProbe.rgb[0] = static_cast<float>(rc);
    outProbe.rgb[1] = static_cast<float>(gc);
    outProbe.rgb[2] = static_cast<float>(bc);
    outProbe.luma = static_cast<float>(y);
    outProbe.cb = static_cast<float>(cb);
    outProbe.cr = static_cast<float>(cr);
    outProbe.waveform_x = static_cast<float>(nx);
    outProbe.waveform_y = static_cast<float>(y);
    outProbe.parade_x = static_cast<float>(nx);
    outProbe.parade_y[0] = static_cast<float>(rc);
    outProbe.parade_y[1] = static_cast<float>(gc);
    outProbe.parade_y[2] = static_cast<float>(bc);
    outProbe.vectorscope_x = static_cast<float>(vx);
    outProbe.vectorscope_y = static_cast<float>(vy);

    const std::array<double, 4> vals = {y, rc, gc, bc};
    for (size_t ch = 0; ch < 4; ++ch) {
        if (!toneCurve || !toneCurve->active) {
            outProbe.tone_curve_x[ch] = static_cast<float>(vals[ch]);
            outProbe.tone_curve_y[ch] = static_cast<float>(vals[ch]);
        } else if (sampleMode == SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_INPUT) {
            outProbe.tone_curve_x[ch] = static_cast<float>(vals[ch]);
            outProbe.tone_curve_y[ch] = static_cast<float>(toneCurve->evaluateChannel(ch, vals[ch]));
        } else {
            outProbe.tone_curve_x[ch] = static_cast<float>(toneCurve->invertChannel(ch, vals[ch]));
            outProbe.tone_curve_y[ch] = static_cast<float>(vals[ch]);
        }
    }
}

RenderStatus computeScopesBuffer(
    const PixelBufferView& view,
    const ScopesRequest& request,
    const ScopesOutputViews& outputs,
    ScopesMetadata& outMeta
) {
    PixelFormatKind kind = PixelFormatKind::Rgb8;
    size_t bpp = 0;
    if (!view.data || view.width == 0 || view.height == 0 || view.strideBytes == 0 ||
        view.width > static_cast<uint32_t>(INT_MAX) ||
        view.height > static_cast<uint32_t>(INT_MAX) ||
        view.width > UINT32_MAX / 8u ||
        static_cast<uint64_t>(view.width) * view.height > UINT32_MAX) {
        return RenderStatus::InvalidArgument;
    }
    switch (view.format) {
        case PixelBufferFormat::RGB8:
        case PixelBufferFormat::RGBA8:
        case PixelBufferFormat::BGRA8:
        case PixelBufferFormat::RGBA16:
            break;
        default:
            return RenderStatus::Unsupported;
    }
    if (!validateScopesBuffer(view, kind, bpp)) {
        return RenderStatus::InvalidArgument;
    }

    constexpr uint32_t kAllFlags =
        SONY2FUJI_SCOPES_LUMA_WAVEFORM |
        SONY2FUJI_SCOPES_RGB_PARADE |
        SONY2FUJI_SCOPES_VECTORSCOPE |
        SONY2FUJI_SCOPES_WAVEFORM_STATS;
    if ((request.flags & ~kAllFlags) != 0) {
        return RenderStatus::InvalidArgument;
    }
    if (request.anchorCount > SONY2FUJI_SCOPES_MAX_PINNED_ANCHORS) {
        return RenderStatus::InvalidArgument;
    }
    if (request.toneCurveSampleMode != SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT &&
        request.toneCurveSampleMode != SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_INPUT) {
        return RenderStatus::InvalidArgument;
    }

    const bool wantWaveform = (request.flags & SONY2FUJI_SCOPES_LUMA_WAVEFORM) != 0;
    const bool wantStats = (request.flags & SONY2FUJI_SCOPES_WAVEFORM_STATS) != 0;
    const bool wantParade = (request.flags & SONY2FUJI_SCOPES_RGB_PARADE) != 0;
    const bool wantVectorscope = (request.flags & SONY2FUJI_SCOPES_VECTORSCOPE) != 0;

    if (wantWaveform) {
        if (request.waveformCols == 0 || request.waveformCols > kScopesMaxDimension ||
            request.waveformRows == 0 || request.waveformRows > kScopesMaxDimension ||
            !outputs.lumaWaveform ||
            outputs.lumaWaveformCapacity < request.waveformCols * request.waveformRows) {
            return RenderStatus::InvalidArgument;
        }
    }
    if (wantStats) {
        if (request.waveformCols == 0 || request.waveformCols > kScopesMaxDimension ||
            !outputs.waveformColStats ||
            outputs.waveformColStatsCapacity < request.waveformCols) {
            return RenderStatus::InvalidArgument;
        }
    }
    if (wantParade) {
        if (request.paradeCols == 0 || request.paradeCols > kScopesMaxDimension ||
            request.paradeRows == 0 || request.paradeRows > kScopesMaxDimension ||
            !outputs.paradeR || !outputs.paradeG || !outputs.paradeB ||
            outputs.paradeCapacity < request.paradeCols * request.paradeRows) {
            return RenderStatus::InvalidArgument;
        }
    }
    if (wantVectorscope) {
        if (request.vectorscopeSize == 0 || request.vectorscopeSize > kScopesMaxDimension ||
            !outputs.vectorscope ||
            outputs.vectorscopeCapacity < request.vectorscopeSize * request.vectorscopeSize) {
            return RenderStatus::InvalidArgument;
        }
    }

    // Validate and sample probes first so invalid probe coordinates fail cleanly without touching outputs.
    std::array<sony2fuji_scope_probe_result_v1, SONY2FUJI_SCOPES_MAX_PINNED_ANCHORS> anchorResults{};
    for (uint32_t i = 0; i < request.anchorCount; ++i) {
        const RenderStatus st = sampleProbe(
            view, kind, bpp, request.anchors[i], request.toneCurve, request.toneCurveSampleMode, anchorResults[i]);
        if (st != RenderStatus::Ok) {
            return st;
        }
    }
    sony2fuji_scope_probe_result_v1 liveResult{};
    {
        const RenderStatus st = sampleProbe(
            view, kind, bpp, request.liveProbe, request.toneCurve, request.toneCurveSampleMode, liveResult);
        if (st != RenderStatus::Ok) {
            return st;
        }
    }

    outMeta = {};
    fillVectorscopeGraticule(
        outMeta.vectorscopeTargets,
        outMeta.skinLineX0,
        outMeta.skinLineY0,
        outMeta.skinLineX1,
        outMeta.skinLineY1);
    outMeta.anchors = anchorResults;
    outMeta.liveProbe = liveResult;

    const uint64_t totalImagePixels = static_cast<uint64_t>(view.width) * static_cast<uint64_t>(view.height);
    uint32_t stride = request.sampleStride;
    if (stride == 0) {
        if (totalImagePixels <= kAutoExactPixelLimit) {
            stride = 1u;
        } else {
            const double ratio = static_cast<double>(totalImagePixels) / static_cast<double>(kAutoExactPixelLimit);
            stride = std::max<uint32_t>(1u, static_cast<uint32_t>(std::ceil(std::sqrt(ratio))));
        }
    }
    const uint32_t sampleCols = (view.width + stride - 1u) / stride;
    const uint32_t sampleRows = (view.height + stride - 1u) / stride;
    outMeta.sampledWidth = sampleCols;
    outMeta.sampledHeight = sampleRows;
    outMeta.effectiveStride = stride;

    const bool needAnyScope = wantWaveform || wantStats || wantParade || wantVectorscope;
    if (!needAnyScope) {
        outMeta.sampledPixels = 0;
        return RenderStatus::Ok;
    }

    const uint64_t totalSamples = static_cast<uint64_t>(sampleCols) * static_cast<uint64_t>(sampleRows);
    outMeta.sampledPixels = totalSamples;

    const uint32_t wfCols = request.waveformCols;
    const uint32_t wfRows = request.waveformRows;
    const uint32_t pdCols = request.paradeCols;
    const uint32_t pdRows = request.paradeRows;
    const uint32_t vecSize = request.vectorscopeSize;

    const size_t wfLen = wantWaveform ? static_cast<size_t>(wfCols) * wfRows : 0u;
    const size_t pdLen = wantParade ? static_cast<size_t>(pdCols) * pdRows : 0u;
    const size_t vecLen = wantVectorscope ? static_cast<size_t>(vecSize) * vecSize : 0u;

    const bool wfDirectCols = (wantWaveform || wantStats) && (sampleCols < wfCols);
    const bool pdDirectCols = wantParade && (sampleCols < pdCols);

    constexpr uint32_t kMaxPartitions = 32u;
    const uint32_t numPartitions = (totalSamples >= 65536ull && sampleRows >= 16u &&
        sampleCols <= static_cast<uint32_t>(std::numeric_limits<int>::max()))
        ? std::min(kMaxPartitions, sampleRows / 4u)
        : 1u;

    struct PartitionAccum {
        std::vector<uint32_t> wfCounts;
        std::vector<uint32_t> pdRCounts;
        std::vector<uint32_t> pdGCounts;
        std::vector<uint32_t> pdBCounts;
        std::vector<uint32_t> vecCounts;
        std::vector<std::vector<float>> colLumas;
    };

    std::vector<PartitionAccum> parts(numPartitions);
    for (uint32_t p = 0; p < numPartitions; ++p) {
        parts[p].wfCounts.assign(wfLen, 0u);
        parts[p].pdRCounts.assign(pdLen, 0u);
        parts[p].pdGCounts.assign(pdLen, 0u);
        parts[p].pdBCounts.assign(pdLen, 0u);
        parts[p].vecCounts.assign(vecLen, 0u);
        if (wantStats) {
            parts[p].colLumas.resize(wfCols);
        }
    }

    const uint8_t* base = static_cast<const uint8_t*>(view.data);

    auto runPartition = [&](uint32_t p) {
        auto& acc = parts[p];
        const uint32_t ryBegin = static_cast<uint32_t>((static_cast<uint64_t>(p) * sampleRows) / numPartitions);
        const uint32_t ryEnd = static_cast<uint32_t>((static_cast<uint64_t>(p + 1u) * sampleRows) / numPartitions);

        for (uint32_t ry = ryBegin; ry < ryEnd; ++ry) {
            const uint32_t y = ry * stride;
            const uint8_t* row = base + static_cast<size_t>(y) * view.strideBytes;

            for (uint32_t rx = 0; rx < sampleCols; ++rx) {
                const uint32_t x = rx * stride;
                double r = 0.0, g = 0.0, b = 0.0;
                decodeRgb(row + static_cast<size_t>(x) * bpp, kind, r, g, b);

                double luma = 0.0, cb = 0.0, cr = 0.0, vx = 0.0, vy = 0.0;
                rgbToRec709YCbCr(r, g, b, luma, cb, cr, vx, vy);

                if ((wantWaveform || wantStats) && !wfDirectCols) {
                    const uint32_t wfCol = static_cast<uint32_t>(
                        std::min<uint64_t>((static_cast<uint64_t>(x) * wfCols) / view.width, wfCols - 1u));
                    if (wantWaveform) {
                        const uint32_t wfRow = unitToBin(luma, wfRows);
                        acc.wfCounts[static_cast<size_t>(wfRow) * wfCols + wfCol] += 1u;
                    }
                    if (wantStats) {
                        acc.colLumas[wfCol].push_back(static_cast<float>(luma));
                    }
                }
                if (wantParade && !pdDirectCols) {
                    const uint32_t pdCol = static_cast<uint32_t>(
                        std::min<uint64_t>((static_cast<uint64_t>(x) * pdCols) / view.width, pdCols - 1u));
                    const uint32_t rRow = unitToBin(r, pdRows);
                    const uint32_t gRow = unitToBin(g, pdRows);
                    const uint32_t bRow = unitToBin(b, pdRows);
                    const size_t rIdx = static_cast<size_t>(rRow) * pdCols + pdCol;
                    const size_t gIdx = static_cast<size_t>(gRow) * pdCols + pdCol;
                    const size_t bIdx = static_cast<size_t>(bRow) * pdCols + pdCol;
                    acc.pdRCounts[rIdx] += 1u;
                    acc.pdGCounts[gIdx] += 1u;
                    acc.pdBCounts[bIdx] += 1u;
                }
                if (wantVectorscope) {
                    const uint32_t vxBin = unitToBin(vx, vecSize);
                    const uint32_t vyBin = unitToBin(vy, vecSize);
                    acc.vecCounts[static_cast<size_t>(vyBin) * vecSize + vxBin] += 1u;
                }
            }

            if (wfDirectCols) {
                for (uint32_t col = 0; col < wfCols; ++col) {
                    const uint32_t x = static_cast<uint32_t>(
                        std::min<uint64_t>((static_cast<uint64_t>(col) * view.width) / wfCols, view.width - 1u));
                    double r = 0.0, g = 0.0, b = 0.0;
                    decodeRgb(row + static_cast<size_t>(x) * bpp, kind, r, g, b);
                    const double luma = std::clamp(kLumaR * r + kLumaG * g + kLumaB * b, 0.0, 1.0);
                    if (wantWaveform) {
                        const uint32_t wfRow = unitToBin(luma, wfRows);
                        acc.wfCounts[static_cast<size_t>(wfRow) * wfCols + col] += 1u;
                    }
                    if (wantStats) {
                        acc.colLumas[col].push_back(static_cast<float>(luma));
                    }
                }
            }
            if (pdDirectCols) {
                for (uint32_t col = 0; col < pdCols; ++col) {
                    const uint32_t x = static_cast<uint32_t>(
                        std::min<uint64_t>((static_cast<uint64_t>(col) * view.width) / pdCols, view.width - 1u));
                    double r = 0.0, g = 0.0, b = 0.0;
                    decodeRgb(row + static_cast<size_t>(x) * bpp, kind, r, g, b);
                    const uint32_t rRow = unitToBin(r, pdRows);
                    const uint32_t gRow = unitToBin(g, pdRows);
                    const uint32_t bRow = unitToBin(b, pdRows);
                    acc.pdRCounts[static_cast<size_t>(rRow) * pdCols + col] += 1u;
                    acc.pdGCounts[static_cast<size_t>(gRow) * pdCols + col] += 1u;
                    acc.pdBCounts[static_cast<size_t>(bRow) * pdCols + col] += 1u;
                }
            }
        }
    };

    if (numPartitions > 1u) {
        const uint32_t rowsPerPart = (sampleRows + numPartitions - 1u) / numPartitions;
        const uint64_t colsPerPart64 = static_cast<uint64_t>(sampleCols) * rowsPerPart;
        const int colsPerPart = static_cast<int>(std::min<uint64_t>(
            colsPerPart64, static_cast<uint64_t>(std::numeric_limits<int>::max())));
        parallelRowRanges(static_cast<int>(numPartitions), colsPerPart, [&](int firstPart, int lastPart) {
            for (int p = firstPart; p < lastPart; ++p) {
                runPartition(static_cast<uint32_t>(p));
            }
        });
    } else {
        runPartition(0u);
    }

    if (wantWaveform) {
        std::vector<uint32_t> merged(wfLen, 0u);
        uint32_t maxCount = 0u;
        for (const auto& acc : parts) {
            for (size_t i = 0; i < wfLen; ++i) {
                merged[i] += acc.wfCounts[i];
            }
        }
        for (uint32_t c : merged) {
            if (c > maxCount) maxCount = c;
        }
        const float invMax = maxCount > 0u ? (1.0f / static_cast<float>(maxCount)) : 0.0f;
        for (size_t i = 0; i < wfLen; ++i) {
            outputs.lumaWaveform[i] = static_cast<float>(merged[i]) * invMax;
        }
    }

    if (wantParade) {
        std::vector<uint32_t> mergedR(pdLen, 0u);
        std::vector<uint32_t> mergedG(pdLen, 0u);
        std::vector<uint32_t> mergedB(pdLen, 0u);
        for (const auto& acc : parts) {
            for (size_t i = 0; i < pdLen; ++i) {
                mergedR[i] += acc.pdRCounts[i];
                mergedG[i] += acc.pdGCounts[i];
                mergedB[i] += acc.pdBCounts[i];
            }
        }
        uint32_t maxCount = 0u;
        for (size_t i = 0; i < pdLen; ++i) {
            maxCount = std::max({maxCount, mergedR[i], mergedG[i], mergedB[i]});
        }
        const float invMax = maxCount > 0u ? (1.0f / static_cast<float>(maxCount)) : 0.0f;
        for (size_t i = 0; i < pdLen; ++i) {
            outputs.paradeR[i] = static_cast<float>(mergedR[i]) * invMax;
            outputs.paradeG[i] = static_cast<float>(mergedG[i]) * invMax;
            outputs.paradeB[i] = static_cast<float>(mergedB[i]) * invMax;
        }
    }

    if (wantVectorscope) {
        std::vector<uint32_t> mergedVec(vecLen, 0u);
        uint32_t maxCount = 0u;
        for (const auto& acc : parts) {
            for (size_t i = 0; i < vecLen; ++i) {
                mergedVec[i] += acc.vecCounts[i];
            }
        }
        for (uint32_t c : mergedVec) {
            if (c > maxCount) maxCount = c;
        }
        const float invMax = maxCount > 0u ? (1.0f / static_cast<float>(maxCount)) : 0.0f;
        for (size_t i = 0; i < vecLen; ++i) {
            outputs.vectorscope[i] = static_cast<float>(mergedVec[i]) * invMax;
        }
    }

    if (wantStats) {
        auto computeCol = [&](uint32_t col) {
            std::vector<float> colVals;
            size_t totalColCount = 0u;
            for (const auto& acc : parts) {
                totalColCount += acc.colLumas[col].size();
            }
            colVals.reserve(totalColCount);
            double sum = 0.0;
            float minV = 1.0f;
            float maxV = 0.0f;
            for (const auto& acc : parts) {
                for (float v : acc.colLumas[col]) {
                    colVals.push_back(v);
                    sum += static_cast<double>(v);
                    if (v < minV) minV = v;
                    if (v > maxV) maxV = v;
                }
            }
            auto& dst = outputs.waveformColStats[col];
            if (colVals.empty()) {
                dst = {};
                return;
            }
            dst.min_luma = minV;
            dst.max_luma = maxV;
            dst.mean_luma = static_cast<float>(sum / static_cast<double>(colVals.size()));
            dst.p10_luma = static_cast<float>(quantileFromSortedOrNth(colVals, 0.10));
            dst.p50_luma = static_cast<float>(quantileFromSortedOrNth(colVals, 0.50));
            dst.p90_luma = static_cast<float>(quantileFromSortedOrNth(colVals, 0.90));
        };

        if (wfCols >= 32u && totalSamples >= 65536ull) {
            parallelRowRanges(static_cast<int>(wfCols), 1024, [&](int firstCol, int lastCol) {
                for (int col = firstCol; col < lastCol; ++col) {
                    computeCol(static_cast<uint32_t>(col));
                }
            });
        } else {
            for (uint32_t col = 0; col < wfCols; ++col) {
                computeCol(col);
            }
        }
    }

    return RenderStatus::Ok;
}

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
) noexcept {
    if (pixelFormat != SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8 &&
        pixelFormat != SONY2FUJI_SCOPE_TRACE_PIXEL_PBGRA8) {
        return RenderStatus::InvalidArgument;
    }
    if (width == 0 || width > kScopesMaxDimension ||
        height == 0 || height > kScopesMaxDimension ||
        !plane0 || !outPixels) {
        return RenderStatus::InvalidArgument;
    }

    switch (kind) {
        case SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM: {
            if (plane1 != nullptr || plane2 != nullptr) {
                return RenderStatus::InvalidArgument;
            }
            const size_t cols = static_cast<size_t>(width);
            const size_t rows = static_cast<size_t>(height);
            const size_t requiredBytes = cols * rows * 4u;
            if (outSizeBytes < requiredBytes) {
                return RenderStatus::InvalidArgument;
            }
            std::memset(outPixels, 0, requiredBytes);
            for (size_t outRow = 0; outRow < rows; ++outRow) {
                // Core density row 0 = 0.0 (bottom), row rows-1 = 1.0 (top). Output row 0 is top.
                const size_t srcRow = rows - 1u - outRow;
                const size_t srcBase = srcRow * cols;
                const size_t dstBase = outRow * cols * 4u;
                for (size_t col = 0; col < cols; ++col) {
                    const float v = plane0[srcBase + col];
                    if (!std::isfinite(v) || v <= 0.0f) {
                        continue;
                    }
                    const double lifted = std::pow(
                        std::clamp(static_cast<double>(v), 0.0, 1.0),
                        kWaveformTraceGamma);
                    writeTracePixel(
                        outPixels + dstBase + col * 4u,
                        pixelFormat,
                        clampTraceByte(40.0 + 185.0 * lifted),
                        clampTraceByte(155.0 + 100.0 * lifted),
                        clampTraceByte(70.0 + 145.0 * lifted),
                        clampTraceByte(90.0 + 165.0 * lifted));
                }
            }
            return RenderStatus::Ok;
        }

        case SONY2FUJI_SCOPE_TRACE_RGB_PARADE: {
            if (!plane1 || !plane2) {
                return RenderStatus::InvalidArgument;
            }
            const size_t cols = static_cast<size_t>(width);
            const size_t rows = static_cast<size_t>(height);
            const size_t totalCols = cols * 3u;
            const size_t requiredBytes = totalCols * rows * 4u;
            if (outSizeBytes < requiredBytes) {
                return RenderStatus::InvalidArgument;
            }
            std::memset(outPixels, 0, requiredBytes);
            for (size_t outRow = 0; outRow < rows; ++outRow) {
                const size_t srcRow = rows - 1u - outRow;
                const size_t srcBase = srcRow * cols;
                const size_t dstRowBase = outRow * totalCols * 4u;
                for (size_t col = 0; col < cols; ++col) {
                    const float vr = plane0[srcBase + col];
                    if (std::isfinite(vr) && vr > 0.0f) {
                        const double lifted = std::pow(
                            std::clamp(static_cast<double>(vr), 0.0, 1.0),
                            kWaveformTraceGamma);
                        writeTracePixel(
                            outPixels + dstRowBase + col * 4u,
                            pixelFormat,
                            clampTraceByte(185.0 + 70.0 * lifted),
                            clampTraceByte(58.0 + 140.0 * lifted),
                            clampTraceByte(55.0 + 135.0 * lifted),
                            clampTraceByte(95.0 + 160.0 * lifted));
                    }

                    const float vg = plane1[srcBase + col];
                    if (std::isfinite(vg) && vg > 0.0f) {
                        const double lifted = std::pow(
                            std::clamp(static_cast<double>(vg), 0.0, 1.0),
                            kWaveformTraceGamma);
                        writeTracePixel(
                            outPixels + dstRowBase + (cols + col) * 4u,
                            pixelFormat,
                            clampTraceByte(55.0 + 145.0 * lifted),
                            clampTraceByte(175.0 + 80.0 * lifted),
                            clampTraceByte(78.0 + 130.0 * lifted),
                            clampTraceByte(95.0 + 160.0 * lifted));
                    }

                    const float vb = plane2[srcBase + col];
                    if (std::isfinite(vb) && vb > 0.0f) {
                        const double lifted = std::pow(
                            std::clamp(static_cast<double>(vb), 0.0, 1.0),
                            kWaveformTraceGamma);
                        writeTracePixel(
                            outPixels + dstRowBase + (cols * 2u + col) * 4u,
                            pixelFormat,
                            clampTraceByte(60.0 + 135.0 * lifted),
                            clampTraceByte(125.0 + 105.0 * lifted),
                            clampTraceByte(205.0 + 50.0 * lifted),
                            clampTraceByte(95.0 + 160.0 * lifted));
                    }
                }
            }
            return RenderStatus::Ok;
        }

        case SONY2FUJI_SCOPE_TRACE_VECTORSCOPE: {
            if (width != height || plane1 != nullptr || plane2 != nullptr) {
                return RenderStatus::InvalidArgument;
            }
            const size_t size = static_cast<size_t>(width);
            const size_t requiredBytes = size * size * 4u;
            if (outSizeBytes < requiredBytes) {
                return RenderStatus::InvalidArgument;
            }
            std::memset(outPixels, 0, requiredBytes);
            const double invScale = 1.0 / kVectorscopeScale;
            const double invSize = 1.0 / static_cast<double>(size);
            for (size_t y = 0; y < size; ++y) {
                const double ny = (static_cast<double>(y) + 0.5) * invSize;
                const double cr = (0.5 - ny) * invScale;
                const size_t rowBase = y * size;
                for (size_t x = 0; x < size; ++x) {
                    const float v = plane0[rowBase + x];
                    if (!std::isfinite(v) || v <= 0.0f) {
                        continue;
                    }
                    const double nx = (static_cast<double>(x) + 0.5) * invSize;
                    const double cb = (nx - 0.5) * invScale;
                    const double lifted = std::pow(
                        std::clamp(static_cast<double>(v), 0.0, 1.0),
                        kVectorscopeTraceGamma);

                    // Rec.709 YCbCr -> RGB chromatic tint centered around Y=0.72.
                    const double rChroma = std::clamp(kVectorscopeTraceYBase + kCrDiv * cr, 0.0, 1.0);
                    const double gChroma = std::clamp(
                        kVectorscopeTraceYBase - kYCbCrToGCb * cb - kYCbCrToGCr * cr,
                        0.0,
                        1.0);
                    const double bChroma = std::clamp(kVectorscopeTraceYBase + kCbDiv * cb, 0.0, 1.0);
                    const double whiteMix = 0.15 + 0.55 * lifted;
                    const double whiteBlend = whiteMix * 0.35;
                    const double r = rChroma * (1.0 - whiteBlend) + whiteBlend;
                    const double g = gChroma * (1.0 - whiteBlend) + whiteBlend;
                    const double b = bChroma * (1.0 - whiteBlend) + whiteBlend;

                    writeTracePixel(
                        outPixels + (rowBase + x) * 4u,
                        pixelFormat,
                        clampTraceByte(r * 255.0),
                        clampTraceByte(g * 255.0),
                        clampTraceByte(b * 255.0),
                        clampTraceByte(115.0 + 140.0 * lifted));
                }
            }
            return RenderStatus::Ok;
        }
    }

    return RenderStatus::InvalidArgument;
}

} // namespace sony2fuji
