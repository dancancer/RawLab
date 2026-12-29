#pragma STDC FP_CONTRACT OFF
#include "domain/effects/photo_local_masks.h"
#include "domain/effects/photo_clarity_v5.h"
#include "domain/effects/photo_dehaze_v5.h"
#include "domain/effects/photo_texture_v5.h"
#include "domain/effects/photo_local_masks_brush_cache.h"

#include "base/cpu_executor.h"
#include "domain/color/photo_point_color.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/tone/photo_display_v5_exposure.h"
#include "domain/tone/photo_tone_curve_math.h"
#include "domain/tone/photo_tone_math.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sony2fuji {
namespace {

constexpr float kPi = 3.14159265358979323846f;

inline bool inRange(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

inline void fnvCombineU32(uint64_t& h, uint32_t v) noexcept {
    h ^= static_cast<uint64_t>(v);
    h *= 1099511628211ULL;
}

inline void fnvCombineF32(uint64_t& h, float f) noexcept {
    uint32_t bits = 0;
    const float canonical = (f == 0.0f) ? 0.0f : f;
    std::memcpy(&bits, &canonical, sizeof(bits));
    fnvCombineU32(h, bits);
}

inline void fnvCombineBytes(uint64_t& h, const std::string& s) noexcept {
    fnvCombineU32(h, static_cast<uint32_t>(s.size()));
    for (unsigned char c : s) {
        fnvCombineU32(h, c);
    }
}

inline float safeSmoothstep(float e0, float e1, float x) noexcept {
    if (e1 <= e0) return (x >= e1) ? 1.0f : 0.0f;
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float extLinearToSrgbScalar(float x) noexcept {
    return (x <= 0.0031308f)
        ? (12.92f * x)
        : (1.055f * std::pow(std::max(x, 0.0031308f), 1.0f / 2.4f) - 0.055f);
}

inline float extSrgbToLinearScalar(float v) noexcept {
    return (v <= 0.04045f)
        ? (v / 12.92f)
        : std::pow(std::max((v + 0.055f) / 1.055f, 0.0f), 2.4f);
}

inline RGB extLinearToSrgb(const RGB& c) noexcept {
    return RGB(extLinearToSrgbScalar(c.r), extLinearToSrgbScalar(c.g), extLinearToSrgbScalar(c.b));
}

inline RGB extSrgbToLinear(const RGB& c) noexcept {
    return RGB(extSrgbToLinearScalar(c.r), extSrgbToLinearScalar(c.g), extSrgbToLinearScalar(c.b));
}

inline RGB clamp01Rgb(const RGB& c) noexcept {
    return RGB(std::clamp(c.r, 0.0f, 1.0f), std::clamp(c.g, 0.0f, 1.0f), std::clamp(c.b, 0.0f, 1.0f));
}

inline RGB rgbAdd(const RGB& a, const RGB& b) noexcept {
    return RGB(a.r + b.r, a.g + b.g, a.b + b.b);
}

inline RGB rgbSub(const RGB& a, const RGB& b) noexcept {
    return RGB(a.r - b.r, a.g - b.g, a.b - b.b);
}

inline RGB rgbScale(const RGB& a, float s) noexcept {
    return RGB(a.r * s, a.g * s, a.b * s);
}

inline RGB rgbLerp(const RGB& a, const RGB& b, float t) noexcept {
    const float it = 1.0f - t;
    return RGB(a.r * it + b.r * t, a.g * it + b.g * t, a.b * it + b.b * t);
}

template <typename Fn>
inline void forEachRowRange(int y0, int y1, Fn&& fn) {
    if (y1 <= y0) return;
    const size_t rows = static_cast<size_t>(y1 - y0);
    CpuExecutor::parallelForRanges(rows, 16u, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            fn(y0 + static_cast<int>(i));
        }
    });
}

inline float rec709Luma(const RGB& c) noexcept {
    return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
}

inline float wrapHue360(float h) noexcept {
    float w = std::fmod(h, 360.0f);
    if (w < 0.0f) w += 360.0f;
    if (w >= 360.0f) w -= 360.0f;
    return w;
}

inline void rgbToHsl(const RGB& c, float& outH, float& outS, float& outL) noexcept {
    const float r = std::clamp(c.r, 0.0f, 1.0f);
    const float g = std::clamp(c.g, 0.0f, 1.0f);
    const float b = std::clamp(c.b, 0.0f, 1.0f);
    const float mx = std::max({r, g, b});
    const float mn = std::min({r, g, b});
    const float d = mx - mn;
    const float l = 0.5f * (mx + mn);
    const float s = (d <= 1.0e-6f) ? 0.0f : (d / std::max(1.0f - std::abs(2.0f * l - 1.0f), 1.0e-6f));
    float h = 0.0f;
    if (d > 1.0e-6f) {
        float seg = 0.0f;
        if (mx == r) {
            seg = (g - b) / d + (g < b ? 6.0f : 0.0f);
        } else if (mx == g) {
            seg = (b - r) / d + 2.0f;
        } else {
            seg = (r - g) / d + 4.0f;
        }
        h = wrapHue360(seg * 60.0f);
    }
    outH = h;
    outS = std::clamp(s, 0.0f, 1.0f);
    outL = std::clamp(l, 0.0f, 1.0f);
}

inline RGB hslToRgb(float hue, float sat, float lum) noexcept {
    const float h = wrapHue360(hue);
    const float s = std::clamp(sat, 0.0f, 1.0f);
    const float l = std::clamp(lum, 0.0f, 1.0f);
    const float C = (1.0f - std::abs(2.0f * l - 1.0f)) * s;
    const float hp = h / 60.0f;
    const float X = C * (1.0f - std::abs(std::fmod(hp, 2.0f) - 1.0f));
    const float m = l - 0.5f * C;
    float r1 = 0.0f, g1 = 0.0f, b1 = 0.0f;
    if (hp < 1.0f) { r1 = C; g1 = X; b1 = 0.0f; }
    else if (hp < 2.0f) { r1 = X; g1 = C; b1 = 0.0f; }
    else if (hp < 3.0f) { r1 = 0.0f; g1 = C; b1 = X; }
    else if (hp < 4.0f) { r1 = 0.0f; g1 = X; b1 = C; }
    else if (hp < 5.0f) { r1 = X; g1 = 0.0f; b1 = C; }
    else { r1 = C; g1 = 0.0f; b1 = X; }
    return clamp01Rgb(RGB(r1 + m, g1 + m, b1 + m));
}

inline RGB applyBlackWhite(const RGB& p, float blackPoint, float whitePoint) noexcept {
    if (blackPoint == 0.0f && whitePoint == 0.0f) return p;
    const float y = rec709Luma(p);
    const float bT = std::clamp(y / 0.35f, 0.0f, 1.0f);
    const float bSmooth = bT * bT * (3.0f - 2.0f * bT);
    const float wT = std::clamp((y - 0.65f) / 0.35f, 0.0f, 1.0f);
    const float wSmooth = wT * wT * (3.0f - 2.0f * wT);
    const float offset = 0.20f * (blackPoint * (1.0f - bSmooth) + whitePoint * wSmooth);
    return clamp01Rgb(RGB(p.r + offset, p.g + offset, p.b + offset));
}

inline float evalCurveGpuSegmentScalar(const ToneCurveGpuParameters& tc, float v) noexcept {
    const float x = std::clamp(v, 0.0f, 1.0f);
    if (tc.count == 0u) return x;
    if (x <= tc.ranges[0][0]) return tc.ranges[0][2];
    if (x >= tc.ranges[tc.count - 1u][1]) return tc.ranges[tc.count - 1u][3];
    for (uint32_t i = 0u; i < tc.count; ++i) {
        const float x0 = tc.ranges[i][0];
        const float x1 = tc.ranges[i][1];
        if (x <= x1 || i + 1u == tc.count) {
            const float y0 = tc.ranges[i][2];
            const float y1 = tc.ranges[i][3];
            const float m0 = tc.tangents[i][0];
            const float m1 = tc.tangents[i][1];
            const float t = std::clamp((x - x0) / std::max(x1 - x0, 1.0e-7f), 0.0f, 1.0f);
            const float u = 1.0f - t;
            const float y = (1.0f + 2.0f * t) * u * u * y0 + t * u * u * m0
                + t * t * (3.0f - 2.0f * t) * y1 - t * t * u * m1;
            return std::clamp(y, y0, y1);
        }
    }
    return x;
}

inline RGB bilinearSampleSrgb01(const ImageData& image, float uNorm, float vNorm) noexcept {
    if (image.width <= 0 || image.height <= 0 || image.pixels.empty()) {
        return RGB(0.0f, 0.0f, 0.0f);
    }
    const float fx = std::clamp(uNorm, 0.0f, 1.0f) * static_cast<float>(image.width) - 0.5f;
    const float fy = std::clamp(vNorm, 0.0f, 1.0f) * static_cast<float>(image.height) - 0.5f;
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
    const float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
    auto load = [&](int px, int py) noexcept -> RGB {
        const int cx = std::clamp(px, 0, image.width - 1);
        const int cy = std::clamp(py, 0, image.height - 1);
        return image.pixels[static_cast<size_t>(cy) * static_cast<size_t>(image.width) + static_cast<size_t>(cx)];
    };
    const RGB c00 = load(x0, y0);
    const RGB c10 = load(x0 + 1, y0);
    const RGB c01 = load(x0, y0 + 1);
    const RGB c11 = load(x0 + 1, y0 + 1);
    const RGB c0 = rgbLerp(c00, c10, tx);
    const RGB c1 = rgbLerp(c01, c11, tx);
    const RGB lin = rgbLerp(c0, c1, ty);
    return clamp01Rgb(extLinearToSrgb(lin));
}

inline void resolveSubRectParams(
    int width,
    int height,
    const SubRectMap& roiMap,
    float& outOffsetX,
    float& outOffsetY,
    float& outScaleX,
    float& outScaleY,
    float& outFullWorkW,
    float& outFullWorkH
) noexcept {
    if (roiMap.active()) {
        const float srcW = static_cast<float>(roiMap.fullWidth);
        const float srcH = static_cast<float>(roiMap.fullHeight);
        outOffsetX = static_cast<float>(roiMap.sourceX0) / srcW;
        outOffsetY = static_cast<float>(roiMap.sourceY0) / srcH;
        outScaleX = static_cast<float>(roiMap.sourceSpanX) / srcW;
        outScaleY = static_cast<float>(roiMap.sourceSpanY) / srcH;
        outFullWorkW = static_cast<float>(width) / std::max(outScaleX, 1.0e-6f);
        outFullWorkH = static_cast<float>(height) / std::max(outScaleY, 1.0e-6f);
    } else {
        outOffsetX = 0.0f;
        outOffsetY = 0.0f;
        outScaleX = 1.0f;
        outScaleY = 1.0f;
        outFullWorkW = static_cast<float>(std::max(width, 1));
        outFullWorkH = static_cast<float>(std::max(height, 1));
    }
}

inline bool componentTightBounds(
    const MaskComponent& comp,
    float fullWorkW,
    float fullWorkH,
    float outBbox[4]
) noexcept {
    if (!comp.enabled || comp.opacity <= 0.0f || comp.inverted) return false;
    if (comp.kind == MaskComponentKind::RadialGradient) {
        const float rad = comp.radial.rotationDeg * (kPi / 180.0f);
        const float cosA = std::cos(rad);
        const float sinA = std::sin(rad);
        const float rx = std::max(comp.radial.radiusX, 1.0e-4f);
        const float ry = std::max(comp.radial.radiusY, 1.0e-4f);
        const float hx = std::sqrt(rx * rx * cosA * cosA + ry * ry * sinA * sinA) + 1.0e-4f;
        const float hy = std::sqrt(rx * rx * sinA * sinA + ry * ry * cosA * cosA) + 1.0e-4f;
        outBbox[0] = comp.radial.center.x - hx;
        outBbox[1] = comp.radial.center.y - hy;
        outBbox[2] = comp.radial.center.x + hx;
        outBbox[3] = comp.radial.center.y + hy;
        return true;
    }
    if (comp.kind == MaskComponentKind::Raster) {
        std::copy_n(comp.raster.image->bounds, 4, outBbox);
        return true;
    }
    if (comp.kind == MaskComponentKind::Brush) {
        const float refDim = std::max(fullWorkW, fullWorkH);
        const float scaleX = fullWorkW / std::max(refDim, 1.0f);
        const float scaleY = fullWorkH / std::max(refDim, 1.0f);
        bool any = false;
        float minX = 1.0f, minY = 1.0f, maxX = 0.0f, maxY = 0.0f;
        for (const auto& st : comp.brush.strokes) {
            if (st.erase || st.points.empty()) continue;
            const float rx = st.radius / std::max(scaleX, 1.0e-6f) + 1.0e-4f;
            const float ry = st.radius / std::max(scaleY, 1.0e-6f) + 1.0e-4f;
            for (const auto& pt : st.points) {
                if (!any) {
                    minX = pt.x - rx; maxX = pt.x + rx;
                    minY = pt.y - ry; maxY = pt.y + ry;
                    any = true;
                } else {
                    minX = std::min(minX, pt.x - rx);
                    maxX = std::max(maxX, pt.x + rx);
                    minY = std::min(minY, pt.y - ry);
                    maxY = std::max(maxY, pt.y + ry);
                }
            }
        }
        if (!any) {
            outBbox[0] = 1.0f; outBbox[1] = 1.0f; outBbox[2] = 0.0f; outBbox[3] = 0.0f;
        } else {
            outBbox[0] = minX; outBbox[1] = minY; outBbox[2] = maxX; outBbox[3] = maxY;
        }
        return true;
    }
    return false;
}

inline bool computeLayerTightBbox(
    const LocalMaskLayer& layer,
    float fullWorkW,
    float fullWorkH,
    float outBbox[4]
) noexcept {
    if (layer.inverted) return false;
    bool hasComp = false;
    bool anyValid = false;
    float minX = 1.0f, minY = 1.0f, maxX = 0.0f, maxY = 0.0f;
    for (const auto& comp : layer.components) {
        if (!comp.enabled || comp.opacity <= 0.0f) continue;
        hasComp = true;
        float cb[4]{};
        if (!componentTightBounds(comp, fullWorkW, fullWorkH, cb)) {
            return false;
        }
        if (cb[2] >= cb[0] && cb[3] >= cb[1]) {
            if (!anyValid) {
                minX = cb[0]; minY = cb[1]; maxX = cb[2]; maxY = cb[3];
                anyValid = true;
            } else {
                minX = std::min(minX, cb[0]);
                minY = std::min(minY, cb[1]);
                maxX = std::max(maxX, cb[2]);
                maxY = std::max(maxY, cb[3]);
            }
        }
    }
    if (!hasComp || !anyValid) {
        outBbox[0] = 1.0f; outBbox[1] = 1.0f; outBbox[2] = 0.0f; outBbox[3] = 0.0f;
        return true;
    }
    outBbox[0] = minX; outBbox[1] = minY; outBbox[2] = maxX; outBbox[3] = maxY;
    return true;
}

float evalComponentWeightCpu(
    const MaskComponent& comp, int ix, int iy, float u, float v, float scaleX, float scaleY,
    const RGB& srgb01, float luma, float hue, float sat, float bright,
    const ImageData* fallbackAnchorImage, const SubRectMap* fallbackRoi,
    const PreparedBrushAnchorSlice& anchors, const ResolvedCpuBrushComponent* resolvedBrush
) noexcept {
    switch (comp.kind) {
    case MaskComponentKind::LinearGradient: {
        const float dx = comp.linear.end.x - comp.linear.start.x;
        const float dy = comp.linear.end.y - comp.linear.start.y;
        const float len2 = dx * dx + dy * dy;
        if (len2 <= 1.0e-10f) return 0.0f;
        const float t = ((u - comp.linear.start.x) * dx + (v - comp.linear.start.y) * dy) / len2;
        const float halfSpan = 0.5f * std::max(std::clamp(comp.linear.feather * 0.01f, 0.0f, 1.0f), 1.0e-4f);
        return 1.0f - safeSmoothstep(0.5f - halfSpan, 0.5f + halfSpan, t);
    }
    case MaskComponentKind::RadialGradient: {
        const float rad = comp.radial.rotationDeg * (kPi / 180.0f);
        const float cosA = std::cos(rad);
        const float sinA = std::sin(rad);
        const float dx = u - comp.radial.center.x;
        const float dy = v - comp.radial.center.y;
        const float rx = dx * cosA + dy * sinA;
        const float ry = -dx * sinA + dy * cosA;
        const float ux = rx / std::max(comp.radial.radiusX, 1.0e-4f);
        const float uy = ry / std::max(comp.radial.radiusY, 1.0e-4f);
        const float d = std::sqrt(ux * ux + uy * uy);
        if (d >= 1.0f) return 0.0f;
        const float featherNorm = std::clamp(comp.radial.feather * 0.01f, 0.0f, 1.0f);
        const float inner = 1.0f - featherNorm;
        if (d <= inner) return 1.0f;
        const float t = std::clamp((d - inner) / std::max(1.0f - inner, 1.0e-4f), 0.0f, 1.0f);
        const float midNorm = std::clamp(comp.radial.midpoint * 0.01f, 0.05f, 0.95f);
        const float midExp = std::log(0.5f) / std::log(midNorm);
        const float tMid = (t > 0.0f) ? std::pow(t, midExp) : 0.0f;
        return 0.5f * (1.0f + std::cos(kPi * tMid));
    }
    case MaskComponentKind::Brush: {
        if (resolvedBrush == nullptr) return 0.0f;
        const auto& rb = *resolvedBrush;
        float brushAlpha = rb.prefix ? rb.prefix->sampleExact(ix, iy) : 0.0f;
        if (!rb.hasSuffixAt(ix, iy)) return std::clamp(brushAlpha, 0.0f, 1.0f);
        const float px = u * scaleX, py = v * scaleY;
        auto loadAnchor = [&](size_t idx, const MaskPoint& pt) noexcept -> std::pair<RGB, float> {
            if (anchors.data != nullptr && idx < anchors.count) {
                const size_t base = idx * 4u;
                return {RGB(anchors.data[base], anchors.data[base + 1u], anchors.data[base + 2u]), anchors.data[base + 3u]};
            }
            if (fallbackAnchorImage != nullptr) {
                float su = pt.x, sv = pt.y;
                if (fallbackRoi && fallbackRoi->active()) {
                    const float sw = static_cast<float>(fallbackRoi->fullWidth), sh = static_cast<float>(fallbackRoi->fullHeight);
                    su = (pt.x - static_cast<float>(fallbackRoi->sourceX0) / sw) / std::max(static_cast<float>(fallbackRoi->sourceSpanX) / sw, 1.0e-6f);
                    sv = (pt.y - static_cast<float>(fallbackRoi->sourceY0) / sh) / std::max(static_cast<float>(fallbackRoi->sourceSpanY) / sh, 1.0e-6f);
                }
                const RGB c = bilinearSampleSrgb01(*fallbackAnchorImage, su, sv);
                return {c, rec709Luma(c)};
            }
            return {srgb01, luma};
        };
        auto falloff = [](float dNorm, float inner) noexcept -> float {
            if (dNorm >= 1.0f) return 0.0f;
            if (dNorm <= inner) return 1.0f;
            const float tF = std::clamp((dNorm - inner) / std::max(1.0f - inner, 1.0e-4f), 0.0f, 1.0f);
            return 0.5f * (1.0f + std::cos(kPi * tF));
        };
        for (const auto& ps : rb.suffix) {
            if (u < ps.minU || u > ps.maxU || v < ps.minV || v > ps.maxV || ps.source == nullptr) continue;
            const auto& stroke = *ps.source;
            const size_t ptCount = stroke.points.size();
            float strokeMax = 0.0f;
            if (ptCount == 1u) {
                const float ax = stroke.points[0].x * scaleX, ay = stroke.points[0].y * scaleY;
                const float dNorm = std::sqrt((px - ax) * (px - ax) + (py - ay) * (py - ay)) / ps.radius;
                if (dNorm < 1.0f) {
                    const float wSpat = falloff(dNorm, ps.inner);
                    float wEdge = 1.0f;
                    if (ps.autoMask) {
                        const auto [anc, ancL] = loadAnchor(ps.pointStartOffset, stroke.points[0]);
                        const float dr = srgb01.r - anc.r, dg = srgb01.g - anc.g, db = srgb01.b - anc.b, dL = luma - ancL;
                        wEdge = std::exp(-(0.5f * (dr * dr + dg * dg + db * db) + 0.5f * dL * dL) / (2.0f * 0.14f * 0.14f));
                    }
                    strokeMax = wSpat * wEdge;
                }
            } else if (!ps.autoMask) {
                const float cutoffD2 = ps.radius * ps.radius * 1.0001f;
                float minD2 = std::numeric_limits<float>::infinity();
                for (const auto& seg : ps.segments) {
                    if (px < seg.minPx || px > seg.maxPx || py < seg.minPy || py > seg.maxPy) continue;
                    const float d2 = evalBrushSegmentDist2Exact(px, py, seg);
                    if (d2 < minD2) minD2 = d2;
                }
                if (minD2 < cutoffD2) {
                    const float dNorm = std::sqrt(minD2) / ps.radius;
                    if (dNorm < 1.0f) strokeMax = falloff(dNorm, ps.inner);
                }
            } else {
                for (size_t pi = 0; pi < ps.segments.size(); ++pi) {
                    const auto& seg = ps.segments[pi];
                    if (px < seg.minPx || px > seg.maxPx || py < seg.minPy || py > seg.maxPy) continue;
                    const float tSeg = (seg.ab2 <= 1.0e-12f) ? 0.0f : std::clamp(((px - seg.ax) * seg.abx + (py - seg.ay) * seg.aby) / seg.ab2, 0.0f, 1.0f);
                    const float qx = seg.ax + tSeg * seg.abx, qy = seg.ay + tSeg * seg.aby;
                    const float dNorm = std::sqrt((px - qx) * (px - qx) + (py - qy) * (py - qy)) / ps.radius;
                    if (dNorm < 1.0f) {
                        const float wSpat = falloff(dNorm, ps.inner);
                        const auto [a0, l0] = loadAnchor(ps.pointStartOffset + pi, stroke.points[pi]);
                        const auto [a1, l1] = loadAnchor(ps.pointStartOffset + pi + 1u, stroke.points[pi + 1u]);
                        const RGB anc = rgbLerp(a0, a1, tSeg);
                        const float ancL = l0 * (1.0f - tSeg) + l1 * tSeg;
                        const float dr = srgb01.r - anc.r, dg = srgb01.g - anc.g, db = srgb01.b - anc.b, dL = luma - ancL;
                        const float wEdge = std::exp(-(0.5f * (dr * dr + dg * dg + db * db) + 0.5f * dL * dL) / (2.0f * 0.14f * 0.14f));
                        strokeMax = std::max(strokeMax, wSpat * wEdge);
                    }
                }
            }
            const float strokeVal = std::min(ps.densityNorm, std::clamp(strokeMax * ps.flowNorm * ps.densityNorm, 0.0f, 1.0f));
            brushAlpha = !ps.erase ? (1.0f - (1.0f - brushAlpha) * (1.0f - strokeVal)) : (brushAlpha * (1.0f - strokeVal));
        }
        return std::clamp(brushAlpha, 0.0f, 1.0f);
    }
    case MaskComponentKind::LuminanceRange: {
        const float lo = (comp.luminanceRange.low <= 0.0f)
            ? 1.0f
            : ((comp.luminanceRange.lowFeather <= 0.0f)
                ? (luma >= comp.luminanceRange.low ? 1.0f : 0.0f)
                : safeSmoothstep(std::max(0.0f, comp.luminanceRange.low - comp.luminanceRange.lowFeather),
                                 comp.luminanceRange.low, luma));
        const float hi = (comp.luminanceRange.high >= 1.0f)
            ? 1.0f
            : ((comp.luminanceRange.highFeather <= 0.0f)
                ? (luma <= comp.luminanceRange.high ? 1.0f : 0.0f)
                : (1.0f - safeSmoothstep(comp.luminanceRange.high,
                                         std::min(1.0f, comp.luminanceRange.high + comp.luminanceRange.highFeather),
                                         luma)));
        return std::clamp(lo * hi, 0.0f, 1.0f);
    }
    case MaskComponentKind::ColorRange: {
        const float rangeScale = 0.25f + 1.50f * (comp.colorRange.range * 0.01f);
        const float hueHalf = std::max(4.0f, (5.0f + 0.55f * comp.colorRange.hueRange) * rangeScale);
        const float satHalf = std::max(0.05f, (0.08f + 0.44f * (comp.colorRange.satRange * 0.01f)) * rangeScale);
        const float lumHalf = std::max(0.05f, (0.08f + 0.44f * (comp.colorRange.lumRange * 0.01f)) * rangeScale);
        float dh = std::abs(hue - comp.colorRange.srcHue);
        if (dh > 180.0f) dh = 360.0f - dh;
        const float nh = std::min(1.0f, dh / hueHalf);
        const float ns = std::min(1.0f, std::abs(sat - comp.colorRange.srcSaturation) / satHalf);
        const float nl = std::min(1.0f, std::abs(bright - comp.colorRange.srcLuminance) / lumHalf);
        const float d = std::min(1.0f, std::sqrt(nh * nh + ns * ns + nl * nl));
        return 1.0f - d * d * (3.0f - 2.0f * d);
    }
    case MaskComponentKind::LowSatProtect: {
        const float rawProt = (comp.lowSatProtect.threshold >= 1.0f)
            ? 1.0f
            : (1.0f - safeSmoothstep(comp.lowSatProtect.threshold,
                                     comp.lowSatProtect.threshold + std::max(comp.lowSatProtect.feather, 1.0e-4f),
                                     sat));
        return std::clamp(rawProt * (comp.lowSatProtect.strength * 0.01f), 0.0f, 1.0f);
    }
    case MaskComponentKind::Raster: return comp.raster.image->sample(u, v);
    }
    return 0.0f;
}

float evalLayerWeightCpu(
    const LocalMaskLayer& layer, int ix, int iy, float u, float v, float scaleX, float scaleY,
    const RGB& baseLinearRgb, bool readsColor, const ImageData* fallbackAnchorImage, const SubRectMap* fallbackRoi,
    const PreparedBrushAnchorSlice& anchors, const std::vector<ResolvedCpuBrushComponent>& resolvedBrushes,
    bool encodedInput = false
) noexcept {
    RGB srgb01(0.0f, 0.0f, 0.0f);
    float luma = 0.0f, hue = 0.0f, sat = 0.0f, bright = 0.0f;
    if (readsColor) {
        srgb01 = encodedInput ? clamp01Rgb(baseLinearRgb) : clamp01Rgb(extLinearToSrgb(baseLinearRgb));
        luma = rec709Luma(srgb01);
        pointColorRgbToHsb(srgb01.r, srgb01.g, srgb01.b, hue, sat, bright);
    }

    size_t brushCursor = 0u;
    float layerAlpha = 0.0f;
    bool hasFirst = false;
    for (const auto& comp : layer.components) {
        if (!comp.enabled || comp.opacity <= 0.0f) continue;
        const ResolvedCpuBrushComponent* rb = (comp.kind == MaskComponentKind::Brush && brushCursor < resolvedBrushes.size())
            ? &resolvedBrushes[brushCursor++] : nullptr;
        float rawW = evalComponentWeightCpu(
            comp, ix, iy, u, v, scaleX, scaleY, srgb01, luma, hue, sat, bright,
            fallbackAnchorImage, fallbackRoi, anchors, rb);
        if (comp.inverted) {
            rawW = 1.0f - rawW;
        }
        const float cw = std::clamp(rawW * (comp.opacity * 0.01f), 0.0f, 1.0f);
        if (!hasFirst) {
            layerAlpha = (comp.op == MaskBooleanOp::Subtract) ? 0.0f : cw;
            hasFirst = true;
        } else if (comp.op == MaskBooleanOp::Add) {
            layerAlpha = 1.0f - (1.0f - layerAlpha) * (1.0f - cw);
        } else if (comp.op == MaskBooleanOp::Subtract) {
            layerAlpha = layerAlpha * (1.0f - cw);
        } else {
            layerAlpha = layerAlpha * cw;
        }
    }
    const float amountNorm = std::clamp(layer.amount * 0.01f, 0.0f, 1.0f);
    if (!hasFirst) {
        return layer.inverted ? amountNorm : 0.0f;
    }
    if (layer.inverted) {
        layerAlpha = 1.0f - layerAlpha;
    }
    return std::clamp(layerAlpha * amountNorm, 0.0f, 1.0f);
}

inline RGB applyToneAndColorPostDehazeCpu(
    RGB s, const LocalMaskAdjustments& adj, const ToneCurveGpuParameters* tcGpu,
    bool basicV5 = false, bool skipHighlightsShadows = false
) noexcept {
    if (!skipHighlightsShadows && (adj.highlights != 0.0f || adj.shadows != 0.0f)) {
        s = clamp01Rgb(detail::hsApplyHighlightsShadows(s, adj.highlights, adj.shadows));
    }
    s = applyBlackWhite(s, adj.blackPoint, adj.whitePoint);
    if (adj.contrast != 0.0f && !basicV5) {
        const float cf = 1.0f + adj.contrast * 0.6f;
        s = clamp01Rgb(RGB((s.r - 0.5f) * cf + 0.5f, (s.g - 0.5f) * cf + 0.5f, (s.b - 0.5f) * cf + 0.5f));
    }
    if (tcGpu != nullptr && tcGpu->count > 0u) {
        s = RGB(evalCurveGpuSegmentScalar(*tcGpu, s.r), evalCurveGpuSegmentScalar(*tcGpu, s.g), evalCurveGpuSegmentScalar(*tcGpu, s.b));
    }
    if (adj.hueShift != 0.0f || adj.saturation != 0.0f) {
        float h = 0.0f, sat = 0.0f, l = 0.0f;
        rgbToHsl(s, h, sat, l);
        s = hslToRgb(wrapHue360(h + adj.hueShift), std::clamp(sat * (1.0f + adj.saturation), 0.0f, 1.0f), l);
    }
    return s;
}

bool toneCurveConfigEqual(const ToneCurveConfig& a, const ToneCurveConfig& b) noexcept {
    if (a.mode != b.mode) return false;
    if (a.mode == ToneCurveMode::Legacy) return true;
    if (a.count != b.count || a.count > kToneCurveMaxPoints) return false;
    for (uint32_t i = 0; i < a.count; ++i) {
        if (a.points[i].x != b.points[i].x || a.points[i].y != b.points[i].y) {
            return false;
        }
    }
    return true;
}

}

