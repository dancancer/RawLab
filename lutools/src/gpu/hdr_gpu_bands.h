#pragma once

#include "core/processing_cancellation.h"
#include "gpu/hdr_gpu.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace sony2fuji::hdr::detail {

inline constexpr size_t kHdrBandBytes = size_t(16u) << 20;

inline size_t parseHdrBudgetEnv(const char* envName, size_t defaultBudget, size_t maxBudget) noexcept {
    const size_t safeMax = std::max<size_t>(size_t(4096u), maxBudget);
    if (envName) {
        if (const char* env = std::getenv(envName)) {
            char* end = nullptr;
            const unsigned long long val = std::strtoull(env, &end, 10);
            if (end && end != env && val > 0ull) {
                return std::clamp<size_t>(static_cast<size_t>(val), size_t(4096u), safeMax);
            }
        }
    }
    return std::min<size_t>(defaultBudget, safeMax);
}

inline uint32_t bandRowsForBudget(size_t rowBytes, size_t bandBytes, uint32_t totalRows) noexcept {
    if (totalRows == 0u) return 0u;
    const size_t safeRow = std::max<size_t>(rowBytes, 1u);
    const size_t maxRows = std::max<size_t>(1u, bandBytes / safeRow);
    return static_cast<uint32_t>(std::min<size_t>(totalRows, maxRows));
}

inline double computeVeilFromFloats(const float* data, size_t count) {
    if (!data || count == 0u) return 0.0;
    std::vector<double> samples(data, data + count);
    const size_t idx = (samples.size() - 1u) / 10u;
    std::nth_element(samples.begin(), samples.begin() + idx, samples.end());
    return samples[idx];
}

inline float computeVeilHost(const RGB* pixels, int width, int height) {
    const uint32_t w = static_cast<uint32_t>(std::max(0, width));
    const uint32_t h = static_cast<uint32_t>(std::max(0, height));
    if (w == 0u || h == 0u) return 0.0f;
    const uint32_t step = std::max<uint32_t>(1u, (std::max(w, h) + 127u) / 128u);
    const uint32_t sw = std::max<uint32_t>(1u, (w + step - 1u) / step);
    const uint32_t sh = std::max<uint32_t>(1u, (h + step - 1u) / step);
    std::vector<float> samples;
    samples.reserve(static_cast<size_t>(sw) * sh);
    for (uint32_t gy = 0u; gy < sh; ++gy) {
        const uint32_t sy = std::min(h - 1u, gy * step);
        for (uint32_t gx = 0u; gx < sw; ++gx) {
            const uint32_t sx = std::min(w - 1u, gx * step);
            const RGB& p = pixels[static_cast<size_t>(sy) * w + sx];
            const float lum = 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
            samples.push_back(std::clamp(lum, 0.0f, 0.3f));
        }
    }
    return static_cast<float>(computeVeilFromFloats(samples.data(), samples.size()));
}

inline float evalGeomSourceY(const HdrGeomGpuParams& gp, uint32_t dx, uint32_t dy) noexcept {
    const float fx = gp.crop[0] + static_cast<float>(dx) - (gp.crop[2] - 1.0f) * 0.5f;
    const float fy = gp.crop[1] + static_cast<float>(dy) - (gp.crop[3] - 1.0f) * 0.5f;
    const float rx = gp.coeffs[0] * fx + gp.coeffs[1] * fy;
    const float ry = -gp.coeffs[1] * fx + gp.coeffs[0] * fy;
    const float rotW = gp.canvas[1];
    const float rotH = gp.canvas[2];
    const float denom = 1.0f + 0.25f * gp.coeffs[2] * (2.0f * rx / rotW) + 0.25f * gp.coeffs[3] * (2.0f * ry / rotH);
    float px = (rotW - 1.0f) * 0.5f + rx / denom;
    float py = (rotH - 1.0f) * 0.5f + ry / denom;
    if (gp.xform[1] != 0u) px = (rotW - 1.0f) - px;
    if (gp.xform[2] != 0u) py = (rotH - 1.0f) - py;
    const uint32_t qt = gp.xform[0] & 3u;
    float sy = py;
    if (qt == 1u) sy = (static_cast<float>(gp.dims[1]) - 1.0f) - px;
    else if (qt == 2u) sy = (static_cast<float>(gp.dims[1]) - 1.0f) - py;
    else if (qt == 3u) sy = px;
    return std::clamp(sy, 0.0f, static_cast<float>(std::max<uint32_t>(1u, gp.dims[1]) - 1u));
}

inline void hdrGeomBandSourceRange(
    const HdrGeomGpuParams& gp, uint32_t y0, uint32_t rows, uint32_t& outFirst, uint32_t& outLast) noexcept {
    const uint32_t srcH = gp.dims[1];
    const uint32_t dstW = gp.dims[2];
    if (srcH == 0u || dstW == 0u || rows == 0u) {
        outFirst = 0u;
        outLast = 0u;
        return;
    }
    float minSy = static_cast<float>(srcH - 1u);
    float maxSy = 0.0f;
    const uint32_t sampleRows[3]{y0, y0 + rows / 2u, y0 + rows - 1u};
    for (uint32_t sr : sampleRows) {
        for (uint32_t dx = 0u; dx < dstW; ++dx) {
            const float sy = evalGeomSourceY(gp, dx, sr);
            minSy = std::min(minSy, sy);
            maxSy = std::max(maxSy, sy);
        }
    }
    const int f = std::max(0, static_cast<int>(std::floor(minSy)) - 1);
    const int l = std::min(static_cast<int>(srcH) - 1, static_cast<int>(std::ceil(maxSy)) + 1);
    outFirst = static_cast<uint32_t>(f);
    outLast = static_cast<uint32_t>(std::max(f, l));
}

