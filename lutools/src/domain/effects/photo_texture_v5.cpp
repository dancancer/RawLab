#include "domain/effects/photo_texture_v5.h"

#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"
#include "base/simd_float.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace sony2fuji {
namespace {

using K = TextureV5Constants;

struct TextureV5Luts {
    static constexpr int kN = 8192;
    static constexpr int kUnrollN = 4096;
    static constexpr float kMaxC = 7.0f;
    float minC = -6.561844f;
    float invCSpan = 1.0f;
    float fwdLog[kN + 1];        // sqrt(y) -> log2((U(y) + D) / G)
    float invPp[kN + 1];         // c in [minC, 7.0] -> U^-1(max(0, G * 2^c - D))
    float fwdUnroll[kUnrollN + 1]; // sqrt(y) -> U(y)

    TextureV5Luts() noexcept {
        constexpr double g = double(K::kGray), w = double(K::kWhite), d = double(K::kOffsetD);
        constexpr double k = (1.0 - g) / g;
        const double cExact = (1.0 - g) * std::sqrt(g);
        const double tVal = 64.0 / (64.0 + cExact);
        const double omt = cExact / (64.0 + cExact);
        const double invT = (64.0 + cExact) / 64.0;
        const double minCD = std::log2(d / g);
        minC = static_cast<float>(minCD);
        invCSpan = float(kN) / (kMaxC - minC);
        auto unrollD = [&](double y) {
            if (y <= 0.0) return 0.0;
            if (y >= 1.0) return w;
            const double t = y * tVal;
            const double denom = omt + tVal * (1.0 - y);
            return std::min(g * std::pow((k * t) / denom, 2.0 / 3.0), w);
        };
        auto recompressD = [&](double u) {
            if (u <= 0.0) return 0.0;
            if (u >= w) return 1.0;
            const double u15 = u * std::sqrt(u);
            return std::min((u15 * invT) / (u15 + cExact), 1.0);
        };
        for (int i = 0; i <= kN; ++i) {
            const double s = double(i) / double(kN);
            const double u = unrollD(s * s);
            fwdLog[i] = static_cast<float>(std::log2((u + d) / g));
            const double cv = minCD + (double(kMaxC) - minCD) * (double(i) / double(kN));
            const double uv = (i == 0) ? 0.0 : std::max(0.0, g * std::exp2(cv) - d);
            invPp[i] = static_cast<float>(recompressD(uv));
        }
        for (int i = 0; i <= kUnrollN; ++i) {
            const double s = double(i) / double(kUnrollN);
            fwdUnroll[i] = static_cast<float>(unrollD(s * s));
        }
    }

    inline float lookupLog(float y) const noexcept {
        if (y <= 0.0f) return fwdLog[0];
        if (y >= 1.0f) return fwdLog[kN];
        const float pos = std::sqrt(y) * float(kN);
        const int idx = static_cast<int>(pos);
        const float frac = pos - float(idx);
        return fwdLog[idx] + (fwdLog[idx + 1] - fwdLog[idx]) * frac;
    }

    inline float lookupUnroll(float y) const noexcept {
        if (y <= 0.0f) return 0.0f;
        if (y >= 1.0f) return K::kWhite;
        const float pos = std::sqrt(y) * float(kUnrollN);
        const int idx = static_cast<int>(pos);
        const float frac = pos - float(idx);
        return fwdUnroll[idx] + (fwdUnroll[idx + 1] - fwdUnroll[idx]) * frac;
    }

    inline float lookupInvPp(float c) const noexcept {
        if (c <= minC + 1e-5f) return 0.0f;
        if (c >= kMaxC) return 1.0f;
        const float pos = (c - minC) * invCSpan;
        const int idx = static_cast<int>(pos);
        const float frac = pos - float(idx);
        return invPp[idx] + (invPp[idx + 1] - invPp[idx]) * frac;
    }

