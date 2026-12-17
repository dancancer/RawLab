#pragma once

#include "gpu/hdr_gpu.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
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

} // namespace sony2fuji::hdr::detail