inline void hdrResampleVBandSourceRange(
    uint32_t srcH, uint32_t dstH, uint32_t y0, uint32_t rows, uint32_t& outFirst, uint32_t& outLast) noexcept {
    if (srcH == 0u || dstH == 0u || rows == 0u) {
        outFirst = 0u;
        outLast = 0u;
        return;
    }
    if (dstH == srcH) {
        outFirst = y0;
        outLast = y0 + rows - 1u;
        return;
    }
    int f = 0;
    int l = static_cast<int>(srcH) - 1;
    if (dstH < srcH) {
        const float scale = static_cast<float>(srcH) / static_cast<float>(dstH);
        f = static_cast<int>(std::floor(static_cast<float>(y0) * scale)) - 1;
        l = static_cast<int>(std::ceil(static_cast<float>(y0 + rows) * scale));
    } else {
        const float pos0 = (dstH == 1u || srcH == 1u)
            ? (0.5f * static_cast<float>(static_cast<int>(srcH) - 1))
            : (static_cast<float>(y0) * static_cast<float>(srcH - 1u) / static_cast<float>(dstH - 1u));
        const float pos1 = (dstH == 1u || srcH == 1u)
            ? (0.5f * static_cast<float>(static_cast<int>(srcH) - 1))
            : (static_cast<float>(y0 + rows - 1u) * static_cast<float>(srcH - 1u) / static_cast<float>(dstH - 1u));
        f = static_cast<int>(std::floor(pos0)) - 1;
        l = static_cast<int>(std::floor(pos1)) + 2;
    }
    outFirst = static_cast<uint32_t>(std::clamp(f, 0, static_cast<int>(srcH) - 1));
    outLast = static_cast<uint32_t>(std::clamp(l, static_cast<int>(outFirst), static_cast<int>(srcH) - 1));
}

inline void hdrGatherIntGeomBand(
    const ImageData& srcPlane, const HdrEditGpuParams& ep, uint32_t y0, uint32_t rows, std::vector<RGB>& out) {
    const uint32_t srcW = ep.dims[0];
    const uint32_t srcH = ep.dims[1];
    const uint32_t editW = ep.dims[2];
    const uint32_t cropX = ep.meta[3];
    const uint32_t cropY = ep.geom[0];
    const uint32_t qt = ep.geom[1] & 3u;
    const bool flipH = ep.geom[2] != 0u;
    const bool flipV = ep.geom[3] != 0u;
    const uint32_t rotW = (qt & 1u) ? srcH : srcW;
    const uint32_t rotH = (qt & 1u) ? srcW : srcH;

    out.resize(static_cast<size_t>(rows) * editW);
    for (uint32_t ly = 0u; ly < rows; ++ly) {
        const uint32_t dy = y0 + ly;
        for (uint32_t dx = 0u; dx < editW; ++dx) {
            uint32_t cx = dx + cropX;
            uint32_t cy = dy + cropY;
            if (flipH) cx = (rotW - 1u) - cx;
            if (flipV) cy = (rotH - 1u) - cy;
            uint32_t sx = cx, sy = cy;
            if (qt == 1u) { sx = cy; sy = (srcH - 1u) - cx; }
            else if (qt == 2u) { sx = (srcW - 1u) - cx; sy = (srcH - 1u) - cy; }
            else if (qt == 3u) { sx = (srcW - 1u) - cy; sy = cx; }
            out[static_cast<size_t>(ly) * editW + dx] = srcPlane.pixels[static_cast<size_t>(sy) * srcW + sx];
        }
    }
}

// Unified HDR GPU budget and banding admission shared across D3D11, GLES, and Metal (#907).
struct HdrBandBudget {
    size_t residentBudgetBytes = kHdrBandBytes;
    size_t maxBufferBytes = kHdrBandBytes;
    size_t bandBytes = kHdrBandBytes;
};

inline HdrBandBudget makeHdrBandBudget(size_t residentBudgetBytes, size_t maxBufferBytes) noexcept {
    const size_t safeResident = residentBudgetBytes > 0u ? residentBudgetBytes : kHdrBandBytes;
    const size_t safeMaxBuf = maxBufferBytes > 0u ? maxBufferBytes : safeResident;
    const size_t bandBytes = std::max<size_t>(
        size_t(1u), std::min<size_t>(kHdrBandBytes, std::min<size_t>(safeResident, safeMaxBuf)));
    return HdrBandBudget{safeResident, safeMaxBuf, bandBytes};
}

inline bool hdrShouldBand(
    uint64_t totalResidentBytes, uint64_t largestBufferBytes, const HdrBandBudget& budget) noexcept {
    return totalResidentBytes > static_cast<uint64_t>(budget.residentBudgetBytes) ||
           largestBufferBytes > static_cast<uint64_t>(budget.maxBufferBytes);
}