    static const TextureV5Luts& instance() noexcept {
        static const TextureV5Luts luts;
        return luts;
    }
};

// Fast FP32 log2(x) for x > 0 (degree-5 minimax on [sqrt(0.5), sqrt(2)], max err < 2e-7).
inline float texFastLog2(float x) noexcept {
    uint32_t bits = 0;
    std::memcpy(&bits, &x, sizeof(bits));
    const int exp = static_cast<int>((bits >> 23) & 0xFFu) - 127;
    bits = (bits & 0x007FFFFFu) | 0x3F800000u;
    float m = 0.0f;
    std::memcpy(&m, &bits, sizeof(m));
    float e = static_cast<float>(exp);
    if (m > 1.41421356f) {
        m *= 0.5f;
        e += 1.0f;
    }
    const float f = m - 1.0f;
    const float p = ((((((-0.1636285f * f + 0.2784839f) * f - 0.36067376f) * f
                         + 0.48089835f) * f - 0.72134752f) * f) + 1.44269504f) * f;
    return e + p;
}

inline float decSrgbFast(float x, const simd::SrgbTransferLut& lut) noexcept {
    if (x >= 0.0f && x <= 1.0f) return lut.decode(x);
    return decodeSrgbWorkingTrc(x);
}

inline float encSrgbFast(float x, const simd::SrgbTransferLut& lut) noexcept {
    if (x >= 0.0f && x <= 1.0f) return lut.encode(x);
    return encodeSrgbWorkingTrc(x);
}

inline void pixelToLogChannels(const RGB& enc, TargetGamut gamut, const simd::SrgbTransferLut& lut,
                               const TextureV5Luts& texLuts, float& outL, RGB& outC) noexcept {
    const RGB lin(decSrgbFast(enc.r, lut), decSrgbFast(enc.g, lut), decSrgbFast(enc.b, lut));
    const RGB pp = (gamut == TargetGamut::ProPhotoRGB)
        ? lin : applyGamutMat3(lin, targetToProPhotoMatrix(gamut));
    const float pr = std::max(0.0f, pp.r), pg = std::max(0.0f, pp.g), pb = std::max(0.0f, pp.b);
    outC.r = texLuts.lookupLog(pr);
    outC.g = texLuts.lookupLog(pg);
    outC.b = texLuts.lookupLog(pb);
    const float ur = texLuts.lookupUnroll(pr);
    const float ug = texLuts.lookupUnroll(pg);
    constexpr float kInvGray = 1.0f / K::kGray;
    outL = texFastLog2((K::kLumaR * ur + K::kLumaG * ug + K::kOffsetD) * kInvGray);
}

// Separable O(1) sliding-window box mean (mode='nearest' edge replication) on C-channel interleaved buffers.
template <int C>
void boxMeanSeparable(const float* src, float* tmp, float* dst, int w, int h, int radius) {
    const float invW = 1.0f / float(2 * radius + 1);
    parallelRowRanges(h, w, [&](int yBegin, int yEnd) {
        for (int y = yBegin; y < yEnd; ++y) {
            const float* inRow = src + size_t(y) * size_t(w) * C;
            float* outRow = tmp + size_t(y) * size_t(w) * C;
            float acc[C]{};
            for (int k = -radius; k <= radius; ++k) {
                const int cx = std::clamp(k, 0, w - 1);
                for (int c = 0; c < C; ++c) acc[c] += inRow[size_t(cx) * C + c];
            }
            for (int x = 0; x < w; ++x) {
                for (int c = 0; c < C; ++c) outRow[size_t(x) * C + c] = acc[c] * invW;
                const int xSub = std::clamp(x - radius, 0, w - 1);
                const int xAdd = std::clamp(x + radius + 1, 0, w - 1);
                for (int c = 0; c < C; ++c) {
                    acc[c] += inRow[size_t(xAdd) * C + c] - inRow[size_t(xSub) * C + c];
                }
            }
        }
    });
    const size_t stride = size_t(w) * C;
    parallelRowRanges(h, w, [&](int yBegin, int yEnd) {
        std::vector<float> acc(stride, 0.0f);
        for (int k = -radius; k <= radius; ++k) {
            const int cy = std::clamp(yBegin + k, 0, h - 1);
            const float* row = tmp + size_t(cy) * stride;
            for (size_t i = 0; i < stride; ++i) acc[i] += row[i];
        }
        for (int y = yBegin; y < yEnd; ++y) {
            float* outRow = dst + size_t(y) * stride;
            for (size_t i = 0; i < stride; ++i) outRow[i] = acc[i] * invW;
            const int ySub = std::clamp(y - radius, 0, h - 1);
            const int yAdd = std::clamp(y + radius + 1, 0, h - 1);
            const float* rSub = tmp + size_t(ySub) * stride;
            const float* rAdd = tmp + size_t(yAdd) * stride;
            for (size_t i = 0; i < stride; ++i) acc[i] += rAdd[i] - rSub[i];
        }
    });
}

inline void fnvAppend(uint64_t& h, const void* p, size_t n) noexcept {
    const auto* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; ++i) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
}

