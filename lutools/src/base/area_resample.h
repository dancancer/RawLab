#pragma once

#include "base/parallel_pixels.h"
#include "sony2fuji/common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace sony2fuji {

// Single-source continuous pixel-edge-aligned 1D area-overlap span for downscaling (dstLen < srcLen).
// Output pixel `outIdx` covers [outIdx * sx, (outIdx + 1) * sx] where sx = srcLen / dstLen.
// Overlap weight of source pixel i in [begin, end) is min(right, i + 1) - max(left, i):
//   - i == begin:          wFirst
//   - begin < i < end - 1: 1.0
//   - i == end - 1:        wLast (when end - begin > 1)
// Shared by BasicV5 image resize and photo_clarity_v5 small-grid downsampling.
struct AreaSpan1D {
    int begin = 0;
    int end = 1;
    float wFirst = 1.0f;
    float wLast = 0.0f;
    float invSum = 1.0f;
};

inline AreaSpan1D computeAreaSpan1D(int outIdx, int srcLen, int dstLen) noexcept {
    AreaSpan1D s{};
    if (srcLen <= 0 || dstLen <= 0) return s;
    const double scale = double(srcLen) / double(dstLen);
    const double left = double(outIdx) * scale;
    const double right = (outIdx + 1 == dstLen) ? double(srcLen) : std::min(double(srcLen), double(outIdx + 1) * scale);
    const int i0 = std::clamp(static_cast<int>(std::floor(left)), 0, srcLen - 1);
    const int i1 = std::clamp(static_cast<int>(std::ceil(right)), i0 + 1, srcLen);
    s.begin = i0;
    s.end = i1;
    if (i1 - i0 == 1) {
        s.wFirst = 1.0f;
        s.wLast = 0.0f;
        s.invSum = 1.0f;
    } else {
        const double wf = std::max(0.0, std::min(right, double(i0 + 1)) - left);
        const double wl = std::max(0.0, right - double(i1 - 1));
        const double mid = double(i1 - i0 - 2);
        const double total = wf + mid + wl;
        s.wFirst = static_cast<float>(wf);
        s.wLast = static_cast<float>(wl);
        s.invSum = total > 0.0 ? static_cast<float>(1.0 / total) : 0.0f;
    }
    return s;
}

// Minimum extra source rows required per output band when downscaling via continuous area average.
inline uint32_t areaResizeBandHaloRows(uint32_t srcHeight, uint32_t dstHeight) noexcept {
    if (dstHeight == 0u || srcHeight <= dstHeight) return 2u;
    return std::max<uint32_t>(2u, (srcHeight + dstHeight - 1u) / dstHeight + 1u);
}

// Inclusive [first, last] source row range covering output rows [row, row + rows) under continuous area downscale.
inline std::pair<uint32_t, uint32_t> areaResizeSourceRowRange(
    uint32_t row, uint32_t rows, uint32_t srcHeight, uint32_t dstHeight, uint32_t halo = 0u
) noexcept {
    if (srcHeight == 0u || dstHeight == 0u || rows == 0u) return {0u, 0u};
    const uint32_t firstRaw = static_cast<uint32_t>((uint64_t(row) * srcHeight) / dstHeight);
    const uint32_t endRaw = static_cast<uint32_t>((uint64_t(row + rows) * srcHeight + dstHeight - 1u) / dstHeight);
    const uint32_t padBefore = 1u + halo;
    const uint32_t first = firstRaw > padBefore ? firstRaw - padBefore : 0u;
    const uint32_t last = std::min<uint32_t>(srcHeight - 1u, endRaw + halo);
    return {first, last};
}

namespace area_resample_detail {

struct BilinearTap1D {
    int i0 = 0;
    int i1 = 0;
    float t = 0.0f;
};

inline void buildBilinearTaps1D(int srcLen, int dstLen, std::vector<BilinearTap1D>& out) {
    out.resize(static_cast<size_t>(dstLen));
    const double maxPos = double(srcLen - 1);
    const double scale = dstLen == 1 ? 0.0 : maxPos / double(dstLen - 1);
    for (int i = 0; i < dstLen; ++i) {
        const double p = std::clamp(double(i) * scale, 0.0, maxPos);
        const int i0 = std::clamp(static_cast<int>(std::floor(p)), 0, srcLen - 1);
        const int i1 = i0 < srcLen - 1 ? i0 + 1 : srcLen - 1;
        out[size_t(i)] = {i0, i1, static_cast<float>(p - double(i0))};
    }
}

inline void evalHorizRow(
    const RGB* srcRow, int srcW, int dstW, bool shrinkX,
    const std::vector<AreaSpan1D>& xSpans, const std::vector<BilinearTap1D>& xTaps, RGB* dst
) noexcept {
    if (shrinkX) {
        const AreaSpan1D* const xs = xSpans.data();
        for (int x = 0; x < dstW; ++x) {
            const AreaSpan1D& sp = xs[x];
            if (sp.end - sp.begin == 1) {
                dst[x] = srcRow[sp.begin];
            } else {
                const RGB& p0 = srcRow[sp.begin];
                float rr = p0.r * sp.wFirst, gg = p0.g * sp.wFirst, bb = p0.b * sp.wFirst;
                for (int ix = sp.begin + 1; ix < sp.end - 1; ++ix) {
                    const RGB& p = srcRow[ix];
                    rr += p.r; gg += p.g; bb += p.b;
                }
                const RGB& pl = srcRow[sp.end - 1];
                rr += pl.r * sp.wLast; gg += pl.g * sp.wLast; bb += pl.b * sp.wLast;
                dst[x] = {rr * sp.invSum, gg * sp.invSum, bb * sp.invSum};
            }
        }
    } else if (dstW == srcW) {
        std::memcpy(dst, srcRow, static_cast<size_t>(dstW) * sizeof(RGB));
    } else {
        const BilinearTap1D* const xt = xTaps.data();
        for (int x = 0; x < dstW; ++x) {
            const BilinearTap1D& tp = xt[x];
            const RGB& a = srcRow[tp.i0];
            const RGB& b = srcRow[tp.i1];
            dst[x] = {a.r + (b.r - a.r) * tp.t, a.g + (b.g - a.g) * tp.t, a.b + (b.b - a.b) * tp.t};
        }
    }
}

} // namespace area_resample_detail