inline bool hdrShouldBandPlanePipeline(
    const HdrGpuRenderPlan& plan, size_t workGroupSize, const HdrBandBudget& budget) noexcept {
    const uint64_t srcCount = static_cast<uint64_t>(std::max(0, plan.srcWidth)) *
                              static_cast<uint64_t>(std::max(0, plan.srcHeight));
    const uint64_t editCount = static_cast<uint64_t>(std::max(0, plan.editWidth)) *
                               static_cast<uint64_t>(std::max(0, plan.editHeight));
    const uint64_t geomCount = static_cast<uint64_t>(std::max(0, plan.geomWidth)) *
                               static_cast<uint64_t>(std::max(0, plan.geomHeight));
    const uint64_t resampHCount = static_cast<uint64_t>(std::max(0, plan.outWidth)) *
                                  static_cast<uint64_t>(std::max(0, plan.geomHeight));
    const uint64_t outCount = static_cast<uint64_t>(std::max(0, plan.outWidth)) *
                              static_cast<uint64_t>(std::max(0, plan.outHeight));
    const uint64_t maxPixels = std::max({srcCount, editCount, geomCount, resampHCount, outCount, uint64_t(1)});
    const bool doResampleH = plan.needsResize && (plan.outWidth != plan.geomWidth);
    const bool doResampleV = plan.needsResize && (plan.outHeight != plan.geomHeight);
    const bool needsLaterStages = plan.hasNonIntegerGeometry || doResampleH || doResampleV ||
        plan.hasDetail || plan.hasEffects || plan.hasOutputSharpening;
    const uint64_t srcBytes = srcCount * sizeof(RGB);
    const uint64_t workBytes = maxPixels * sizeof(RGB);
    const uint64_t stopsBytes = plan.hasDetail ? (outCount * sizeof(float)) : 0u;
    const uint64_t safeWg = std::max<uint64_t>(1u, static_cast<uint64_t>(workGroupSize));
    const uint64_t peakBytes = std::max<uint64_t>(1u, (editCount + safeWg - 1u) / safeWg) * sizeof(float);
    const uint64_t totalBytes = srcBytes + workBytes * (needsLaterStages ? 2u : 1u) + stopsBytes;
    const uint64_t largestBytes = std::max({srcBytes, workBytes, stopsBytes, peakBytes});
    return hdrShouldBand(totalBytes, largestBytes, budget);
}

inline bool hdrShouldBandDetail(uint32_t width, uint32_t height, const HdrBandBudget& budget) noexcept {
    const uint64_t count = static_cast<uint64_t>(width) * height;
    const uint64_t rgbBytes = count * sizeof(RGB);
    const uint64_t f1Bytes = count * sizeof(float);
    return hdrShouldBand(rgbBytes * 2u + f1Bytes, std::max(rgbBytes, f1Bytes), budget);
}

inline bool hdrShouldBandOutputSharpen(uint32_t width, uint32_t height, const HdrBandBudget& budget) noexcept {
    const uint64_t rgbBytes = static_cast<uint64_t>(width) * height * sizeof(RGB);
    return hdrShouldBand(rgbBytes * 2u, rgbBytes, budget);
}

inline bool hdrShouldBandAnalyze(
    uint32_t width, uint32_t height, size_t workGroupSize, const HdrBandBudget& budget) noexcept {
    const uint64_t count = static_cast<uint64_t>(width) * height;
    const uint64_t rgbBytes = count * sizeof(RGB);
    const uint64_t safeWg = std::max<uint64_t>(1u, static_cast<uint64_t>(workGroupSize));
    const uint64_t peakBytes = std::max<uint64_t>(1u, (count + safeWg - 1u) / safeWg) * sizeof(float);
    return hdrShouldBand(rgbBytes, std::max(rgbBytes, peakBytes), budget);
}

inline bool hdrShouldBandDisplay(
    uint32_t width, uint32_t height, size_t dstStride, size_t pixelRowBytes, const HdrBandBudget& budget) noexcept {
    const uint64_t rgbBytes = static_cast<uint64_t>(width) * height * sizeof(RGB);
    const uint64_t outputBytes = height > 0u
        ? (static_cast<uint64_t>(height - 1u) * dstStride + pixelRowBytes)
        : 0u;
    return hdrShouldBand(rgbBytes * 2u + outputBytes, std::max(rgbBytes, outputBytes), budget);
}

inline bool hdrShouldBandDisplaySurface(uint32_t width, uint32_t height, const HdrBandBudget& budget) noexcept {
    const uint64_t rgbBytes = static_cast<uint64_t>(width) * height * sizeof(RGB);
    return hdrShouldBand(rgbBytes * 2u, rgbBytes, budget);
}

struct HdrBandSlice {
    uint32_t dstY0 = 0u;
    uint32_t dstRows = 0u;
    uint32_t srcY0 = 0u;
    uint32_t srcRows = 0u;
    uint32_t srcPixelOffset = 0u;
};

struct HdrBandPlan {
    bool valid = true;
    const char* error = nullptr;
    std::vector<HdrBandSlice> slices;
    uint32_t maxSrcRows = 0u;
    uint32_t maxDstRows = 0u;
    uint64_t peakSrcBufferBytes = 0u;
    uint64_t peakDstBufferBytes = 0u;

    static HdrBandPlan invalid(const char* reason) noexcept {
        HdrBandPlan p;
        p.valid = false;
        p.error = reason;
        return p;
    }
};

inline uint32_t hdrDetailHaloRows(const HDRDetailOptions& detail, int width, int height) noexcept {
    return static_cast<uint32_t>(std::max(0, detail.halo(width, height)));
}

inline HdrDetailGpuParams prepareHdrDetailParams(
    const RGB* input, int width, int height,
    const HDRDetailOptions& detail, const float* precomputedVeil, float peakLimit) {
    const float veil = precomputedVeil
        ? *precomputedVeil
        : (detail.dehaze != 0.0f ? computeVeilHost(input, width, height) : 0.0f);
    return buildHdrDetailGpuParams(width, height, detail, veil, peakLimit);
}