template <typename T>
inline void fnvVal(uint64_t& h, const T& v) noexcept {
    fnvAppend(h, &v, sizeof(T));
}

} // namespace

uint64_t textureV5Fingerprint(
    const RGB* pixels, int width, int height,
    const TextureV5GridParams& grid, int originX, int originY,
    TargetGamut targetGamut
) noexcept {
    uint64_t h = 14695981039346656037ull;
    fnvVal(h, width); fnvVal(h, height);
    fnvVal(h, grid.s); fnvVal(h, grid.q);
    fnvVal(h, originX); fnvVal(h, originY);
    const uint32_t g = static_cast<uint32_t>(targetGamut);
    fnvVal(h, g);
    const size_t count = size_t(std::max(0, width)) * size_t(std::max(0, height));
    if (pixels && count > 0) {
        const size_t step = count <= 65536u ? 1u : std::max<size_t>(1u, count / 4096u);
        for (size_t i = 0; i < count; i += step) fnvVal(h, pixels[i]);
    }
    return h;
}

void buildTextureV5Field(
    const RGB* pixels, int width, int height,
    const TextureV5GridParams& grid, int originX, int originY,
    TargetGamut targetGamut,
    TextureV5Field& outField
) {
    outField = {};
    if (!pixels || width <= 0 || height <= 0 || !grid.active) return;
    const int s = grid.s;
    const int q = grid.q;
    const int gx0 = (originX >= 0) ? (originX / s) : ((originX - s + 1) / s);
    const int gy0 = (originY >= 0) ? (originY / s) : ((originY - s + 1) / s);
    const int gx1 = (originX + width + s - 1) / s;
    const int gy1 = (originY + height + s - 1) / s;
    const int gridW = std::max(1, gx1 - gx0);
    const int gridH = std::max(1, gy1 - gy0);
    const size_t cells = size_t(gridW) * size_t(gridH);

    // Pack [L, L^2, Cr, Cg, Cb] (5 floats/cell) and reuse scratch buffers cleanly.
    std::vector<float> down5(cells * 5u);
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    const auto& texLuts = TextureV5Luts::instance();
    const float invArea = 1.0f / float(s * s);
    parallelRowRanges(gridH, gridW, [&](int lyBegin, int lyEnd) {
        for (int ly = lyBegin; ly < lyEnd; ++ly) {
            checkProcessingCancellation();
            const int cyBase = (gy0 + ly) * s - originY;
            float* dstRow = down5.data() + size_t(ly) * size_t(gridW) * 5u;
            for (int lx = 0; lx < gridW; ++lx) {
                const int cxBase = (gx0 + lx) * s - originX;
                float sL = 0.0f, sL2 = 0.0f, sCr = 0.0f, sCg = 0.0f, sCb = 0.0f;
                for (int dy = 0; dy < s; ++dy) {
                    const int py = std::clamp(cyBase + dy, 0, height - 1);
                    const RGB* srcRow = pixels + size_t(py) * size_t(width);
                    for (int dx = 0; dx < s; ++dx) {
                        const int px = std::clamp(cxBase + dx, 0, width - 1);
                        float L = 0.0f; RGB C;
                        pixelToLogChannels(srcRow[px], targetGamut, srgbLut, texLuts, L, C);
                        sL += L; sL2 += L * L; sCr += C.r; sCg += C.g; sCb += C.b;
                    }
                }
                float* d = dstRow + size_t(lx) * 5u;
                d[0] = sL * invArea; d[1] = sL2 * invArea;
                d[2] = sCr * invArea; d[3] = sCg * invArea; d[4] = sCb * invArea;
            }
        }
    });

    std::vector<float> tmp5(cells * 5u);
    std::vector<float> mean5(cells * 5u);
    boxMeanSeparable<5>(down5.data(), tmp5.data(), mean5.data(), gridW, gridH, q);
    down5 = {};
    tmp5 = {};

    std::vector<float> abIn(cells * 4u);
    parallelRowRanges(gridH, gridW, [&](int yBegin, int yEnd) {
        for (int y = yBegin; y < yEnd; ++y) {
            const float* mRow = mean5.data() + size_t(y) * size_t(gridW) * 5u;
            float* oRow = abIn.data() + size_t(y) * size_t(gridW) * 4u;
            for (int x = 0; x < gridW; ++x) {
                const float* m = mRow + size_t(x) * 5u;
                const float v = std::max(0.0f, m[1] - m[0] * m[0]);
                const float a = v / (v + K::kEps);
                const float oma = 1.0f - a;
                float* o = oRow + size_t(x) * 4u;
                o[0] = a; o[1] = oma * m[2]; o[2] = oma * m[3]; o[3] = oma * m[4];
            }
        }
    });
    mean5 = {};

    std::vector<float> tmp4(cells * 4u);
    outField.ab.resize(cells * 4u);
    boxMeanSeparable<4>(abIn.data(), tmp4.data(), outField.ab.data(), gridW, gridH, q);
    outField.gridW = gridW;
    outField.gridH = gridH;
    outField.s = s;
    outField.q = q;
    outField.gx0 = gx0;
    outField.gy0 = gy0;
    outField.originX = originX;
    outField.originY = originY;
    outField.targetGamut = targetGamut;
}