// Fast row-streaming separable BasicV5 resizer:
//   - Shrink axis (dst < src): continuous pixel-edge-aligned area average via computeAreaSpan1D.
//   - Equal axis (dst == src): exact 1:1 copy.
//   - Upscale axis (dst > src): existing corner-aligned bilinear.
inline ImageData resizeAreaOrBilinearCpu(
    const RGB* srcPixels, int srcW, int srcH, uint32_t targetWidth, uint32_t targetHeight
) {
    ImageData output(static_cast<int>(targetWidth), static_cast<int>(targetHeight));
    if (!srcPixels || srcW <= 0 || srcH <= 0 || output.width <= 0 || output.height <= 0) return output;
    const int dstW = output.width, dstH = output.height;
    if (dstW == srcW && dstH == srcH) {
        std::memcpy(output.pixels.data(), srcPixels, size_t(srcW) * size_t(srcH) * sizeof(RGB));
        return output;
    }

    const bool shrinkX = dstW < srcW, shrinkY = dstH < srcH;
    std::vector<AreaSpan1D> xSpans, ySpans;
    std::vector<area_resample_detail::BilinearTap1D> xTaps, yTaps;
    if (shrinkX) {
        xSpans.resize(static_cast<size_t>(dstW));
        for (int x = 0; x < dstW; ++x) xSpans[size_t(x)] = computeAreaSpan1D(x, srcW, dstW);
    } else if (dstW > srcW) {
        area_resample_detail::buildBilinearTaps1D(srcW, dstW, xTaps);
    }
    if (shrinkY) {
        ySpans.resize(static_cast<size_t>(dstH));
        for (int y = 0; y < dstH; ++y) ySpans[size_t(y)] = computeAreaSpan1D(y, srcH, dstH);
    } else if (dstH > srcH) {
        area_resample_detail::buildBilinearTaps1D(srcH, dstH, yTaps);
    }

    const size_t srcStride = static_cast<size_t>(srcW), dstStride = static_cast<size_t>(dstW);
    parallelRowRanges(dstH, dstW, [&](int firstRow, int lastRow) {
        std::vector<RGB> rowBuf(dstStride), rowBuf2((!shrinkY && dstH > srcH) ? dstStride : 0u);
        int cachedY = -1;
        auto loadCached = [&](int sy) -> const RGB* {
            if (sy != cachedY) {
                area_resample_detail::evalHorizRow(srcPixels + size_t(sy) * srcStride, srcW, dstW, shrinkX, xSpans, xTaps, rowBuf.data());
                cachedY = sy;
            }
            return rowBuf.data();
        };
        for (int y = firstRow; y < lastRow; ++y) {
            RGB* const outRow = output.pixels.data() + size_t(y) * dstStride;
            if (shrinkY) {
                const AreaSpan1D& ys = ySpans[size_t(y)];
                const RGB* const r0 = loadCached(ys.begin);
                if (ys.end - ys.begin == 1) {
                    std::memcpy(outRow, r0, dstStride * sizeof(RGB));
                    continue;
                }
                const float wf = ys.wFirst;
                for (int x = 0; x < dstW; ++x) outRow[x] = {r0[x].r * wf, r0[x].g * wf, r0[x].b * wf};
                for (int iy = ys.begin + 1; iy < ys.end - 1; ++iy) {
                    const RGB* const rm = loadCached(iy);
                    for (int x = 0; x < dstW; ++x) { outRow[x].r += rm[x].r; outRow[x].g += rm[x].g; outRow[x].b += rm[x].b; }
                }
                const RGB* const rl = loadCached(ys.end - 1);
                const float wl = ys.wLast, inv = ys.invSum;
                for (int x = 0; x < dstW; ++x) {
                    outRow[x].r = (outRow[x].r + rl[x].r * wl) * inv;
                    outRow[x].g = (outRow[x].g + rl[x].g * wl) * inv;
                    outRow[x].b = (outRow[x].b + rl[x].b * wl) * inv;
                }
            } else if (dstH == srcH) {
                std::memcpy(outRow, loadCached(y), dstStride * sizeof(RGB));
            } else {
                const auto& yt = yTaps[size_t(y)];
                const RGB* const r0 = loadCached(yt.i0);
                if (yt.i0 == yt.i1 || yt.t == 0.0f) {
                    std::memcpy(outRow, r0, dstStride * sizeof(RGB));
                } else {
                    area_resample_detail::evalHorizRow(srcPixels + size_t(yt.i1) * srcStride, srcW, dstW, shrinkX, xSpans, xTaps, rowBuf2.data());
                    const float ty = yt.t;
                    for (int x = 0; x < dstW; ++x) {
                        outRow[x] = {r0[x].r + (rowBuf2[size_t(x)].r - r0[x].r) * ty,
                                     r0[x].g + (rowBuf2[size_t(x)].g - r0[x].g) * ty,
                                     r0[x].b + (rowBuf2[size_t(x)].b - r0[x].b) * ty};
                    }
                }
            }
        }
    });
    return output;
}

}