inline HdrBandPlan planHdrLinearBands(
    uint32_t srcWidth, uint32_t dstWidth, uint32_t totalRows, const HdrBandBudget& budget) {
    HdrBandPlan plan;
    if (srcWidth == 0u || dstWidth == 0u || totalRows == 0u) return plan;
    const uint64_t srcRowBytes = static_cast<uint64_t>(srcWidth) * sizeof(RGB);
    const uint64_t dstRowBytes = static_cast<uint64_t>(dstWidth) * sizeof(RGB);
    const uint64_t rowBytes = std::max(srcRowBytes, dstRowBytes);
    if (rowBytes > static_cast<uint64_t>(budget.maxBufferBytes)) {
        return HdrBandPlan::invalid("HDR band row exceeds device single-buffer limit");
    }
    const uint64_t hardMaxRows = std::min<uint64_t>(totalRows, static_cast<uint64_t>(budget.maxBufferBytes) / rowBytes);
    const uint64_t softMaxRows = std::min<uint64_t>(totalRows, std::max<uint64_t>(1u, static_cast<uint64_t>(budget.bandBytes) / rowBytes));
    const uint32_t bandRows = static_cast<uint32_t>(std::max<uint64_t>(1u, std::min(softMaxRows, hardMaxRows)));
    plan.slices.reserve((totalRows + bandRows - 1u) / bandRows);
    for (uint32_t y0 = 0u; y0 < totalRows; ) {
        const uint32_t rows = std::min(bandRows, totalRows - y0);
        plan.slices.push_back(HdrBandSlice{y0, rows, y0, rows, 0u});
        plan.maxSrcRows = std::max(plan.maxSrcRows, rows);
        plan.maxDstRows = std::max(plan.maxDstRows, rows);
        plan.peakSrcBufferBytes = std::max(plan.peakSrcBufferBytes, static_cast<uint64_t>(rows) * srcRowBytes);
        plan.peakDstBufferBytes = std::max(plan.peakDstBufferBytes, static_cast<uint64_t>(rows) * dstRowBytes);
        y0 += rows;
    }
    return plan;
}

inline HdrBandPlan planHdrDisplayBands(
    uint32_t width, uint32_t height, size_t dstStride, size_t pixelRowBytes, const HdrBandBudget& budget) {
    HdrBandPlan plan;
    if (width == 0u || height == 0u) return plan;
    const uint64_t rgbRowBytes = static_cast<uint64_t>(width) * sizeof(RGB);
    const uint64_t maxBuf = static_cast<uint64_t>(budget.maxBufferBytes);
    if (rgbRowBytes > maxBuf || static_cast<uint64_t>(pixelRowBytes) > maxBuf) {
        return HdrBandPlan::invalid("HDR display band row exceeds device single-buffer limit");
    }
    const uint64_t hardRgbRows = maxBuf / rgbRowBytes;
    const uint64_t hardOutRows = dstStride > 0u
        ? (1u + (maxBuf - static_cast<uint64_t>(pixelRowBytes)) / static_cast<uint64_t>(dstStride))
        : static_cast<uint64_t>(height);
    const uint64_t hardMaxRows = std::min<uint64_t>({static_cast<uint64_t>(height), hardRgbRows, hardOutRows});
    const uint64_t rowCost = std::max<uint64_t>(rgbRowBytes, static_cast<uint64_t>(dstStride));
    const uint64_t softMaxRows = std::min<uint64_t>(
        height, std::max<uint64_t>(1u, static_cast<uint64_t>(budget.bandBytes) / std::max<uint64_t>(1u, rowCost)));
    const uint32_t bandRows = static_cast<uint32_t>(std::max<uint64_t>(1u, std::min(softMaxRows, hardMaxRows)));
    plan.slices.reserve((height + bandRows - 1u) / bandRows);
    for (uint32_t y0 = 0u; y0 < height; ) {
        const uint32_t rows = std::min(bandRows, height - y0);
        const uint64_t outBytes = static_cast<uint64_t>(rows - 1u) * dstStride + pixelRowBytes;
        plan.slices.push_back(HdrBandSlice{y0, rows, y0, rows, 0u});
        plan.maxSrcRows = std::max(plan.maxSrcRows, rows);
        plan.maxDstRows = std::max(plan.maxDstRows, rows);
        plan.peakSrcBufferBytes = std::max(plan.peakSrcBufferBytes, static_cast<uint64_t>(rows) * rgbRowBytes);
        plan.peakDstBufferBytes = std::max(plan.peakDstBufferBytes, outBytes);
        y0 += rows;
    }
    return plan;
}

// Plans bands for symmetric-halo stages (Detail, including halo==0 dehaze-only, and OutputSharpen).
// Fits (rows + 2*halo) inside budget.bandBytes when possible, while keeping a minimum output
// band height of 2*halo (so halo overhead stays <= 50% and large-halo stages like 102 MP clarity
// do not collapse to thousands of tiny bands), always clamped to budget.maxBufferBytes.
inline HdrBandPlan planHdrHaloBands(
    uint32_t width, uint32_t height, uint32_t halo, const HdrBandBudget& budget) {
    HdrBandPlan plan;
    if (width == 0u || height == 0u) return plan;
    const uint64_t rowBytes = static_cast<uint64_t>(width) * sizeof(RGB);
    const uint64_t hardMaxRows = static_cast<uint64_t>(budget.maxBufferBytes) / rowBytes;
    if (hardMaxRows == 0u) {
        return HdrBandPlan::invalid("HDR halo band row exceeds device single-buffer limit");
    }
    const uint64_t softMaxRows = std::max<uint64_t>(1u, static_cast<uint64_t>(budget.bandBytes) / rowBytes);
    const uint64_t twoHalo = static_cast<uint64_t>(halo) * 2u;
    const uint64_t fitSoftRows = softMaxRows > twoHalo ? (softMaxRows - twoHalo) : 0u;
    const uint64_t minHaloRows = std::min<uint64_t>(height, twoHalo);
    const uint32_t desiredRows = static_cast<uint32_t>(
        std::min<uint64_t>(height, std::max<uint64_t>(1u, std::max(fitSoftRows, minHaloRows))));

    plan.slices.reserve((height + desiredRows - 1u) / desiredRows);
    for (uint32_t y0 = 0u; y0 < height; ) {
        const uint32_t remaining = height - y0;
        uint32_t rows = std::min(desiredRows, remaining);
        const uint32_t srcFirst = y0 > halo ? (y0 - halo) : 0u;
        uint32_t srcLast = static_cast<uint32_t>(std::min<uint64_t>(
            static_cast<uint64_t>(height - 1u),
            static_cast<uint64_t>(y0) + rows - 1u + halo));
        uint32_t srcRows = srcLast - srcFirst + 1u;
        if (static_cast<uint64_t>(srcRows) > hardMaxRows) {
            // Exact clamp to hard device buffer limit (maxSrcEnd < height - 1 is implied here).
            const uint64_t maxSrcEnd = static_cast<uint64_t>(srcFirst) + hardMaxRows - 1u;
            if (maxSrcEnd < static_cast<uint64_t>(y0) + halo) {
                return HdrBandPlan::invalid("HDR halo band exceeds device single-buffer limit");
            }
            const uint64_t clampedRows = maxSrcEnd - static_cast<uint64_t>(y0) - halo + 1u;
            rows = static_cast<uint32_t>(std::min<uint64_t>(remaining, clampedRows));
            srcLast = static_cast<uint32_t>(std::min<uint64_t>(
                static_cast<uint64_t>(height - 1u),
                static_cast<uint64_t>(y0) + rows - 1u + halo));
            srcRows = srcLast - srcFirst + 1u;
            if (rows == 0u || static_cast<uint64_t>(srcRows) > hardMaxRows) {
                return HdrBandPlan::invalid("HDR halo band exceeds device single-buffer limit");
            }
        }
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * width;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            return HdrBandPlan::invalid("HDR halo band source pixel offset overflow");
        }
        plan.slices.push_back(HdrBandSlice{
            y0, rows, srcFirst, srcRows, static_cast<uint32_t>(srcPixelOffset64)});
        plan.maxSrcRows = std::max(plan.maxSrcRows, srcRows);
        plan.maxDstRows = std::max(plan.maxDstRows, rows);
        plan.peakSrcBufferBytes = std::max(plan.peakSrcBufferBytes, static_cast<uint64_t>(srcRows) * rowBytes);
        plan.peakDstBufferBytes = std::max(plan.peakDstBufferBytes, static_cast<uint64_t>(rows) * rowBytes);
        y0 += rows;
    }
    return plan;
}