const TextureV5Field& resolveTextureV5Field(
    const ImageData& image,
    TextureV5Field* cache,
    int origWidth, int origHeight,
    const SubRectMap& roiMap,
    TargetGamut targetGamut,
    TextureV5Field& scratch
) {
    const auto grid = resolveTextureV5GridParamsForImage(image.width, image.height, origWidth, origHeight, roiMap);
    if (!grid.active) {
        scratch = {};
        return scratch;
    }
    const auto [ox, oy] = resolveTextureV5OriginPx(image.width, image.height, roiMap);
    const uint64_t key = textureV5Fingerprint(image.pixels.data(), image.width, image.height, grid, ox, oy, targetGamut);
    if (cache && !cache->empty() && cache->sourceKey == key && cache->targetGamut == targetGamut &&
        cache->s == grid.s && cache->q == grid.q && cache->originX == ox && cache->originY == oy) {
        return *cache;
    }
    TextureV5Field& target = cache ? *cache : scratch;
    const uint64_t prevBuilds = target.builds;
    buildTextureV5Field(image.pixels.data(), image.width, image.height, grid, ox, oy, targetGamut, target);
    target.sourceKey = key;
    target.builds = prevBuilds + 1u;
    return target;
}

inline RGB applyTextureV5PixelFast(
    const RGB& encodedPixel,
    float A, const RGB& B,
    float gain,
    TargetGamut targetGamut,
    const simd::SrgbTransferLut& srgbLut,
    const TextureV5Luts& texLuts,
    const std::array<std::array<float, 3>, 3>& toPP,
    const std::array<std::array<float, 3>, 3>& fromPP
) noexcept {
    if (!std::isfinite(encodedPixel.r) || !std::isfinite(encodedPixel.g) || !std::isfinite(encodedPixel.b)) {
        return encodedPixel;
    }
    const bool in01 = encodedPixel.r >= 0.0f && encodedPixel.r <= 1.0f &&
                      encodedPixel.g >= 0.0f && encodedPixel.g <= 1.0f &&
                      encodedPixel.b >= 0.0f && encodedPixel.b <= 1.0f;
    const RGB lin(decSrgbFast(encodedPixel.r, srgbLut),
                  decSrgbFast(encodedPixel.g, srgbLut),
                  decSrgbFast(encodedPixel.b, srgbLut));
    const RGB pp = (targetGamut == TargetGamut::ProPhotoRGB) ? lin : applyGamutMat3(lin, toPP);
    const float cr = texLuts.lookupLog(pp.r);
    const float cg = texLuts.lookupLog(pp.g);
    const float cb = texLuts.lookupLog(pp.b);
    const float cpr = cr + gain * (cr - A * cr - B.r);
    const float cpg = cg + gain * (cg - A * cg - B.g);
    const float cpb = cb + gain * (cb - A * cb - B.b);
    const RGB ppOut(texLuts.lookupInvPp(cpr), texLuts.lookupInvPp(cpg), texLuts.lookupInvPp(cpb));
    RGB linOut = (targetGamut == TargetGamut::ProPhotoRGB) ? ppOut : applyGamutMat3(ppOut, fromPP);
    if (in01) {
        linOut.r = std::clamp(linOut.r, 0.0f, 1.0f);
        linOut.g = std::clamp(linOut.g, 0.0f, 1.0f);
        linOut.b = std::clamp(linOut.b, 0.0f, 1.0f);
        return RGB(srgbLut.encode(linOut.r), srgbLut.encode(linOut.g), srgbLut.encode(linOut.b));
    }
    return RGB(encSrgbFast(linOut.r, srgbLut), encSrgbFast(linOut.g, srgbLut), encSrgbFast(linOut.b, srgbLut));
}