bool LocalMaskAdjustments::valid() const {
    return inRange(exposureEv, -4.0f, 4.0f) && inRange(contrast, -1.0f, 1.0f) &&
           inRange(highlights, -1.0f, 1.0f) && inRange(shadows, -1.0f, 1.0f) &&
           inRange(blackPoint, -1.0f, 1.0f) && inRange(whitePoint, -1.0f, 1.0f) &&
           inRange(temperature, -100.0f, 100.0f) && inRange(tint, -100.0f, 100.0f) &&
           validToneCurve(toneCurve, ToneCurveEndpoints::Free) &&
           inRange(saturation, -1.0f, 1.0f) && inRange(hueShift, -180.0f, 180.0f) &&
           inRange(texture, -1.0f, 1.0f) && inRange(clarity, -1.0f, 1.0f) &&
           inRange(dehaze, -1.0f, 1.0f) && inRange(sharpening, -1.0f, 1.0f) && inRange(denoise, 0.0f, 1.0f);
}

bool LocalMaskAdjustments::activeIgnoringPostLookAndExpWbV5() const {
    if (highlights != 0.0f || shadows != 0.0f ||
        blackPoint != 0.0f || whitePoint != 0.0f ||
        saturation != 0.0f || hueShift != 0.0f ||
        sharpening != 0.0f || denoise != 0.0f) return true;
    if (toneCurve.mode == ToneCurveMode::Custom && validToneCurve(toneCurve, ToneCurveEndpoints::Free))
        return ToneCurve(toneCurve, ToneCurveEndpoints::Free).active();
    return false;
}