inline HdrBandPlan planHdrResampleVBands(
    uint32_t dstW, uint32_t srcH, uint32_t dstH, const HdrBandBudget& budget) {
    HdrBandPlan plan;
    if (dstW == 0u || srcH == 0u || dstH == 0u) return plan;
    const uint64_t rowBytes = static_cast<uint64_t>(dstW) * sizeof(RGB);
    const uint64_t hardMaxRows = static_cast<uint64_t>(budget.maxBufferBytes) / rowBytes;
    if (hardMaxRows == 0u) {
        return HdrBandPlan::invalid("HDR resampleV band row exceeds device single-buffer limit");
    }
    const uint64_t softMaxRows = std::max<uint64_t>(1u, static_cast<uint64_t>(budget.bandBytes) / rowBytes);
    const uint32_t maxBandRows = static_cast<uint32_t>(std::min<uint64_t>({
        static_cast<uint64_t>(dstH), softMaxRows, hardMaxRows}));

    for (uint32_t y0 = 0u; y0 < dstH; ) {
        const uint32_t maxTry = std::min(maxBandRows, dstH - y0);
        uint32_t rows = maxTry;
        uint32_t srcFirst = 0u, srcLast = srcH - 1u;
        hdrResampleVBandSourceRange(srcH, dstH, y0, rows, srcFirst, srcLast);
        const uint64_t limitRows = std::min(softMaxRows, hardMaxRows);
        if (static_cast<uint64_t>(srcLast - srcFirst + 1u) > limitRows) {
            uint32_t f1 = 0u, l1 = srcH - 1u;
            hdrResampleVBandSourceRange(srcH, dstH, y0, 1u, f1, l1);
            if (static_cast<uint64_t>(l1 - f1 + 1u) > hardMaxRows) {
                return HdrBandPlan::invalid("HDR resampleV band exceeds device single-buffer limit");
            }
            if (static_cast<uint64_t>(l1 - f1 + 1u) > limitRows) {
                rows = 1u;
                srcFirst = f1;
                srcLast = l1;
            } else {
                uint32_t lo = 1u, hi = maxTry;
                while (lo < hi) {
                    const uint32_t mid = lo + (hi - lo + 1u) / 2u;
                    uint32_t mf = 0u, ml = srcH - 1u;
                    hdrResampleVBandSourceRange(srcH, dstH, y0, mid, mf, ml);
                    if (static_cast<uint64_t>(ml - mf + 1u) <= limitRows) {
                        lo = mid;
                    } else {
                        hi = mid - 1u;
                    }
                }
                rows = lo;
                hdrResampleVBandSourceRange(srcH, dstH, y0, rows, srcFirst, srcLast);
            }
        }
        const uint32_t srcRows = srcLast - srcFirst + 1u;
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * dstW;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            return HdrBandPlan::invalid("HDR resampleV band source pixel offset overflow");
        }
        plan.slices.push_back(HdrBandSlice{
            y0, rows, srcFirst, srcRows, static_cast<uint32_t>(srcPixelOffset64)});
        plan.maxSrcRows = std::max(plan.maxSrcRows, srcRows);
        plan.maxDstRows = std::max(plan.maxDstRows, rows);
        plan.peakSrcBufferBytes = std::max(plan.peakSrcBufferBytes, static_cast<uint64_t>(srcRows) * rowBytes);
        plan.peakDstBufferBytes = std::max(plan.peakDstBufferBytes, static_cast<uint64_t>(rows) * rowBytes);
        y0 += rows;
    }
    return plan;
}