inline void applyTextureV5RowFast(
    const RGB* srcRow, RGB* dstRow, int w, int py,
    const TextureV5Field& field, float gain,
    const simd::SrgbTransferLut& srgbLut, const TextureV5Luts& texLuts,
    const std::array<std::array<float, 3>, 3>& toPP,
    const std::array<std::array<float, 3>, 3>& fromPP
) noexcept {
    const float invS = 1.0f / float(field.s);
    const float fy = std::clamp((float(field.originY + py) + 0.5f) * invS - 0.5f - float(field.gy0),
                                0.0f, float(field.gridH - 1));
    const int y0 = static_cast<int>(fy);
    const int y1 = std::min(y0 + 1, field.gridH - 1);
    const float ty = fy - float(y0);
    const float oty = 1.0f - ty;
    const size_t stride = size_t(field.gridW) * 4u;
    const float* row0 = field.ab.data() + size_t(y0) * stride;
    const float* row1 = field.ab.data() + size_t(y1) * stride;
    const float fxBase = (float(field.originX) + 0.5f) * invS - 0.5f - float(field.gx0);
    const float maxFx = float(field.gridW - 1);
    const int maxX = field.gridW - 1;
    for (int x = 0; x < w; ++x) {
        const float fx = std::clamp(fxBase + float(x) * invS, 0.0f, maxFx);
        const int x0 = static_cast<int>(fx);
        const int x1 = (x0 < maxX) ? (x0 + 1) : maxX;
        const float tx = fx - float(x0);
        const float otx = 1.0f - tx;
        const float w00 = otx * oty, w10 = tx * oty, w01 = otx * ty, w11 = tx * ty;
        const float* p00 = row0 + size_t(x0) * 4u;
        const float* p10 = row0 + size_t(x1) * 4u;
        const float* p01 = row1 + size_t(x0) * 4u;
        const float* p11 = row1 + size_t(x1) * 4u;
        const float A = p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11;
        const RGB B(p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11,
                    p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11,
                    p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11);
        dstRow[x] = applyTextureV5PixelFast(srcRow[x], A, B, gain, field.targetGamut, srgbLut, texLuts, toPP, fromPP);
    }
}

RGB applyTextureV5Pixel(
    const RGB& encodedPixel,
    float A, const RGB& B,
    float gain,
    TargetGamut targetGamut
) noexcept {
    if (gain == 0.0f) return encodedPixel;
    return applyTextureV5PixelFast(encodedPixel, A, B, gain, targetGamut,
        simd::SrgbTransferLut::instance(), TextureV5Luts::instance(),
        targetToProPhotoMatrix(targetGamut), proPhotoToTargetMatrix(targetGamut));
}

void applyTextureV5WithField(
    ImageData& image,
    float amount,
    const TextureV5Field& field
) {
    const float gain = textureV5Gain(amount);
    if (gain == 0.0f || field.empty() || image.width <= 0 || image.height <= 0) return;
    const int w = image.width, h = image.height;
    if (image.pixels.size() != size_t(w) * size_t(h)) return;
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    const auto& texLuts = TextureV5Luts::instance();
    const auto& toPP = targetToProPhotoMatrix(field.targetGamut);
    const auto& fromPP = proPhotoToTargetMatrix(field.targetGamut);
    parallelRowRanges(h, w, [&](int yBegin, int yEnd) {
        for (int y = yBegin; y < yEnd; ++y) {
            checkProcessingCancellation();
            RGB* row = image.pixels.data() + size_t(y) * size_t(w);
            applyTextureV5RowFast(row, row, w, y, field, gain, srgbLut, texLuts, toPP, fromPP);
        }
    });
}