bool LocalMaskAdjustments::activeIgnoringPostLookV5() const {
    return hasExposureOrWb() || activeIgnoringPostLookAndExpWbV5();
}

bool LocalMaskAdjustments::activeIgnoringDehaze() const {
    return contrast != 0.0f || clarity != 0.0f || texture != 0.0f || activeIgnoringPostLookV5();
}

bool LocalMaskAdjustments::active() const {
    return dehaze != 0.0f || activeIgnoringDehaze();
}

bool LocalMaskAdjustments::gpuSupported() const {
    if (toneCurve.mode != ToneCurveMode::Custom) return true;
    if (!validToneCurve(toneCurve, ToneCurveEndpoints::Free)) return false;
    return ToneCurve(toneCurve, ToneCurveEndpoints::Free).gpuSupported();
}

bool LocalMaskAdjustments::operator==(const LocalMaskAdjustments& other) const noexcept {
    return exposureEv == other.exposureEv && contrast == other.contrast &&
           highlights == other.highlights && shadows == other.shadows &&
           blackPoint == other.blackPoint && whitePoint == other.whitePoint &&
           temperature == other.temperature && tint == other.tint &&
           toneCurveConfigEqual(toneCurve, other.toneCurve) &&
           saturation == other.saturation && hueShift == other.hueShift &&
           texture == other.texture && clarity == other.clarity &&
           dehaze == other.dehaze && sharpening == other.sharpening && denoise == other.denoise;
}

bool LocalMaskLayer::valid() const {
    if (!validLocalEditUtf8(id, kLocalMaskMaxIdBytes)) return false;
    if (!validLocalEditUtf8(name, kLocalMaskMaxNameBytes)) return false;
    if (!inRange(amount, 0.0f, 100.0f)) return false;
    if (components.size() > kLocalMaskMaxComponentsPerLayer) return false;
    size_t totalPoints = 0;
    for (const auto& c : components) {
        if (!c.valid()) return false;
        const size_t pts = c.brushPointCount();
        if (pts > kLocalMaskMaxTotalBrushPoints - totalPoints) return false;
        totalPoints += pts;
    }
    return adjustments.valid();
}

bool LocalMaskLayer::maskActive() const {
    if (!enabled || amount <= 0.0f) return false;
    if (inverted) return true;
    for (const auto& c : components) {
        if (c.enabled && c.opacity > 0.0f) return true;
    }
    return false;
}

bool LocalMaskLayer::active() const {
    return maskActive() && adjustments.active();
}

bool LocalMaskLayer::gpuSupported() const {
    if (!active()) return true;
    return adjustments.gpuSupported();
}

bool LocalMaskLayer::needsGuide(bool forOverlay) const {
    if (forOverlay) {
        if (!maskActive()) return false;
    } else {
        if (!active()) return false;
        if (adjustments.dehaze != 0.0f || adjustments.clarity != 0.0f) return true;
    }
    for (const auto& c : components) {
        if (!c.enabled || c.opacity <= 0.0f || c.kind != MaskComponentKind::Brush) continue;
        for (const auto& st : c.brush.strokes) {
            if (st.autoMask && !st.points.empty()) return true;
        }
    }
    return false;
}

size_t LocalMaskLayer::brushPointCount() const noexcept {
    size_t total = 0;
    for (const auto& c : components) {
        total += c.brushPointCount();
    }
    return total;
}

bool LocalMaskLayer::operator==(const LocalMaskLayer& other) const noexcept {
    return id == other.id && name == other.name && enabled == other.enabled &&
           inverted == other.inverted && amount == other.amount &&
           components == other.components && adjustments == other.adjustments;
}

bool LocalMaskStackOptions::valid() const {
    if (layers.size() > kLocalMaskMaxLayers) return false;
    size_t totalPoints = 0;
    RasterMaskBudget rasterBudget;
    for (const auto& layer : layers) {
        if (!layer.valid()) return false;
        for (const auto& c : layer.components)
            if (c.kind == MaskComponentKind::Raster && !rasterBudget.admit(c.raster)) return false;
        const size_t pts = layer.brushPointCount();
        if (pts > kLocalMaskMaxTotalBrushPoints - totalPoints) return false;
        totalPoints += pts;
    }
    return true;
}