inline HdrBandPlan planHdrGeomBands(const HdrGeomGpuParams& gp, const HdrBandBudget& budget) {
    HdrBandPlan plan;
    const uint32_t srcW = gp.dims[0];
    const uint32_t srcH = gp.dims[1];
    const uint32_t dstW = gp.dims[2];
    const uint32_t dstH = gp.dims[3];
    if (srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u) return plan;

    const uint64_t srcRowBytes = static_cast<uint64_t>(srcW) * sizeof(RGB);
    const uint64_t dstRowBytes = static_cast<uint64_t>(dstW) * sizeof(RGB);
    const uint64_t hardMaxSrcRows = static_cast<uint64_t>(budget.maxBufferBytes) / srcRowBytes;
    const uint64_t hardMaxDstRows = static_cast<uint64_t>(budget.maxBufferBytes) / dstRowBytes;
    if (hardMaxSrcRows == 0u || hardMaxDstRows == 0u) {
        return HdrBandPlan::invalid("HDR geometry band row exceeds device single-buffer limit");
    }
    const uint64_t softMaxSrcRows = std::max<uint64_t>(1u, static_cast<uint64_t>(budget.bandBytes) / srcRowBytes);
    const uint64_t softMaxDstRows = std::max<uint64_t>(1u, static_cast<uint64_t>(budget.bandBytes) / dstRowBytes);
    const uint32_t maxDstRows = static_cast<uint32_t>(std::min<uint64_t>({
        static_cast<uint64_t>(dstH), softMaxDstRows, hardMaxDstRows}));

    auto searchMaxRows = [&](uint32_t y0, uint32_t hi, uint64_t srcRowLimit) -> uint32_t {
        uint32_t lo = 1u;
        while (lo < hi) {
            const uint32_t mid = lo + (hi - lo + 1u) / 2u;
            uint32_t mf = 0u, ml = srcH - 1u;
            hdrGeomBandSourceRange(gp, y0, mid, mf, ml);
            if (static_cast<uint64_t>(ml - mf + 1u) <= srcRowLimit) {
                lo = mid;
            } else {
                hi = mid - 1u;
            }
        }
        return lo;
    };

    for (uint32_t y0 = 0u; y0 < dstH; ) {
        const uint32_t maxTry = std::min(maxDstRows, dstH - y0);
        uint32_t rows = maxTry;
        uint32_t srcFirst = 0u, srcLast = srcH - 1u;
        hdrGeomBandSourceRange(gp, y0, rows, srcFirst, srcLast);
        const uint64_t softLimit = std::min(softMaxSrcRows, hardMaxSrcRows);
        if (static_cast<uint64_t>(srcLast - srcFirst + 1u) > softLimit) {
            uint32_t f1 = 0u, l1 = srcH - 1u;
            hdrGeomBandSourceRange(gp, y0, 1u, f1, l1);
            const uint32_t singleSpan = l1 - f1 + 1u;
            if (static_cast<uint64_t>(singleSpan) > hardMaxSrcRows) {
                return HdrBandPlan::invalid("HDR geometry band exceeds device single-buffer limit");
            }
            const uint32_t fitSoft = (static_cast<uint64_t>(singleSpan) <= softLimit)
                ? searchMaxRows(y0, maxTry, softLimit)
                : 0u;
            // Like halo stages, avoid collapsing rotated/perspective bands to 1 row when
            // single-row source span already approaches/exceeds bandBytes; stay within hardMaxSrcRows.
            const uint32_t minGeomRows = std::min<uint32_t>(maxTry, std::max<uint32_t>(1u, singleSpan));
            rows = std::max(fitSoft, minGeomRows);
            hdrGeomBandSourceRange(gp, y0, rows, srcFirst, srcLast);
            if (static_cast<uint64_t>(srcLast - srcFirst + 1u) > hardMaxSrcRows) {
                rows = searchMaxRows(y0, rows, hardMaxSrcRows);
                hdrGeomBandSourceRange(gp, y0, rows, srcFirst, srcLast);
            }
        }
        const uint32_t srcRows = srcLast - srcFirst + 1u;
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * srcW;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            return HdrBandPlan::invalid("HDR geometry band source pixel offset overflow");
        }
        plan.slices.push_back(HdrBandSlice{
            y0, rows, srcFirst, srcRows, static_cast<uint32_t>(srcPixelOffset64)});
        plan.maxSrcRows = std::max(plan.maxSrcRows, srcRows);
        plan.maxDstRows = std::max(plan.maxDstRows, rows);
        plan.peakSrcBufferBytes = std::max(plan.peakSrcBufferBytes, static_cast<uint64_t>(srcRows) * srcRowBytes);
        plan.peakDstBufferBytes = std::max(plan.peakDstBufferBytes, static_cast<uint64_t>(rows) * dstRowBytes);
        y0 += rows;
    }
    return plan;
}

// Shared stage drivers: own band iteration, cancellation polling, host slicing, and multi-stage
// buffer lifecycle so D3D11, GLES, and Metal supply only upload/dispatch/readback callbacks.

template <typename OnInvalid, typename DispatchBand>
inline bool runHdrBandedSpatial(
    const HdrBandPlan& plan,
    const RGB* input,
    uint32_t srcWidth,
    RGB* output,
    uint32_t dstWidth,
    OnInvalid&& onInvalid,
    DispatchBand&& dispatchBand) {
    if (!plan.valid) {
        onInvalid(plan.error ? plan.error : "Invalid HDR band plan");
        return false;
    }
    for (const HdrBandSlice& slice : plan.slices) {
        checkProcessingCancellation();
        const size_t srcPixels = static_cast<size_t>(slice.srcRows) * srcWidth;
        const size_t dstPixels = static_cast<size_t>(slice.dstRows) * dstWidth;
        const RGB* srcPtr = input + static_cast<size_t>(slice.srcY0) * srcWidth;
        RGB* dstPtr = output + static_cast<size_t>(slice.dstY0) * dstWidth;
        if (!dispatchBand(slice, srcPtr, srcPixels, dstPtr, dstPixels)) {
            return false;
        }
    }
    return true;
}