void applyTextureV5(
    ImageData& image,
    float amount,
    int origWidth,
    int origHeight,
    const SubRectMap& roiMap,
    TargetGamut targetGamut,
    TextureV5Field* cache
) {
    const float gain = textureV5Gain(amount);
    if (gain == 0.0f || image.width <= 0 || image.height <= 0 || image.pixels.empty()) return;
    const auto grid = resolveTextureV5GridParamsForImage(image.width, image.height, origWidth, origHeight, roiMap);
    if (!grid.active) return;

    if (cache) {
        TextureV5Field scratch;
        const auto& field = resolveTextureV5Field(image, cache, origWidth, origHeight, roiMap, targetGamut, scratch);
        applyTextureV5WithField(image, amount, field);
        return;
    }

    // Stream in bounded horizontal strips for large uncached images (e.g. 24MP/61MP export)
    // so peak extra memory stays ~4 MB instead of holding a full-image coarse + intermediate stack.
    const int w = image.width, h = image.height;
    const auto [ox, oy] = resolveTextureV5OriginPx(w, h, roiMap);
    const int halo = grid.haloPx();
    constexpr int kStripRows = 512;
    if (h <= kStripRows + 2 * halo) {
        TextureV5Field field;
        buildTextureV5Field(image.pixels.data(), w, h, grid, ox, oy, targetGamut, field);
        applyTextureV5WithField(image, amount, field);
        return;
    }
    // Preserve top halo rows before overwriting each strip in-place.
    std::vector<RGB> savedTopHalo(size_t(halo) * size_t(w));
    std::vector<RGB> stripIn;
    for (int y0 = 0; y0 < h; y0 += kStripRows) {
        checkProcessingCancellation();
        const int y1 = std::min(h, y0 + kStripRows);
        const int inY0 = std::max(0, y0 - halo);
        const int inY1 = std::min(h, y1 + halo);
        const int inH = inY1 - inY0;
        const int topOverlap = y0 - inY0;
        stripIn.resize(size_t(inH) * size_t(w));
        if (topOverlap > 0) {
            std::memcpy(stripIn.data(),
                        savedTopHalo.data() + size_t(halo - topOverlap) * size_t(w),
                        size_t(topOverlap) * size_t(w) * sizeof(RGB));
        }
        std::memcpy(stripIn.data() + size_t(topOverlap) * size_t(w),
                    image.pixels.data() + size_t(y0) * size_t(w),
                    size_t(inY1 - y0) * size_t(w) * sizeof(RGB));
        // Save unmodified bottom rows of [y0, y1) as top halo for the next strip.
        if (y1 < h) {
            const int saveRows = std::min(halo, y1);
            const int srcStart = y1 - saveRows;
            for (int r = 0; r < saveRows; ++r) {
                const int gy = srcStart + r;
                const RGB* src = (gy < y0)
                    ? (savedTopHalo.data() + size_t(halo - (y0 - gy)) * size_t(w))
                    : (image.pixels.data() + size_t(gy) * size_t(w));
                // Copy via stripIn which already holds unmodified [inY0..inY1)
                (void)src;
                std::memcpy(savedTopHalo.data() + size_t(halo - saveRows + r) * size_t(w),
                            stripIn.data() + size_t(gy - inY0) * size_t(w),
                            size_t(w) * sizeof(RGB));
            }
        }
        TextureV5Field stripField;
        buildTextureV5Field(stripIn.data(), w, inH, grid, ox, oy + inY0, targetGamut, stripField);
        const auto& srgbLut = simd::SrgbTransferLut::instance();
        const auto& texLuts = TextureV5Luts::instance();
        const auto& toPP = targetToProPhotoMatrix(targetGamut);
        const auto& fromPP = proPhotoToTargetMatrix(targetGamut);
        parallelRowRanges(y1 - y0, w, [&](int rBegin, int rEnd) {
            for (int r = rBegin; r < rEnd; ++r) {
                const int pyIn = (y0 - inY0) + r;
                const RGB* srcRow = stripIn.data() + size_t(pyIn) * size_t(w);
                RGB* dstRow = image.pixels.data() + size_t(y0 + r) * size_t(w);
                applyTextureV5RowFast(srcRow, dstRow, w, pyIn, stripField, gain, srgbLut, texLuts, toPP, fromPP);
            }
        });
    }
}

} // namespace sony2fuji