bool LocalMaskStackOptions::active() const {
    for (const auto& layer : layers) if (layer.active()) return true;
    return false;
}

bool LocalMaskStackOptions::gpuSupported() const {
    for (const auto& layer : layers) if (!layer.gpuSupported()) return false;
    return true;
}

bool LocalMaskStackOptions::needsGuide(bool forOverlay) const {
    for (const auto& layer : layers) if (layer.needsGuide(forOverlay)) return true;
    return false;
}

size_t LocalMaskStackOptions::totalBrushPoints() const noexcept {
    size_t total = 0;
    for (const auto& layer : layers) total += layer.brushPointCount();
    return total;
}

namespace {
uint64_t hashLocalMaskStackImpl(const LocalMaskStackOptions& options, int v5Mode) noexcept {
    uint64_t h = 14695981039346656037ULL;
    auto keepLayer = [v5Mode](const LocalMaskLayer& l) noexcept {
        return v5Mode == 0 || (l.maskActive() && (v5Mode == 1 ? l.adjustments.activeIgnoringPostLookV5()
            : (v5Mode == 2 ? l.adjustments.activeBeforeClarityV5() : l.adjustments.activeBeforeTextureV5())));
    };
    uint32_t included = 0u;
    for (const auto& layer : options.layers) if (keepLayer(layer)) ++included;
    fnvCombineU32(h, included);
    for (const auto& layer : options.layers) {
        if (!keepLayer(layer)) continue;
        fnvCombineBytes(h, layer.id);
        fnvCombineU32(h, layer.enabled ? 1u : 0u);
        fnvCombineU32(h, layer.inverted ? 1u : 0u);
        fnvCombineF32(h, layer.amount);
        fnvCombineU32(h, static_cast<uint32_t>(layer.components.size()));
        for (const auto& comp : layer.components) {
            fnvCombineBytes(h, comp.id);
            fnvCombineU32(h, static_cast<uint32_t>(comp.kind));
            fnvCombineU32(h, static_cast<uint32_t>(comp.op));
            fnvCombineU32(h, comp.enabled ? 1u : 0u);
            fnvCombineU32(h, comp.inverted ? 1u : 0u);
            fnvCombineF32(h, comp.opacity);
            switch (comp.kind) {
            case MaskComponentKind::LinearGradient:
                fnvCombineF32(h, comp.linear.start.x); fnvCombineF32(h, comp.linear.start.y);
                fnvCombineF32(h, comp.linear.end.x); fnvCombineF32(h, comp.linear.end.y);
                fnvCombineF32(h, comp.linear.feather);
                break;
            case MaskComponentKind::RadialGradient:
                fnvCombineF32(h, comp.radial.center.x); fnvCombineF32(h, comp.radial.center.y);
                fnvCombineF32(h, comp.radial.radiusX); fnvCombineF32(h, comp.radial.radiusY);
                fnvCombineF32(h, comp.radial.rotationDeg); fnvCombineF32(h, comp.radial.feather);
                fnvCombineF32(h, comp.radial.midpoint);
                break;
            case MaskComponentKind::Brush:
                fnvCombineU32(h, static_cast<uint32_t>(comp.brush.strokes.size()));
                for (const auto& st : comp.brush.strokes) {
                    fnvCombineF32(h, st.radius); fnvCombineF32(h, st.feather);
                    fnvCombineF32(h, st.flow); fnvCombineF32(h, st.density);
                    fnvCombineU32(h, st.autoMask ? 1u : 0u); fnvCombineU32(h, st.erase ? 1u : 0u);
                    fnvCombineU32(h, static_cast<uint32_t>(st.points.size()));
                    for (const auto& pt : st.points) { fnvCombineF32(h, pt.x); fnvCombineF32(h, pt.y); }
                }
                break;
            case MaskComponentKind::LuminanceRange:
                fnvCombineF32(h, comp.luminanceRange.low); fnvCombineF32(h, comp.luminanceRange.high);
                fnvCombineF32(h, comp.luminanceRange.lowFeather); fnvCombineF32(h, comp.luminanceRange.highFeather);
                break;
            case MaskComponentKind::ColorRange:
                fnvCombineF32(h, comp.colorRange.srcHue); fnvCombineF32(h, comp.colorRange.srcSaturation);
                fnvCombineF32(h, comp.colorRange.srcLuminance); fnvCombineF32(h, comp.colorRange.range);
                fnvCombineF32(h, comp.colorRange.hueRange); fnvCombineF32(h, comp.colorRange.satRange);
                fnvCombineF32(h, comp.colorRange.lumRange);
                break;
            case MaskComponentKind::LowSatProtect:
                fnvCombineF32(h, comp.lowSatProtect.threshold); fnvCombineF32(h, comp.lowSatProtect.feather);
                fnvCombineF32(h, comp.lowSatProtect.strength);
                break;
            case MaskComponentKind::Raster: {
                const uint64_t key = comp.raster.image ? comp.raster.image->contentHash : 0u;
                fnvCombineU32(h, static_cast<uint32_t>(key)); fnvCombineU32(h, static_cast<uint32_t>(key >> 32));
                break;
            }
            }
        }
        const auto& adj = layer.adjustments;
        fnvCombineF32(h, adj.exposureEv); fnvCombineF32(h, v5Mode == 1 ? 0.0f : adj.contrast);
        fnvCombineF32(h, adj.highlights); fnvCombineF32(h, adj.shadows);
        fnvCombineF32(h, adj.blackPoint); fnvCombineF32(h, adj.whitePoint);
        fnvCombineF32(h, adj.temperature); fnvCombineF32(h, adj.tint);
        fnvCombineU32(h, static_cast<uint32_t>(adj.toneCurve.mode)); fnvCombineU32(h, adj.toneCurve.count);
        for (uint32_t i = 0; i < adj.toneCurve.count && i < kToneCurveMaxPoints; ++i) {
            fnvCombineF32(h, static_cast<float>(adj.toneCurve.points[i].x));
            fnvCombineF32(h, static_cast<float>(adj.toneCurve.points[i].y));
        }
        fnvCombineF32(h, adj.saturation); fnvCombineF32(h, adj.hueShift);
        fnvCombineF32(h, v5Mode != 0 ? 0.0f : adj.texture); fnvCombineF32(h, (v5Mode == 1 || v5Mode == 2) ? 0.0f : adj.clarity);
        fnvCombineF32(h, v5Mode == 1 ? 0.0f : adj.dehaze);
        fnvCombineF32(h, adj.sharpening); fnvCombineF32(h, adj.denoise);
    }
    return h;
}
}

uint64_t hashLocalMaskStack(const LocalMaskStackOptions& options) noexcept { return hashLocalMaskStackImpl(options, 0); }
uint64_t hashLocalMaskStackPreLook(const LocalMaskStackOptions& options, bool basicV5) noexcept { return hashLocalMaskStackImpl(options, basicV5 ? 1 : 0); }
uint64_t hashLocalMaskStackBeforeClarityV5(const LocalMaskStackOptions& options, bool basicV5) noexcept { return hashLocalMaskStackImpl(options, basicV5 ? 2 : 0); }
uint64_t hashLocalMaskStackBeforeTextureV5(const LocalMaskStackOptions& options, bool basicV5) noexcept { return hashLocalMaskStackImpl(options, basicV5 ? 3 : 0); }

int computeLocalMaskRoiHalo(const LocalMaskStackOptions& options, int canvasW, int canvasH, bool basicV5) {
    if (!options.valid() || !options.active() || canvasW <= 0 || canvasH <= 0) return 0;
    const float refDim = static_cast<float>(std::max(canvasW, canvasH));
    int haloSum = 0;
    for (const auto& layer : options.layers) {
        if (!layer.active()) continue;
        const auto& adj = layer.adjustments;
        int layerR = 0;
        if (!basicV5 && adj.dehaze != 0.0f) {
            layerR = std::max(layerR, std::clamp(static_cast<int>(std::lround(refDim * 0.008f)), 4, 24));
        }
        if (adj.denoise > 0.0f) {
            layerR = std::max(layerR, 2);
        }
        if (!basicV5 && adj.clarity != 0.0f) {
            const float sigma = std::clamp(refDim * 0.014f, 3.0f, 32.0f);
            layerR = std::max(layerR, static_cast<int>(std::ceil(3.0f * sigma)));
        }
        if (!basicV5 && adj.texture != 0.0f) {
            const float sigma = std::clamp(refDim * 0.0022f, 1.0f, 8.0f);
            layerR = std::max(layerR, static_cast<int>(std::ceil(3.0f * sigma)));
        }
        if (adj.sharpening != 0.0f) {
            const float sigma = std::clamp(refDim * 0.0012f, 0.8f, 3.0f);
            layerR = std::max(layerR, static_cast<int>(std::ceil(3.0f * sigma)));
        }
        haloSum += layerR;
        if (haloSum >= 128) return 128;
    }
    return std::min(haloSum, 128);
}

void computeLocalMaskWbGains(float temperature, float tint, float& outR, float& outG, float& outB) noexcept {
    if (temperature == 0.0f && tint == 0.0f) {
        outR = 1.0f;
        outG = 1.0f;
        outB = 1.0f;
        return;
    }
    const float t = temperature * 0.01f;
    const float g = tint * 0.01f;
    const float rawR = std::exp2(0.45f * t + 0.22f * g);
    const float rawG = std::exp2(-0.30f * g);
    const float rawB = std::exp2(-0.55f * t + 0.22f * g);
    const float norm = std::max(0.2126f * rawR + 0.7152f * rawG + 0.0722f * rawB, 1.0e-6f);
    outR = rawR / norm;
    outG = rawG / norm;
    outB = rawB / norm;
}

LocalMaskPreparedAnchors prepareLocalMaskAnchors(
    const ImageData& stage4Image,
    const LocalMaskStackOptions& options,
    const SubRectMap* roiMap,
    bool includeInactiveAdjustments
) {
    LocalMaskPreparedAnchors out;
    out.stackHash = hashLocalMaskStack(options);
    out.includesInactiveAdjustments = includeInactiveAdjustments;
    if (!options.valid() || (!includeInactiveAdjustments && !options.active()) ||
        stage4Image.width <= 0 || stage4Image.height <= 0 ||
        stage4Image.pixels.size() != static_cast<size_t>(stage4Image.width) * static_cast<size_t>(stage4Image.height)) {
        return out;
    }

    float offsetX = 0.0f, offsetY = 0.0f, scaleX = 1.0f, scaleY = 1.0f;
    if (roiMap != nullptr && roiMap->active()) {
        const float srcW = static_cast<float>(roiMap->fullWidth);
        const float srcH = static_cast<float>(roiMap->fullHeight);
        offsetX = static_cast<float>(roiMap->sourceX0) / srcW;
        offsetY = static_cast<float>(roiMap->sourceY0) / srcH;
        scaleX = static_cast<float>(roiMap->sourceSpanX) / srcW;
        scaleY = static_cast<float>(roiMap->sourceSpanY) / srcH;
    }

    for (const auto& layer : options.layers) {
        if (includeInactiveAdjustments ? !layer.maskActive() : !layer.active()) continue;
        for (const auto& comp : layer.components) {
            if (!comp.enabled || comp.opacity <= 0.0f || comp.kind != MaskComponentKind::Brush) continue;
            for (const auto& stroke : comp.brush.strokes) {
                for (const auto& pt : stroke.points) {
                    const float su = (pt.x - offsetX) / std::max(scaleX, 1.0e-6f);
                    const float sv = (pt.y - offsetY) / std::max(scaleY, 1.0e-6f);
                    const RGB srgb = bilinearSampleSrgb01(stage4Image, su, sv);
                    const float lum = rec709Luma(srgb);
                    out.rgbaLum.push_back(srgb.r);
                    out.rgbaLum.push_back(srgb.g);
                    out.rgbaLum.push_back(srgb.b);
                    out.rgbaLum.push_back(lum);
                }
            }
        }
    }
    return out;
}