template <typename OnInvalid, typename DispatchBand>
inline bool runHdrBandedEdit(
    const ImageData& srcPlane,
    const HdrGpuRenderPlan& renderPlan,
    const HdrBandBudget& budget,
    RGB* dstPixels,
    float* outPeak,
    OnInvalid&& onInvalid,
    DispatchBand&& dispatchBand) {
    const uint32_t editW = static_cast<uint32_t>(renderPlan.editWidth);
    const uint32_t editH = static_cast<uint32_t>(renderPlan.editHeight);
    if (editW == 0u || editH == 0u) return true;

    const HdrBandPlan plan = planHdrLinearBands(editW, editW, editH, budget);
    if (!plan.valid) {
        onInvalid(plan.error ? plan.error : "Invalid HDR edit band plan");
        return false;
    }

    const bool hasIntGeom = renderPlan.editParams.meta[2] != 0u;
    std::vector<RGB> gatherBuf;
    float maxPeak = 1.0f;

    for (const HdrBandSlice& slice : plan.slices) {
        checkProcessingCancellation();
        const size_t bandPixels = static_cast<size_t>(slice.dstRows) * editW;
        const RGB* srcPtr = nullptr;
        if (hasIntGeom) {
            hdrGatherIntGeomBand(srcPlane, renderPlan.editParams, slice.dstY0, slice.dstRows, gatherBuf);
            srcPtr = gatherBuf.data();
        } else {
            srcPtr = srcPlane.pixels.data() + static_cast<size_t>(slice.srcY0) * editW;
        }
        HdrEditGpuParams ep = renderPlan.editParams;
        ep.dims[0] = editW;
        ep.dims[1] = slice.dstRows;
        ep.dims[2] = editW;
        ep.dims[3] = slice.dstRows;
        ep.meta[2] = 0u;

        RGB* dstPtr = dstPixels + static_cast<size_t>(slice.dstY0) * editW;
        float bandPeak = 1.0f;
        if (!dispatchBand(slice, ep, srcPtr, dstPtr, bandPixels, outPeak ? &bandPeak : nullptr)) {
            return false;
        }
        if (outPeak && std::isfinite(bandPeak)) {
            maxPeak = std::max(maxPeak, bandPeak);
        }
    }
    if (outPeak) *outPeak = maxPeak;
    return true;
}

template <typename OnInvalid, typename DispatchBand>
inline bool runHdrBandedAnalyze(
    const float* packedRgb,
    uint32_t width,
    uint32_t height,
    const HdrBandBudget& budget,
    float& outPeak,
    OnInvalid&& onInvalid,
    DispatchBand&& dispatchBand) {
    const HdrBandPlan plan = planHdrLinearBands(width, width, height, budget);
    if (!plan.valid) {
        onInvalid(plan.error ? plan.error : "Invalid HDR analyze band plan");
        return false;
    }
    float peak = 1.0f;
    for (const HdrBandSlice& slice : plan.slices) {
        checkProcessingCancellation();
        const size_t bandPixels = static_cast<size_t>(slice.dstRows) * width;
        const float* bandRgb = packedRgb + static_cast<size_t>(slice.srcY0) * width * 3u;
        float bandPeak = 1.0f;
        if (!dispatchBand(slice, bandRgb, bandPixels, bandPeak)) {
            return false;
        }
        peak = std::max(peak, bandPeak);
    }
    outPeak = peak;
    return true;
}

template <typename OnInvalid, typename DispatchBand>
inline bool runHdrBandedDisplay(
    const RGB* packedHdr,
    const RGB* packedSdr,
    uint32_t width,
    uint32_t height,
    uint8_t* dst,
    size_t dstStride,
    size_t pixelRowBytes,
    const HdrBandBudget& budget,
    OnInvalid&& onInvalid,
    DispatchBand&& dispatchBand) {
    const HdrBandPlan plan = planHdrDisplayBands(width, height, dstStride, pixelRowBytes, budget);
    if (!plan.valid) {
        onInvalid(plan.error ? plan.error : "Invalid HDR display band plan");
        return false;
    }
    std::vector<uint8_t> hostOut;
    for (const HdrBandSlice& slice : plan.slices) {
        checkProcessingCancellation();
        const size_t bandPixels = static_cast<size_t>(slice.dstRows) * width;
        const size_t bandOutBytes = static_cast<size_t>(slice.dstRows - 1u) * dstStride + pixelRowBytes;
        const RGB* hdrPtr = packedHdr + static_cast<size_t>(slice.srcY0) * width;
        const RGB* sdrPtr = packedSdr + static_cast<size_t>(slice.srcY0) * width;
        bool earlyStop = false;
        const uint8_t* bandOutPtr = nullptr;
        if (!dispatchBand(slice, hdrPtr, sdrPtr, bandPixels, bandOutBytes, hostOut, bandOutPtr, earlyStop)) {
            return false;
        }
        if (earlyStop) {
            return true;
        }
        const uint8_t* srcRows = bandOutPtr ? bandOutPtr : hostOut.data();
        for (uint32_t ly = 0u; ly < slice.dstRows; ++ly) {
            std::memcpy(dst + static_cast<size_t>(slice.dstY0 + ly) * dstStride,
                        srcRows + static_cast<size_t>(ly) * dstStride,
                        pixelRowBytes);
        }
    }
    return true;
}

template <typename OnInvalid, typename DispatchBand>
inline bool runHdrBandedDisplaySurface(
    const RGB* packedHdr,
    const RGB* packedSdr,
    uint32_t width,
    uint32_t height,
    const HdrBandBudget& budget,
    OnInvalid&& onInvalid,
    DispatchBand&& dispatchBand) {
    const HdrBandPlan plan = planHdrLinearBands(width, width, height, budget);
    if (!plan.valid) {
        onInvalid(plan.error ? plan.error : "Invalid HDR display surface band plan");
        return false;
    }
    for (const HdrBandSlice& slice : plan.slices) {
        checkProcessingCancellation();
        const size_t bandPixels = static_cast<size_t>(slice.dstRows) * width;
        const RGB* hdrPtr = packedHdr + static_cast<size_t>(slice.srcY0) * width;
        const RGB* sdrPtr = packedSdr + static_cast<size_t>(slice.srcY0) * width;
        bool earlyStop = false;
        if (!dispatchBand(slice, hdrPtr, sdrPtr, bandPixels, earlyStop)) {
            return false;
        }
        if (earlyStop) {
            return true;
        }
    }
    return true;
}