bool projectMaskPointOutputToSource(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const MaskPoint& outputNorm,
    MaskPoint& outSourceNorm
) {
    if (!std::isfinite(outputNorm.x) || !std::isfinite(outputNorm.y)) return false;
    double sx = 0.0;
    double sy = 0.0;
    if (!geometryOutputNormToSourceNorm(
            sourceWidth, sourceHeight, geometry,
            static_cast<double>(outputNorm.x), static_cast<double>(outputNorm.y), sx, sy)) {
        return false;
    }
    MaskPoint mapped{static_cast<float>(sx), static_cast<float>(sy)};
    if (!mapped.validInRange(kLocalMaskMinCoord, kLocalMaskMaxCoord)) return false;
    outSourceNorm = mapped;
    return true;
}

bool projectMaskPointSourceToOutput(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const MaskPoint& sourceNorm,
    MaskPoint& outOutputNorm
) {
    if (!sourceNorm.validInRange(kLocalMaskMinCoord, kLocalMaskMaxCoord)) return false;
    double ox = 0.0;
    double oy = 0.0;
    if (!geometrySourceNormToOutputNorm(
            sourceWidth, sourceHeight, geometry,
            static_cast<double>(sourceNorm.x), static_cast<double>(sourceNorm.y), ox, oy)) {
        return false;
    }
    if (!std::isfinite(ox) || !std::isfinite(oy)) return false;
    outOutputNorm = MaskPoint{static_cast<float>(ox), static_cast<float>(oy)};
    return true;
}

namespace {
bool resolveLayerPixelBounds(
    const LocalMaskLayer& layer, int width, int height,
    float fullWorkW, float fullWorkH, float roiOffsetX, float roiOffsetY,
    float roiScaleX, float roiScaleY, int& xStart, int& yStart, int& xEnd, int& yEnd
) noexcept {
    xStart = 0; yStart = 0; xEnd = width; yEnd = height;
    float tightBbox[4]{0.0f, 0.0f, 1.0f, 1.0f};
    if (!computeLayerTightBbox(layer, fullWorkW, fullWorkH, tightBbox)) return true;
    if (tightBbox[2] < tightBbox[0] || tightBbox[3] < tightBbox[1]) return false;
    const float fx0 = ((tightBbox[0] - roiOffsetX) / std::max(roiScaleX, 1.0e-6f)) * static_cast<float>(width) - 0.5f;
    const float fx1 = ((tightBbox[2] - roiOffsetX) / std::max(roiScaleX, 1.0e-6f)) * static_cast<float>(width) - 0.5f;
    const float fy0 = ((tightBbox[1] - roiOffsetY) / std::max(roiScaleY, 1.0e-6f)) * static_cast<float>(height) - 0.5f;
    const float fy1 = ((tightBbox[3] - roiOffsetY) / std::max(roiScaleY, 1.0e-6f)) * static_cast<float>(height) - 0.5f;
    xStart = std::max(0, static_cast<int>(std::floor(fx0)));
    xEnd = std::min(width, static_cast<int>(std::ceil(fx1)) + 1);
    yStart = std::max(0, static_cast<int>(std::floor(fy0)));
    yEnd = std::min(height, static_cast<int>(std::ceil(fy1)) + 1);
    return xStart < xEnd && yStart < yEnd;
}

void applyLocalMasksDisplayV5ExpWbPass(
    ImageData& image, const LocalMaskStackOptions& options, const SubRectMap& roiMap,
    float roiOffsetX, float roiOffsetY, float roiScaleX, float roiScaleY,
    float fullWorkW, float fullWorkH, float scaleX, float scaleY,
    const PreparedBrushAnchorSlice& anchorSlice,
    LocalMaskSavedWeights* savedWeightsOut,
    std::vector<uint8_t>& weightAlreadySaved
) {
    struct Entry {
        const LocalMaskLayer* layer = nullptr;
        int xStart = 0, yStart = 0, xEnd = 0, yEnd = 0;
        int wSlot = -1;
        size_t activeIdx = 0u;
        float ev = 0.0f;
        std::array<float, 3> logG{0.0f, 0.0f, 0.0f};
        bool readsColor = false;
        std::vector<ResolvedCpuBrushComponent> brushes;
    };
    const int width = image.width, height = image.height;
    const BrushGridKey grid = BrushGridKey::make(width, height, roiMap);
    std::vector<Entry> expEntries, saveOnlyEntries;
    size_t layerPointOffset = 0u, activeIdx = 0u;
    int uX0 = width, uY0 = height, uX1 = 0, uY1 = 0;
    for (const auto& layer : options.layers) {
        if (!layer.active()) continue;
        const size_t myActive = activeIdx++;
        const size_t ptOff = layerPointOffset;
        layerPointOffset += layer.brushPointCount();
        const bool hasExpWb = layer.adjustments.hasExposureOrWb();
        const int wSlot = (savedWeightsOut && myActive < savedWeightsOut->layerSlot.size())
            ? savedWeightsOut->layerSlot[myActive] : -1;
        if (!hasExpWb && wSlot < 0) continue;
        int x0 = 0, y0 = 0, x1 = width, y1 = height;
        if (!resolveLayerPixelBounds(layer, width, height, fullWorkW, fullWorkH,
                                     roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, x0, y0, x1, y1)) continue;
        Entry e;
        e.layer = &layer;
        e.xStart = x0; e.yStart = y0; e.xEnd = x1; e.yEnd = y1;
        e.activeIdx = myActive;
        e.wSlot = wSlot;
        e.readsColor = layerReadsPixelColorCpu(layer);
        e.brushes = prepareLayerBrushesCpu(layer, grid, ptOff);
        if (hasExpWb) {
            e.ev = layer.adjustments.exposureEv;
            e.logG = displayV5BradfordLog2ConeGains(layer.adjustments.temperature, layer.adjustments.tint);
            uX0 = std::min(uX0, x0); uY0 = std::min(uY0, y0);
            uX1 = std::max(uX1, x1); uY1 = std::max(uY1, y1);
            expEntries.push_back(std::move(e));
        } else {
            saveOnlyEntries.push_back(std::move(e));
        }
    }
    if (expEntries.empty() || uX0 >= uX1 || uY0 >= uY1) return;
    weightAlreadySaved.assign(activeIdx, 0u);
    for (const auto& e : saveOnlyEntries) {
        if (e.wSlot < 0) continue;
        weightAlreadySaved[e.activeIdx] = 1u;
        uint16_t* wPlane = savedWeightsOut->plane(e.wSlot);
        forEachRowRange(e.yStart, e.yEnd, [&](int y) {
            const float v = roiOffsetY + ((static_cast<float>(y) + 0.5f) / static_cast<float>(height)) * roiScaleY;
            const RGB* row = image.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
            uint16_t* wRow = wPlane + static_cast<size_t>(y) * static_cast<size_t>(width);
            for (int x = e.xStart; x < e.xEnd; ++x) {
                const float u = roiOffsetX + ((static_cast<float>(x) + 0.5f) / static_cast<float>(width)) * roiScaleX;
                const float w = evalLayerWeightCpu(*e.layer, x, y, u, v, scaleX, scaleY, row[x],
                    e.readsColor, &image, &roiMap, anchorSlice, e.brushes);
                wRow[x] = static_cast<uint16_t>(std::lround(std::clamp(w, 0.0f, 1.0f) * 65535.0f));
            }
        });
    }
    for (const auto& e : expEntries) {
        if (e.wSlot >= 0) weightAlreadySaved[e.activeIdx] = 1u;
    }
    forEachRowRange(uY0, uY1, [&](int y) {
        const float v = roiOffsetY + ((static_cast<float>(y) + 0.5f) / static_cast<float>(height)) * roiScaleY;
        RGB* row = image.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
        for (int x = uX0; x < uX1; ++x) {
            const float u = roiOffsetX + ((static_cast<float>(x) + 0.5f) / static_cast<float>(width)) * roiScaleX;
            const RGB baseLin = row[x];
            float sumEv = 0.0f;
            std::array<float, 3> sumLogG{0.0f, 0.0f, 0.0f};
            for (const auto& e : expEntries) {
                if (x < e.xStart || x >= e.xEnd || y < e.yStart || y >= e.yEnd) continue;
                const float w = evalLayerWeightCpu(*e.layer, x, y, u, v, scaleX, scaleY, baseLin,
                    e.readsColor, &image, &roiMap, anchorSlice, e.brushes);
                if (e.wSlot >= 0) {
                    savedWeightsOut->plane(e.wSlot)[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] =
                        static_cast<uint16_t>(std::lround(std::clamp(w, 0.0f, 1.0f) * 65535.0f));
                }
                if (w > 1.0e-6f) {
                    sumEv += w * e.ev;
                    sumLogG[0] += w * e.logG[0];
                    sumLogG[1] += w * e.logG[1];
                    sumLogG[2] += w * e.logG[2];
                }
            }
            if (sumEv != 0.0f || sumLogG[0] != 0.0f || sumLogG[1] != 0.0f || sumLogG[2] != 0.0f) {
                row[x] = applyDisplayV5MaskExposureWb(baseLin, sumEv, sumLogG);
            }
        }
    });
}

PreparedBrushAnchorSlice resolveLocalMaskAnchorSlice(
    const ImageData& image, const LocalMaskStackOptions& options, const SubRectMap& roiMap,
    const LocalMaskPreparedAnchors* precomputedAnchors
) {
    bool needAnchors = false;
    for (const auto& layer : options.layers) {
        if (!layer.active() || needAnchors) continue;
        for (const auto& comp : layer.components) {
            if (!comp.enabled || comp.opacity <= 0.0f || comp.kind != MaskComponentKind::Brush) continue;
            for (const auto& st : comp.brush.strokes) {
                if (st.autoMask && !st.points.empty()) { needAnchors = true; break; }
            }
            if (needAnchors) break;
        }
    }
    PreparedBrushAnchorSlice slice{};
    if (!needAnchors) return slice;
    if (precomputedAnchors && precomputedAnchors->valid() && !precomputedAnchors->rgbaLum.empty()) {
        slice.data = precomputedAnchors->rgbaLum.data();
        slice.count = precomputedAnchors->rgbaLum.size() / 4u;
    } else {
        LocalMaskPreparedAnchors generated = prepareLocalMaskAnchors(image, options, roiMap.active() ? &roiMap : nullptr);
        slice.localStorage = std::move(generated.rgbaLum);
        slice.data = slice.localStorage.empty() ? nullptr : slice.localStorage.data();
        slice.count = slice.localStorage.size() / 4u;
    }
    return slice;
}
}