template <typename StageOps>
inline bool runHdrBandedPlanePipeline(
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    const HdrBandBudget& budget,
    float* outEditedHeadroom,
    ImageData& outPlane,
    StageOps&& ops) {
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * static_cast<uint64_t>(plan.outHeight);
    const bool doResampleH = plan.needsResize && (plan.outWidth != plan.geomWidth);
    const bool doResampleV = plan.needsResize && (plan.outHeight != plan.geomHeight);
    const bool needsLaterStages = plan.hasNonIntegerGeometry || doResampleH || doResampleV ||
        plan.hasDetail || plan.hasEffects || plan.hasOutputSharpening;
    const bool canReuseDst = reusableDstPlane && reusableDstPlane->pixels.size() == outCount;
    const bool editOnly = !needsLaterStages;

    ImageData curHost;
    float editPeak = 1.0f;
    if (editOnly && canReuseDst && plan.editParams.meta[2] == 0u) {
        reusableDstPlane->width = plan.editWidth;
        reusableDstPlane->height = plan.editHeight;
        if (!ops.edit(srcPlane, plan, reusableDstPlane->pixels.data(),
                outEditedHeadroom ? &editPeak : nullptr, budget)) {
            return false;
        }
        outPlane = std::move(*reusableDstPlane);
    } else {
        curHost = ImageData(plan.editWidth, plan.editHeight);
        if (!ops.edit(srcPlane, plan, curHost.pixels.data(),
                (outEditedHeadroom && editOnly) ? &editPeak : nullptr, budget)) {
            return false;
        }
        if (editOnly) {
            if (canReuseDst) {
                reusableDstPlane->width = plan.outWidth;
                reusableDstPlane->height = plan.outHeight;
                std::memcpy(reusableDstPlane->pixels.data(), curHost.pixels.data(),
                    static_cast<size_t>(outCount) * sizeof(RGB));
                outPlane = std::move(*reusableDstPlane);
            } else {
                outPlane = std::move(curHost);
            }
        }
    }

    if (needsLaterStages) {
        auto acquireTarget = [&](int w, int h, bool isFinal, ImageData& owned) -> RGB* {
            if (isFinal && canReuseDst) {
                reusableDstPlane->width = w;
                reusableDstPlane->height = h;
                return reusableDstPlane->pixels.data();
            }
            owned = ImageData(w, h);
            return owned.pixels.data();
        };
        auto finishStage = [&](bool isFinal, ImageData& owned) {
            if (isFinal) {
                outPlane = canReuseDst ? std::move(*reusableDstPlane) : std::move(owned);
                curHost = ImageData();
            } else {
                curHost = std::move(owned);
            }
        };

        if (plan.hasNonIntegerGeometry) {
            const bool isFinal = !doResampleH && !doResampleV && !plan.hasDetail &&
                !plan.hasEffects && !plan.hasOutputSharpening;
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.geomWidth, plan.geomHeight, isFinal, nextHost);
            if (!ops.geom(curHost.pixels.data(), dst, plan.geomParams, budget)) return false;
            finishStage(isFinal, nextHost);
        }
        if (doResampleH) {
            const bool isFinal = !doResampleV && !plan.hasDetail &&
                !plan.hasEffects && !plan.hasOutputSharpening;
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.outWidth, plan.geomHeight, isFinal, nextHost);
            if (!ops.resampleH(curHost.pixels.data(), dst, plan.resampleParams, budget)) return false;
            finishStage(isFinal, nextHost);
        }
        if (doResampleV) {
            const bool isFinal = !plan.hasDetail && !plan.hasEffects && !plan.hasOutputSharpening;
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.outWidth, plan.outHeight, isFinal, nextHost);
            if (!ops.resampleV(curHost.pixels.data(), dst, plan.resampleParams, budget)) return false;
            finishStage(isFinal, nextHost);
        }
        if (plan.hasDetail) {
            const bool isFinal = !plan.hasEffects && !plan.hasOutputSharpening;
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.outWidth, plan.outHeight, isFinal, nextHost);
            if (!ops.detail(curHost.pixels.data(), dst, plan.outWidth, plan.outHeight,
                    options.detail, nullptr, plan.peakLimit, budget)) {
                return false;
            }
            finishStage(isFinal, nextHost);
        }
        if (plan.hasEffects) {
            const bool isFinal = !plan.hasOutputSharpening;
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.outWidth, plan.outHeight, isFinal, nextHost);
            if (!ops.effects(curHost.pixels.data(), dst, plan.effectsParams, budget)) return false;
            finishStage(isFinal, nextHost);
        }
        if (plan.hasOutputSharpening) {
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.outWidth, plan.outHeight, true, nextHost);
            if (!ops.outputSharpen(curHost.pixels.data(), dst, plan.outWidth, plan.outHeight,
                    plan.outputSharpenParams, budget)) {
                return false;
            }
            finishStage(true, nextHost);
        }
    }

    if (outEditedHeadroom) {
        if (editOnly) {
            *outEditedHeadroom = editPeak;
        } else {
            float peak = 1.0f;
            for (const auto& p : outPlane.pixels) {
                const float lum = 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
                if (!std::isfinite(lum)) {
                    throw std::overflow_error("HDR processing produced nonfinite output");
                }
                peak = std::max(peak, lum);
            }
            *outEditedHeadroom = peak;
        }
    }
    return true;
}

} // namespace sony2fuji::hdr::detail