void applyLocalMasks(ImageData& image, const LocalMaskStackOptions& options, const SubRectMap& roiMap,
    const LocalMaskPreparedAnchors* precomputedAnchors, bool unbounded, bool basicV5,
    const BasicToneV3Field* basicField, bool displayInput, LocalMaskSavedWeights* savedWeightsOut) {
    if (!options.valid() || !options.active() || image.width <= 0 || image.height <= 0 ||
        image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) return;

    const int width = image.width, height = image.height;
    const size_t totalPixels = static_cast<size_t>(width) * static_cast<size_t>(height);
    float roiOffsetX = 0.0f, roiOffsetY = 0.0f, roiScaleX = 1.0f, roiScaleY = 1.0f, fullWorkW = 1.0f, fullWorkH = 1.0f;
    resolveSubRectParams(width, height, roiMap, roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, fullWorkW, fullWorkH);
    const float refDim = std::max(fullWorkW, fullWorkH);
    const float scaleX = fullWorkW / std::max(refDim, 1.0f), scaleY = fullWorkH / std::max(refDim, 1.0f);

    const bool v5DisplayExpWb = basicV5 && displayInput;
    const bool stackHasExpWb = localMaskStackHasDisplayV5ExpWb(
        basicV5 ? ProcessingVersion::BasicV5 : ProcessingVersion::FrontEndV4, options, displayInput);
    LocalMaskSavedWeights localStage6Weights;
    LocalMaskSavedWeights* activeWeights = savedWeightsOut
        ? savedWeightsOut : (stackHasExpWb ? &localStage6Weights : nullptr);
    if (activeWeights) {
        *activeWeights = LocalMaskSavedWeights{};
        if (basicV5) {
            int nextSlot = 0;
            for (const auto& layer : options.layers) {
                if (!layer.active()) continue;
                const bool save = localMaskLayerNeedsSavedWeightV5(ProcessingVersion::BasicV5, layer, stackHasExpWb);
                activeWeights->layerSlot.push_back(save ? nextSlot++ : -1);
            }
            if (nextSlot > 0) activeWeights->allocate(width, height, nextSlot);
        }
    }

    const PreparedBrushAnchorSlice anchorSlice =
        resolveLocalMaskAnchorSlice(image, options, roiMap, precomputedAnchors);
    std::vector<uint8_t> weightAlreadySaved;
    if (v5DisplayExpWb) {
        applyLocalMasksDisplayV5ExpWbPass(image, options, roiMap, roiOffsetX, roiOffsetY, roiScaleX, roiScaleY,
            fullWorkW, fullWorkH, scaleX, scaleY, anchorSlice, activeWeights, weightAlreadySaved);
    }

    std::vector<RGB> sWork, sWorkNext, blurH;
    std::vector<float> darkH;
    size_t layerPointOffset = 0u, activeLayerIdx = 0u;
    for (const auto& layer : options.layers) {
        if (!layer.active()) continue;
        const int rawWSlot = (activeWeights && activeLayerIdx < activeWeights->layerSlot.size())
            ? activeWeights->layerSlot[activeLayerIdx] : -1;
        const bool wasPreSaved = (rawWSlot >= 0 && activeLayerIdx < weightAlreadySaved.size() && weightAlreadySaved[activeLayerIdx]);
        const int wSlot = wasPreSaved ? -1 : rawWSlot;
        const uint16_t* readWPlane = wasPreSaved ? activeWeights->plane(rawWSlot) : nullptr;
        ++activeLayerIdx;
        const size_t thisLayerPointOffset = layerPointOffset;
        layerPointOffset += layer.brushPointCount();
        const bool hasPreLookAdj = v5DisplayExpWb
            ? layer.adjustments.activeIgnoringPostLookAndExpWbV5()
            : (!basicV5 || layer.adjustments.activeIgnoringPostLookV5());
        if (!hasPreLookAdj && wSlot < 0) continue;

        int xStart = 0, yStart = 0, xEnd = width, yEnd = height;
        if (!resolveLayerPixelBounds(layer, width, height, fullWorkW, fullWorkH,
                                     roiOffsetX, roiOffsetY, roiScaleX, roiScaleY,
                                     xStart, yStart, xEnd, yEnd)) continue;
        uint16_t* wPlane = (wSlot >= 0) ? activeWeights->plane(wSlot) : nullptr;
        if (!hasPreLookAdj) {
            const BrushGridKey grid = BrushGridKey::make(width, height, roiMap);
            const auto resolvedBrushes = prepareLayerBrushesCpu(layer, grid, thisLayerPointOffset);
            const bool readsColor = layerReadsPixelColorCpu(layer);
            forEachRowRange(yStart, yEnd, [&](int y) {
                const float v = roiOffsetY + ((static_cast<float>(y) + 0.5f) / static_cast<float>(height)) * roiScaleY;
                const RGB* row = image.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                uint16_t* wRow = wPlane + static_cast<size_t>(y) * static_cast<size_t>(width);
                for (int x = xStart; x < xEnd; ++x) {
                    const float u = roiOffsetX + ((static_cast<float>(x) + 0.5f) / static_cast<float>(width)) * roiScaleX;
                    const float w = evalLayerWeightCpu(layer, x, y, u, v, scaleX, scaleY, row[x], readsColor, &image, &roiMap, anchorSlice, resolvedBrushes);
                    wRow[x] = static_cast<uint16_t>(std::lround(std::clamp(w, 0.0f, 1.0f) * 65535.0f));
                }
            });
            continue;
        }
        const auto& adj = layer.adjustments;
        ToneCurveGpuParameters tcGpu{};
        const ToneCurveGpuParameters* tcPtr = nullptr;
        if (adj.toneCurve.mode == ToneCurveMode::Custom) {
            const ToneCurve curve(adj.toneCurve, ToneCurveEndpoints::Free);
            if (curve.active()) { tcGpu = toneCurveGpuParameters(curve); tcPtr = &tcGpu; }
        }
        float wbR = 1.0f, wbG = 1.0f, wbB = 1.0f;
        if (!v5DisplayExpWb) computeLocalMaskWbGains(adj.temperature, adj.tint, wbR, wbG, wbB);
        const float expMul = v5DisplayExpWb ? 1.0f : std::exp2(adj.exposureEv);
        const bool useBasicV5Tone = basicV5 && basicField && !basicField->empty() && (adj.highlights != 0.0f || adj.shadows != 0.0f);
        const BasicToneV3Prepared btV5Prep = useBasicV5Tone ? BasicToneV3Prepared::make(width, height, BasicToneV3{-adj.highlights, adj.shadows}, basicField, roiMap, ProcessingVersion::BasicV5, !displayInput) : BasicToneV3Prepared{};
        const float hrScale = std::max(0.0f, (1.0f + (btV5Prep.active ? 0.0f : 0.5f * adj.highlights) + 0.35f * adj.whitePoint) * (1.0f + (basicV5 ? 0.0f : 0.25f * adj.contrast)));

        const bool hasSpatial = basicV5 ? adj.hasSpatialOpsIgnoringPostLookV5() : adj.hasSpatialOps();
        if (!hasSpatial) {
            const BrushGridKey grid = BrushGridKey::make(width, height, roiMap);
            const auto resolvedBrushes = readWPlane ? std::vector<ResolvedCpuBrushComponent>{}
                : prepareLayerBrushesCpu(layer, grid, thisLayerPointOffset);
            const bool readsColor = !readWPlane && layerReadsPixelColorCpu(layer);
            forEachRowRange(yStart, yEnd, [&](int y) {
                const float v = roiOffsetY + ((static_cast<float>(y) + 0.5f) / static_cast<float>(height)) * roiScaleY;
                const auto btRow = btV5Prep.active ? btV5Prep.prepareRow(y) : BasicToneV3Prepared::RowState{};
                RGB* row = image.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                uint16_t* wRow = wPlane ? (wPlane + static_cast<size_t>(y) * static_cast<size_t>(width)) : nullptr;
                const uint16_t* rRow = readWPlane ? (readWPlane + static_cast<size_t>(y) * static_cast<size_t>(width)) : nullptr;
                for (int x = xStart; x < xEnd; ++x) {
                    const float u = roiOffsetX + ((static_cast<float>(x) + 0.5f) / static_cast<float>(width)) * roiScaleX;
                    const RGB baseLin = row[x];
                    const float finalW = rRow ? (static_cast<float>(rRow[x]) * (1.0f / 65535.0f))
                        : evalLayerWeightCpu(layer, x, y, u, v, scaleX, scaleY, baseLin, readsColor, &image, &roiMap, anchorSlice, resolvedBrushes);
                    if (wRow) wRow[x] = static_cast<uint16_t>(std::lround(std::clamp(finalW, 0.0f, 1.0f) * 65535.0f));
                    if (finalW <= 1.0e-6f) continue;
                    RGB expLin(baseLin.r * expMul * wbR, baseLin.g * expMul * wbG, baseLin.b * expMul * wbB);
                    if (btV5Prep.active) expLin = btV5Prep.applyPixel(expLin, x, btRow);
                    const RGB extS = extLinearToSrgb(expLin);
                    const RGB s = clamp01Rgb(extS);
                    const RGB hr(std::max(extS.r - 1.0f, 0.0f), std::max(extS.g - 1.0f, 0.0f), std::max(extS.b - 1.0f, 0.0f));
                    const RGB nr = unbounded ? RGB(std::min(extS.r, 0.0f), std::min(extS.g, 0.0f), std::min(extS.b, 0.0f)) : RGB(0.0f, 0.0f, 0.0f);
                    const RGB sAdj = applyToneAndColorPostDehazeCpu(s, adj, tcPtr, basicV5, btV5Prep.active);
                    const RGB outExt(sAdj.r + hr.r * hrScale + nr.r, sAdj.g + hr.g * hrScale + nr.g, sAdj.b + hr.b * hrScale + nr.b);
                    row[x] = rgbLerp(baseLin, extSrgbToLinear(outExt), finalW);
                }
            });
            continue;
        }

        sWork.resize(totalPixels);
        sWorkNext.resize(totalPixels);

        forEachRowRange(0, height, [&](int y) {
            const auto btRow = btV5Prep.active ? btV5Prep.prepareRow(y) : BasicToneV3Prepared::RowState{};
            const RGB* srcRow = image.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
            RGB* dstRow = sWork.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
            for (int x = 0; x < width; ++x) {
                const RGB baseLin = srcRow[x];
                RGB expLin(baseLin.r * expMul * wbR, baseLin.g * expMul * wbG, baseLin.b * expMul * wbB);
                if (btV5Prep.active) expLin = btV5Prep.applyPixel(expLin, x, btRow);
                RGB s = clamp01Rgb(extLinearToSrgb(expLin));
                if (basicV5 || adj.dehaze == 0.0f) {
                    s = applyToneAndColorPostDehazeCpu(s, adj, tcPtr, basicV5, btV5Prep.active);
                }
                dstRow[x] = s;
            }
        });

        if (!basicV5 && adj.dehaze != 0.0f) {
            const int r = std::clamp(static_cast<int>(std::lround(refDim * 0.008f)), 4, 24);
            darkH.resize(totalPixels);
            forEachRowRange(0, height, [&](int y) {
                const RGB* srcRow = sWork.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                float* dstRow = darkH.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                for (int x = 0; x < width; ++x) {
                    float mn = 1.0f;
                    for (int dx = -r; dx <= r; ++dx) {
                        const int cx = std::clamp(x + dx, 0, width - 1);
                        const RGB& p = srcRow[cx];
                        mn = std::min(mn, std::min({p.r, p.g, p.b}));
                    }
                    dstRow[x] = mn;
                }
            });
            forEachRowRange(0, height, [&](int y) {
                const RGB* srcRow = sWork.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                RGB* dstRow = sWorkNext.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                for (int x = 0; x < width; ++x) {
                    float dark = 1.0f;
                    for (int dy = -r; dy <= r; ++dy) {
                        const int cy = std::clamp(y + dy, 0, height - 1);
                        dark = std::min(dark, darkH[static_cast<size_t>(cy) * static_cast<size_t>(width) + static_cast<size_t>(x)]);
                    }
                    RGB s = srcRow[x];
                    if (adj.dehaze > 0.0f) {
                        const float t = std::max(0.15f, 1.0f - adj.dehaze * 0.85f * dark);
                        s = clamp01Rgb(RGB(
                            (s.r - 0.95f) / t + 0.95f,
                            (s.g - 0.95f) / t + 0.95f,
                            (s.b - 0.95f) / t + 0.95f));
                    } else {
                        const float k = (-adj.dehaze) * 0.65f * (1.0f - dark);
                        const float ik = 1.0f - k;
                        s = clamp01Rgb(RGB(
                            s.r * ik + 0.95f * k,
                            s.g * ik + 0.95f * k,
                            s.b * ik + 0.95f * k));
                    }
                    dstRow[x] = applyToneAndColorPostDehazeCpu(s, adj, tcPtr, basicV5, btV5Prep.active);
                }
            });
            sWork.swap(sWorkNext);
        }

        if (adj.denoise > 0.0f) {
            const float denoise = std::clamp(adj.denoise, 0.0f, 1.0f);
            const float invTwoSs2 = 0.5f / (1.6f * 1.6f);
            const float sigmaR = 0.04f + 0.14f * denoise;
            const float invTwoSr2 = 0.5f / (sigmaR * sigmaR);
            forEachRowRange(0, height, [&](int y) {
                RGB* dstRow = sWorkNext.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                for (int x = 0; x < width; ++x) {
                    const RGB center = sWork[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
                    const float lCenter = rec709Luma(center);
                    RGB accum(0.0f, 0.0f, 0.0f);
                    float sumW = 0.0f;
                    for (int dy = -2; dy <= 2; ++dy) {
                        const int cy = std::clamp(y + dy, 0, height - 1);
                        const RGB* qRow = sWork.data() + static_cast<size_t>(cy) * static_cast<size_t>(width);
                        for (int dx = -2; dx <= 2; ++dx) {
                            const int cx = std::clamp(x + dx, 0, width - 1);
                            const RGB& q = qRow[cx];
                            const float dL = rec709Luma(q) - lCenter;
                            const float dist2 = static_cast<float>(dx * dx + dy * dy);
                            const float w = std::exp(-dist2 * invTwoSs2 - (dL * dL) * invTwoSr2);
                            accum = rgbAdd(accum, rgbScale(q, w));
                            sumW += w;
                        }
                    }
                    const RGB filtered = rgbScale(accum, 1.0f / std::max(sumW, 1.0e-6f));
                    dstRow[x] = clamp01Rgb(rgbLerp(center, filtered, denoise));
                }
            });
            sWork.swap(sWorkNext);
        }

        auto runGaussianSpatial = [&](float sigma, auto&& combinePixelFn) {
            const int r = std::max(1, static_cast<int>(std::ceil(3.0f * sigma)));
            const float invTwoS2 = 0.5f / std::max(sigma * sigma, 1.0e-4f);
            std::vector<float> weights(static_cast<size_t>(2 * r + 1));
            float sumWeights = 0.0f;
            for (int k = -r; k <= r; ++k) {
                const float w = std::exp(-static_cast<float>(k * k) * invTwoS2);
                weights[static_cast<size_t>(k + r)] = w;
                sumWeights += w;
            }
            const float invSum = 1.0f / std::max(sumWeights, 1.0e-6f);
            for (float& w : weights) w *= invSum;

            blurH.resize(totalPixels);
            forEachRowRange(0, height, [&](int y) {
                const RGB* srcRow = sWork.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                RGB* dstRow = blurH.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                for (int x = 0; x < width; ++x) {
                    RGB accum(0.0f, 0.0f, 0.0f);
                    for (int dx = -r; dx <= r; ++dx) {
                        const int cx = std::clamp(x + dx, 0, width - 1);
                        accum = rgbAdd(accum, rgbScale(srcRow[cx], weights[static_cast<size_t>(dx + r)]));
                    }
                    dstRow[x] = accum;
                }
            });
            forEachRowRange(0, height, [&](int y) {
                const RGB* srcRow = sWork.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                RGB* dstRow = sWorkNext.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                for (int x = 0; x < width; ++x) {
                    RGB accum(0.0f, 0.0f, 0.0f);
                    for (int dy = -r; dy <= r; ++dy) {
                        const int cy = std::clamp(y + dy, 0, height - 1);
                        accum = rgbAdd(
                            accum,
                            rgbScale(blurH[static_cast<size_t>(cy) * static_cast<size_t>(width) + static_cast<size_t>(x)],
                                     weights[static_cast<size_t>(dy + r)]));
                    }
                    dstRow[x] = combinePixelFn(srcRow[x], accum);
                }
            });
            sWork.swap(sWorkNext);
        };

        if (!basicV5 && adj.clarity != 0.0f) {
            const float clarity = adj.clarity;
            const float sigma = std::clamp(refDim * 0.014f, 3.0f, 32.0f);
            runGaussianSpatial(sigma, [clarity](const RGB& s, const RGB& blurred) noexcept -> RGB {
                const float l = rec709Luma(s);
                const float midtoneMask = 4.0f * l * (1.0f - l);
                return clamp01Rgb(rgbAdd(s, rgbScale(rgbSub(s, blurred), clarity * 0.45f * midtoneMask)));
            });
        }

        if (!basicV5 && adj.texture != 0.0f) {
            const float texture = adj.texture;
            const float sigma = std::clamp(refDim * 0.0022f, 1.0f, 8.0f);
            runGaussianSpatial(sigma, [texture](const RGB& s, const RGB& blurred) noexcept -> RGB {
                return clamp01Rgb(rgbAdd(s, rgbScale(rgbSub(s, blurred), texture * 0.55f)));
            });
        }

        if (adj.sharpening != 0.0f) {
            const float sharpen = adj.sharpening;
            const float sigma = std::clamp(refDim * 0.0012f, 0.8f, 3.0f);
            runGaussianSpatial(sigma, [sharpen](const RGB& s, const RGB& blurred) noexcept -> RGB {
                if (sharpen > 0.0f) {
                    const RGB detail = rgbSub(s, blurred);
                    const float mag = std::sqrt(detail.r * detail.r + detail.g * detail.g + detail.b * detail.b);
                    const float mask = safeSmoothstep(0.002f, 0.012f, mag);
                    return clamp01Rgb(rgbAdd(s, rgbScale(detail, sharpen * 1.25f * mask)));
                }
                const float k = std::clamp(-sharpen, 0.0f, 1.0f);
                return clamp01Rgb(rgbLerp(s, blurred, k));
            });
        }

        const BrushGridKey grid = BrushGridKey::make(width, height, roiMap);
        const auto resolvedBrushes = readWPlane ? std::vector<ResolvedCpuBrushComponent>{}
            : prepareLayerBrushesCpu(layer, grid, thisLayerPointOffset);
        const bool readsColor = !readWPlane && layerReadsPixelColorCpu(layer);
        forEachRowRange(yStart, yEnd, [&](int y) {
            const float v = roiOffsetY + ((static_cast<float>(y) + 0.5f) / static_cast<float>(height)) * roiScaleY;
            const auto btRow = btV5Prep.active ? btV5Prep.prepareRow(y) : BasicToneV3Prepared::RowState{};
            RGB* baseRow = image.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
            const RGB* sRow = sWork.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
            uint16_t* wRow = wPlane ? (wPlane + static_cast<size_t>(y) * static_cast<size_t>(width)) : nullptr;
            const uint16_t* rRow = readWPlane ? (readWPlane + static_cast<size_t>(y) * static_cast<size_t>(width)) : nullptr;
            for (int x = xStart; x < xEnd; ++x) {
                const float u = roiOffsetX + ((static_cast<float>(x) + 0.5f) / static_cast<float>(width)) * roiScaleX;
                const RGB baseLin = baseRow[x];
                const float finalW = rRow ? (static_cast<float>(rRow[x]) * (1.0f / 65535.0f))
                    : evalLayerWeightCpu(layer, x, y, u, v, scaleX, scaleY, baseLin, readsColor, &image, &roiMap, anchorSlice, resolvedBrushes);
                if (wRow) wRow[x] = static_cast<uint16_t>(std::lround(std::clamp(finalW, 0.0f, 1.0f) * 65535.0f));
                if (finalW <= 1.0e-6f) continue;
                RGB expLin(baseLin.r * expMul * wbR, baseLin.g * expMul * wbG, baseLin.b * expMul * wbB);
                if (btV5Prep.active) expLin = btV5Prep.applyPixel(expLin, x, btRow);
                const RGB extS = extLinearToSrgb(expLin);
                const RGB hr(std::max(extS.r - 1.0f, 0.0f), std::max(extS.g - 1.0f, 0.0f), std::max(extS.b - 1.0f, 0.0f));
                const RGB nr = unbounded
                    ? RGB(std::min(extS.r, 0.0f), std::min(extS.g, 0.0f), std::min(extS.b, 0.0f))
                    : RGB(0.0f, 0.0f, 0.0f);
                const RGB sAdj = sRow[x];
                const RGB outExt(sAdj.r + hr.r * hrScale + nr.r,
                                 sAdj.g + hr.g * hrScale + nr.g,
                                 sAdj.b + hr.b * hrScale + nr.b);
                const RGB outLin = extSrgbToLinear(outExt);
                baseRow[x] = rgbLerp(baseLin, outLin, finalW);
            }
        });
    }
}

namespace {
void applyLocalMasksPostLookV5Impl(ImageData& image, const LocalMaskStackOptions& options,
    const DehazeAnalysis* da, TargetGamut contrastGamut, const SubRectMap& roiMap,
    const LocalMaskPreparedAnchors* precomputedAnchors, const LocalMaskSavedWeights* savedWeights,
    const TextureV5Field* texField = nullptr, const ClarityField* clarField = nullptr) {
    if (!options.valid() || image.width <= 0 || image.height <= 0 || image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) return;
    if ((da && (da->slope.empty() || da->width <= 0 || da->height <= 0)) || (texField && texField->empty()) || (clarField && clarField->empty())) return;
    const int width = image.width, height = image.height;
    const int sw = da ? da->width : (clarField ? clarField->width : 1), sh = da ? da->height : (clarField ? clarField->height : 1);
    float roiOx = 0.0f, roiOy = 0.0f, roiSx = 1.0f, roiSy = 1.0f, fw = 1.0f, fh = 1.0f;
    resolveSubRectParams(width, height, roiMap, roiOx, roiOy, roiSx, roiSy, fw, fh);
    const float refDim = std::max(fw, fh), scaleX = fw / std::max(refDim, 1.0f), scaleY = fh / std::max(refDim, 1.0f);
    PreparedBrushAnchorSlice anchorSlice{};
    if (precomputedAnchors && precomputedAnchors->valid() && !precomputedAnchors->rgbaLum.empty()) {
        anchorSlice.data = precomputedAnchors->rgbaLum.data(); anchorSlice.count = precomputedAnchors->rgbaLum.size() / 4u;
    }
    const bool hasWeights = savedWeights && !savedWeights->empty() && savedWeights->width == width && savedWeights->height == height;
    const BrushGridKey grid = BrushGridKey::make(width, height, roiMap);
    const bool hasRoi = roiMap.active(); const auto& srgbLut = simd::SrgbTransferLut::instance();
    size_t layerPointOffset = 0u, activeLayerIdx = 0u;
    for (const auto& layer : options.layers) {
        if (!layer.active()) continue;
        const int wSlot = (hasWeights && activeLayerIdx < savedWeights->layerSlot.size()) ? savedWeights->layerSlot[activeLayerIdx] : -1;
        ++activeLayerIdx; const size_t ptOff = layerPointOffset; layerPointOffset += layer.brushPointCount();
        const DehazeV5Params dp = da ? dehazeV5Params(layer.adjustments.dehaze) : DehazeV5Params{};
        const float texGain = texField ? textureV5Gain(layer.adjustments.texture) : 0.0f;
        const float clAmt = clarField ? layer.adjustments.clarity : 0.0f, clScaled = clarityV5Amount(clAmt);
        const BasicContrastV5Lut cv5Lut((!da && !texField && !clarField) ? layer.adjustments.contrast : 0.0f);
        int x0 = 0, y0 = 0, x1 = width, y1 = height;
        if (!(da ? dp.active : (texField ? (texGain != 0.0f) : (clarField ? (clScaled != 0.0f) : cv5Lut.active))) ||
            !resolveLayerPixelBounds(layer, width, height, fw, fh, roiOx, roiOy, roiSx, roiSy, x0, y0, x1, y1)) continue;
        const uint16_t* wPlane = (wSlot >= 0) ? savedWeights->plane(wSlot) : nullptr;
        const auto brushes = wPlane ? std::vector<ResolvedCpuBrushComponent>{} : prepareLayerBrushesCpu(layer, grid, ptOff);
        const bool readsColor = !wPlane && layerReadsPixelColorCpu(layer);
        forEachRowRange(y0, y1, [&](int y) {
            const float v = roiOy + ((static_cast<float>(y) + 0.5f) / static_cast<float>(height)) * roiSy;
            const float ay = (da || clarField) ? std::clamp(hasRoi ? float(roiMap.sourceY0 + (double(y) + 0.5) * roiMap.sourceSpanY / height) * sh / roiMap.fullHeight - 0.5f : (y + 0.5f) * sh / height - 0.5f, 0.0f, float(sh - 1)) : 0.0f;
            const int iy0 = static_cast<int>(ay), iy1 = std::min(iy0 + 1, sh - 1);
            const float dy = ay - iy0, omdy = 1.0f - dy;
            const float *sR0 = da ? da->slope.data() + size_t(iy0) * sw : (clarField ? clarField->medium.data() + size_t(iy0) * sw : nullptr);
            const float *sR1 = da ? da->slope.data() + size_t(iy1) * sw : (clarField ? clarField->medium.data() + size_t(iy1) * sw : nullptr);
            const float *iR0 = da ? da->intercept.data() + size_t(iy0) * sw : (clarField ? clarField->residual.data() + size_t(iy0) * sw : nullptr);
            const float *iR1 = da ? da->intercept.data() + size_t(iy1) * sw : (clarField ? clarField->residual.data() + size_t(iy1) * sw : nullptr);
            const float *mR0 = clarField ? clarField->negBlur.data() + size_t(iy0) * sw : nullptr, *mR1 = clarField ? clarField->negBlur.data() + size_t(iy1) * sw : nullptr;
            RGB* row = image.pixels.data() + size_t(y) * width;
            const uint16_t* wRow = wPlane ? (wPlane + size_t(y) * width) : nullptr;
            for (int x = x0; x < x1; ++x) {
                const float u = roiOx + ((static_cast<float>(x) + 0.5f) / static_cast<float>(width)) * roiSx;
                const float w = wRow ? (static_cast<float>(wRow[x]) * (1.0f / 65535.0f))
                    : evalLayerWeightCpu(layer, x, y, u, v, scaleX, scaleY, row[x], readsColor, &image, &roiMap, anchorSlice, brushes, true);
                if (w <= 1.0e-6f) continue;
                const RGB enc = row[x]; RGB dst = enc;
                if (da || clarField) {
                    const float ax = std::clamp(hasRoi ? float(roiMap.sourceX0 + (double(x) + 0.5) * roiMap.sourceSpanX / width) * sw / roiMap.fullWidth - 0.5f : (x + 0.5f) * sw / width - 0.5f, 0.0f, float(sw - 1));
                    const int ix0 = static_cast<int>(ax), ix1 = std::min(ix0 + 1, sw - 1); const float dx = ax - ix0, omdx = 1.0f - dx;
                    const float v0 = omdy * (omdx * sR0[ix0] + dx * sR0[ix1]) + dy * (omdx * sR1[ix0] + dx * sR1[ix1]);
                    const float v1 = omdy * (omdx * iR0[ix0] + dx * iR0[ix1]) + dy * (omdx * iR1[ix0] + dx * iR1[ix1]);
                    if (da) dst = applyDehazeV5Pixel(enc, v0, v1, da->airlight, dp, da->targetGamut);
                    else dst = applyClarityV5Pixel(enc, v0, v1, omdy * (omdx * mR0[ix0] + dx * mR0[ix1]) + dy * (omdx * mR1[ix0] + dx * mR1[ix1]), clAmt, clScaled, clarField->targetGamut);
                } else if (texField) {
                    const float fx = std::clamp((float(texField->originX + x) + 0.5f) / float(texField->s) - 0.5f - float(texField->gx0), 0.0f, float(texField->gridW - 1));
                    const float fy = std::clamp((float(texField->originY + y) + 0.5f) / float(texField->s) - 0.5f - float(texField->gy0), 0.0f, float(texField->gridH - 1));
                    const int tx0 = static_cast<int>(fx), ty0 = static_cast<int>(fy), tx1 = std::min(tx0 + 1, texField->gridW - 1), ty1 = std::min(ty0 + 1, texField->gridH - 1);
                    const float dtx = fx - float(tx0), dty = fy - float(ty0), w00 = (1.f - dtx) * (1.f - dty), w10 = dtx * (1.f - dty), w01 = (1.f - dtx) * dty, w11 = dtx * dty;
                    const size_t st5 = size_t(texField->gridW) * 5u;
                    const float *p00 = texField->ab.data() + size_t(ty0) * st5 + size_t(tx0) * 5u, *p10 = texField->ab.data() + size_t(ty0) * st5 + size_t(tx1) * 5u;
                    const float *p01 = texField->ab.data() + size_t(ty1) * st5 + size_t(tx0) * 5u, *p11 = texField->ab.data() + size_t(ty1) * st5 + size_t(tx1) * 5u;
                    dst = applyTextureV5Pixel(enc, p00[0]*w00+p10[0]*w10+p01[0]*w01+p11[0]*w11, p00[1]*w00+p10[1]*w10+p01[1]*w01+p11[1]*w11, p00[2]*w00+p10[2]*w10+p01[2]*w01+p11[2]*w11, p00[3]*w00+p10[3]*w10+p01[3]*w01+p11[3]*w11, p00[4]*w00+p10[4]*w10+p01[4]*w01+p11[4]*w11, texGain, texField->targetGamut);
                } else dst = cv5Lut.applyColor(enc, srgbLut, contrastGamut);
                row[x] = (w >= 1.0f - 1.0e-6f) ? dst : rgbLerp(enc, dst, w);
            }
        });
    }
}
}
void applyLocalMasksPostLookDehazeV5(ImageData& image, const LocalMaskStackOptions& options, const DehazeAnalysis& da, const SubRectMap& roiMap, const LocalMaskPreparedAnchors* precomputedAnchors, const LocalMaskSavedWeights* savedWeights) { applyLocalMasksPostLookV5Impl(image, options, &da, da.targetGamut, roiMap, precomputedAnchors, savedWeights); }
void applyLocalMasksPostLookContrastV5(ImageData& image, const LocalMaskStackOptions& options, TargetGamut targetGamut, const SubRectMap& roiMap, const LocalMaskPreparedAnchors* precomputedAnchors, const LocalMaskSavedWeights* savedWeights) { applyLocalMasksPostLookV5Impl(image, options, nullptr, targetGamut, roiMap, precomputedAnchors, savedWeights); }
void applyLocalMasksPostLookClarityV5(ImageData& image, const LocalMaskStackOptions& options, const ClarityField& cf, const SubRectMap& roiMap, const LocalMaskPreparedAnchors* precomputedAnchors, const LocalMaskSavedWeights* savedWeights) { applyLocalMasksPostLookV5Impl(image, options, nullptr, cf.targetGamut, roiMap, precomputedAnchors, savedWeights, nullptr, &cf); }
void applyLocalMasksPostLookTextureV5(ImageData& image, const LocalMaskStackOptions& options, int origWidth, int origHeight, TargetGamut targetGamut, const SubRectMap& roiMap, const LocalMaskPreparedAnchors* precomputedAnchors, const LocalMaskSavedWeights* savedWeights, TextureV5Field* cache) {
    TextureV5Field scratch;
    const auto& field = resolveTextureV5Field(image, cache, origWidth, origHeight, roiMap, targetGamut, scratch);
    if (!field.empty()) applyLocalMasksPostLookV5Impl(image, options, nullptr, targetGamut, roiMap, precomputedAnchors, savedWeights, &field);
}

void applyLocalMasks(ImageData& image, const LocalMaskStackOptions& options, bool unbounded, bool basicV5,
                     const BasicToneV3Field* basicField, bool displayInput) {
    applyLocalMasks(image, options, SubRectMap{}, nullptr, unbounded, basicV5, basicField, displayInput);
}

bool evaluateLocalMaskOverlayWeights(const ImageData& stage4Image, const LocalMaskStackOptions& options,
    int32_t layerIndex, const char* layerId, const SubRectMap& roiMap,
    const LocalMaskPreparedAnchors* precomputedAnchors, std::vector<float>& outWeights) {
    if (!options.valid() || stage4Image.width <= 0 || stage4Image.height <= 0 ||
        stage4Image.pixels.size() != static_cast<size_t>(stage4Image.width) * static_cast<size_t>(stage4Image.height)) return false;

    std::vector<size_t> selectedIndices;
    if (layerId != nullptr && *layerId != '\0') {
        const std::string targetId(layerId);
        for (size_t i = 0; i < options.layers.size(); ++i) {
            if (options.layers[i].id == targetId) { selectedIndices.push_back(i); break; }
        }
        if (selectedIndices.empty()) return false;
    } else if (layerIndex == -1) {
        for (size_t i = 0; i < options.layers.size(); ++i) {
            if (options.layers[i].maskActive()) selectedIndices.push_back(i);
        }
    } else {
        if (layerIndex < 0 || static_cast<size_t>(layerIndex) >= options.layers.size()) return false;
        selectedIndices.push_back(static_cast<size_t>(layerIndex));
    }

    const int width = stage4Image.width, height = stage4Image.height;
    outWeights.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0.0f);
    if (selectedIndices.empty()) return true;

    float roiOffsetX = 0.0f, roiOffsetY = 0.0f, roiScaleX = 1.0f, roiScaleY = 1.0f, fullWorkW = 1.0f, fullWorkH = 1.0f;
    resolveSubRectParams(width, height, roiMap, roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, fullWorkW, fullWorkH);
    const float refDim = std::max(fullWorkW, fullWorkH);
    const float scaleX = fullWorkW / std::max(refDim, 1.0f), scaleY = fullWorkH / std::max(refDim, 1.0f);

    const bool matchAllMaskActive = (precomputedAnchors != nullptr && precomputedAnchors->includesInactiveAdjustments);
    std::vector<size_t> activePointOffsets(options.layers.size(), 0u);
    std::vector<bool> layerMatchesPrecomputed(options.layers.size(), false);
    size_t runningOffset = 0u;
    for (size_t i = 0; i < options.layers.size(); ++i) {
        const bool included = matchAllMaskActive ? options.layers[i].maskActive() : options.layers[i].active();
        if (!included) continue;
        activePointOffsets[i] = runningOffset;
        layerMatchesPrecomputed[i] = true;
        for (const auto& comp : options.layers[i].components) {
            if (!comp.enabled || comp.opacity <= 0.0f || comp.kind != MaskComponentKind::Brush) continue;
            for (const auto& st : comp.brush.strokes) {
                runningOffset += st.points.size();
            }
        }
    }

    PreparedBrushAnchorSlice globalAnchorSlice{};
    if (precomputedAnchors != nullptr && precomputedAnchors->valid() && !precomputedAnchors->rgbaLum.empty()) {
        globalAnchorSlice.data = precomputedAnchors->rgbaLum.data();
        globalAnchorSlice.count = precomputedAnchors->rgbaLum.size() / 4u;
    }

    const BrushGridKey grid = BrushGridKey::make(width, height, roiMap);
    for (size_t idx : selectedIndices) {
        const auto& layer = options.layers[idx];
        if (!layer.maskActive()) continue;
        const bool usePrecomputed = (globalAnchorSlice.data != nullptr) && layerMatchesPrecomputed[idx];
        const PreparedBrushAnchorSlice emptySlice{};
        const PreparedBrushAnchorSlice& slice = usePrecomputed ? globalAnchorSlice : emptySlice;
        const size_t ptOff = usePrecomputed ? activePointOffsets[idx] : 0u;
        const auto resolvedBrushes = prepareLayerBrushesCpu(layer, grid, ptOff);
        const bool readsColor = layerReadsPixelColorCpu(layer);

        int xStart = 0, yStart = 0, xEnd = width, yEnd = height;
        if (!resolveLayerPixelBounds(layer, width, height, fullWorkW, fullWorkH,
                                     roiOffsetX, roiOffsetY, roiScaleX, roiScaleY,
                                     xStart, yStart, xEnd, yEnd)) continue;

        forEachRowRange(yStart, yEnd, [&](int y) {
            const float v = roiOffsetY + ((static_cast<float>(y) + 0.5f) / static_cast<float>(height)) * roiScaleY;
            const RGB* imgRow = stage4Image.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
            float* wRow = outWeights.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
            for (int x = xStart; x < xEnd; ++x) {
                const float u = roiOffsetX + ((static_cast<float>(x) + 0.5f) / static_cast<float>(width)) * roiScaleX;
                const float wLayer = evalLayerWeightCpu(
                    layer, x, y, u, v, scaleX, scaleY, imgRow[x], readsColor,
                    &stage4Image, &roiMap, slice, resolvedBrushes);
                if (selectedIndices.size() == 1u) {
                    wRow[x] = wLayer;
                } else {
                    wRow[x] = 1.0f - (1.0f - wRow[x]) * (1.0f - wLayer);
                }
            }
        });
    }
    return true;
}

}
