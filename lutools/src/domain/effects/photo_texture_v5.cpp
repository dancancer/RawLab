#include "domain/effects/photo_texture_v5.h"
#include "domain/effects/photo_atmosphere.h"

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
    static constexpr int kN = 2048;
    struct FwdEntry { float logU; float unroll; };
    FwdEntry fwd[kN + 1]; // sqrt(y) -> { log2(U(y) + D), U(y) } (16 KB, L1d-resident)

    TextureV5Luts() noexcept {
        constexpr double g = double(K::kGray), w = double(K::kWhite), d = double(K::kOffsetD);
        constexpr double k = (1.0 - g) / g;
        const double cExact = (1.0 - g) * std::sqrt(g);
        const double tVal = 64.0 / (64.0 + cExact);
        const double omt = cExact / (64.0 + cExact);
        auto unrollD = [&](double y) {
            if (y <= 0.0) return 0.0;
            if (y >= 1.0) return w;
            const double t = y * tVal;
            const double denom = omt + tVal * (1.0 - y);
            return std::min(g * std::pow((k * t) / denom, 2.0 / 3.0), w);
        };
        for (int i = 0; i <= kN; ++i) {
            const double s = double(i) / double(kN);
            const double u = unrollD(s * s);
            fwd[i] = { static_cast<float>(std::log2(u + d)), static_cast<float>(u) };
        }
    }

    inline void lookupLogAndUnroll(float y, float& outLogU, float& outUnroll) const noexcept {
        if (y <= 0.0f) { outLogU = fwd[0].logU; outUnroll = 0.0f; return; }
        if (y >= 1.0f) { outLogU = fwd[kN].logU; outUnroll = K::kWhite; return; }
        const float pos = std::sqrt(y) * float(kN);
        const int idx = static_cast<int>(pos);
        const float frac = pos - float(idx);
        const FwdEntry& a = fwd[idx];
        const FwdEntry& b = fwd[idx + 1];
        outLogU = a.logU + (b.logU - a.logU) * frac;
        outUnroll = a.unroll + (b.unroll - a.unroll) * frac;
    }

    inline float lookupLogU(float y) const noexcept {
        if (y <= 0.0f) return fwd[0].logU;
        if (y >= 1.0f) return fwd[kN].logU;
        const float pos = std::sqrt(y) * float(kN);
        const int idx = static_cast<int>(pos);
        const float frac = pos - float(idx);
        return fwd[idx].logU + (fwd[idx + 1].logU - fwd[idx].logU) * frac;
    }

    static inline RGB recompressRgbFast(float ur, float ug, float ub) noexcept {
        const float r = std::clamp(ur, 0.0f, K::kWhite);
        const float g = std::clamp(ug, 0.0f, K::kWhite);
        const float b = std::clamp(ub, 0.0f, K::kWhite);
        const float r15 = r * std::sqrt(r);
        const float g15 = g * std::sqrt(g);
        const float b15 = b * std::sqrt(b);
        const float dr = r15 + K::kC;
        const float dg = g15 + K::kC;
        const float db = b15 + K::kC;
        const float drg = dr * dg;
        const float invAll = K::kInvT / (drg * db);
        return RGB(
            std::min(r15 * (dg * db * invAll), 1.0f),
            std::min(g15 * (dr * db * invAll), 1.0f),
            std::min(b15 * (drg * invAll), 1.0f));
    }

    static const TextureV5Luts& instance() noexcept {
        static const TextureV5Luts luts;
        return luts;
    }
};

// Fast FP32 exp2(x) for x in [-60, 60] (degree-5 minimax on [0, 1], max rel err < 2e-7).
inline float texFastExp2(float x) noexcept {
    x = std::clamp(x, -60.0f, 60.0f);
    const float fl = std::floor(x);
    const float f = x - fl;
    const float poly = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f +
        f * (0.00961813f + f * 0.00133336f))));
    const int expBits = (static_cast<int>(fl) + 127) << 23;
    float scale = 0.0f;
    std::memcpy(&scale, &expBits, sizeof(scale));
    return poly * scale;
}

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

inline void pixelToOppLogChannels(const RGB& enc, TargetGamut gamut, const simd::SrgbTransferLut& lut,
                                  const TextureV5Luts& texLuts,
                                  float& outL, float& outC1, float& outC2) noexcept {
    const RGB lin(decSrgbFast(enc.r, lut), decSrgbFast(enc.g, lut), decSrgbFast(enc.b, lut));
    const RGB pp = (gamut == TargetGamut::ProPhotoRGB)
        ? lin : applyGamutMat3(lin, targetToProPhotoMatrix(gamut));
    const float pr = std::max(0.0f, pp.r), pg = std::max(0.0f, pp.g), pb = std::max(0.0f, pp.b);
    float lgR = 0.0f, ur = 0.0f, lgG = 0.0f, ug = 0.0f;
    texLuts.lookupLogAndUnroll(pr, lgR, ur);
    texLuts.lookupLogAndUnroll(pg, lgG, ug);
    const float lgB = texLuts.lookupLogU(pb);
    constexpr float kInvGray = 1.0f / K::kGray;
    outL = texFastLog2((K::kLumaR * ur + K::kLumaG * ug + K::kOffsetD) * kInvGray);
    outC1 = lgR - lgG;
    outC2 = lgB - lgG;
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
    fnvVal(h, fingerprintRgbPixels(pixels, count));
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

    // Pack [L, L^2, C1, C2, C1^2 + C2^2] (5 floats/cell) and reuse scratch buffers cleanly.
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
                float sL = 0.0f, sL2 = 0.0f, sC1 = 0.0f, sC2 = 0.0f, sCsq = 0.0f;
                for (int dy = 0; dy < s; ++dy) {
                    const int py = std::clamp(cyBase + dy, 0, height - 1);
                    const RGB* srcRow = pixels + size_t(py) * size_t(width);
                    for (int dx = 0; dx < s; ++dx) {
                        const int px = std::clamp(cxBase + dx, 0, width - 1);
                        float L = 0.0f, C1 = 0.0f, C2 = 0.0f;
                        pixelToOppLogChannels(srcRow[px], targetGamut, srgbLut, texLuts, L, C1, C2);
                        sL += L; sL2 += L * L;
                        sC1 += C1; sC2 += C2; sCsq += C1 * C1 + C2 * C2;
                    }
                }
                float* d = dstRow + size_t(lx) * 5u;
                d[0] = sL * invArea; d[1] = sL2 * invArea;
                d[2] = sC1 * invArea; d[3] = sC2 * invArea; d[4] = sCsq * invArea;
            }
        }
    });

    std::vector<float> tmp5(cells * 5u);
    std::vector<float> mean5(cells * 5u);
    boxMeanSeparable<5>(down5.data(), tmp5.data(), mean5.data(), gridW, gridH, q);
    down5 = {};

    std::vector<float> abIn(cells * 5u);
    parallelRowRanges(gridH, gridW, [&](int yBegin, int yEnd) {
        for (int y = yBegin; y < yEnd; ++y) {
            const float* mRow = mean5.data() + size_t(y) * size_t(gridW) * 5u;
            float* oRow = abIn.data() + size_t(y) * size_t(gridW) * 5u;
            for (int x = 0; x < gridW; ++x) {
                const float* m = mRow + size_t(x) * 5u;
                const float vL = std::max(0.0f, m[1] - m[0] * m[0]);
                const float aL = vL / (vL + K::kEpsL);
                const float vC = std::max(0.0f, m[4] - m[2] * m[2] - m[3] * m[3]);
                const float aC = vC / (vC + K::kEpsC);
                const float omaC = 1.0f - aC;
                float* o = oRow + size_t(x) * 5u;
                o[0] = aL;
                o[1] = (1.0f - aL) * m[0];
                o[2] = aC;
                o[3] = omaC * m[2];
                o[4] = omaC * m[3];
            }
        }
    });
    mean5 = {};

    outField.ab.resize(cells * 5u);
    boxMeanSeparable<5>(abIn.data(), tmp5.data(), outField.ab.data(), gridW, gridH, q);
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
    float aL, float bL, float aC, float b1, float b2,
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
    const float pr = std::max(0.0f, pp.r), pg = std::max(0.0f, pp.g), pb = std::max(0.0f, pp.b);
    float lgR = 0.0f, ur = 0.0f, lgG = 0.0f, ug = 0.0f;
    texLuts.lookupLogAndUnroll(pr, lgR, ur);
    texLuts.lookupLogAndUnroll(pg, lgG, ug);
    const float lgB = texLuts.lookupLogU(pb);
    constexpr float kInvGray = 1.0f / K::kGray;
    const float L = texFastLog2((K::kLumaR * ur + K::kLumaG * ug + K::kOffsetD) * kInvGray);
    const float c1 = lgR - lgG;
    const float c2 = lgB - lgG;
    const float Lp = std::min(L + gain * (L - aL * L - bL), 10.0f);
    const float c1p = std::clamp(c1 + gain * (c1 - aC * c1 - b1), -20.0f, 20.0f);
    const float c2p = std::clamp(c2 + gain * (c2 - aC * c2 - b2), -20.0f, 20.0f);
    const float k1 = texFastExp2(c1p);
    const float k2 = texFastExp2(c2p);
    const float yp = std::max(0.0f, K::kGray * texFastExp2(Lp) - K::kOffsetD);
    const float k = (yp + K::kOffsetD) / (K::kLumaR * k1 + K::kLumaG);
    const RGB ppOut = TextureV5Luts::recompressRgbFast(
        k * k1 - K::kOffsetD, k - K::kOffsetD, k * k2 - K::kOffsetD);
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
    const size_t stride = size_t(field.gridW) * 5u;
    const float* row0 = field.ab.data() + size_t(y0) * stride;
    const float* row1 = field.ab.data() + size_t(y1) * stride;
    const float fxBase = (float(field.originX) + 0.5f) * invS - 0.5f - float(field.gx0);
    const float maxFx = float(field.gridW - 1);
    const int maxX = field.gridW - 1;
    const bool isPP = (field.targetGamut == TargetGamut::ProPhotoRGB);
    constexpr int kChunk = 64;
    constexpr float kInvGray = 1.0f / K::kGray;
    alignas(16) float aLA[kChunk], bLA[kChunk], aCA[kChunk], b1A[kChunk], b2A[kChunk];
    alignas(16) float lrA[kChunk], lgA[kChunk], lbA[kChunk];
    alignas(16) float prA[kChunk], pgA[kChunk], pbA[kChunk];
    alignas(16) float urA[kChunk], ugA[kChunk], lgrA[kChunk], lggA[kChunk], lgbA[kChunk];
    alignas(16) float orA[kChunk], ogA[kChunk], obA[kChunk];
    for (int xb = 0; xb < w; xb += kChunk) {
        const int n = std::min(kChunk, w - xb);
        bool allBounded = true;
        for (int i = 0; i < n; ++i) {
            const RGB& px = srcRow[xb + i];
            const bool ok = (px.r >= 0.0f && px.r <= 1.0f && px.g >= 0.0f && px.g <= 1.0f && px.b >= 0.0f && px.b <= 1.0f);
            allBounded = allBounded && ok;
            const float fx = std::clamp(fxBase + float(xb + i) * invS, 0.0f, maxFx);
            const int x0 = static_cast<int>(fx);
            const int x1 = (x0 < maxX) ? (x0 + 1) : maxX;
            const float tx = fx - float(x0);
            const float otx = 1.0f - tx;
            const float w00 = otx * oty, w10 = tx * oty, w01 = otx * ty, w11 = tx * ty;
            const float* p00 = row0 + size_t(x0) * 5u;
            const float* p10 = row0 + size_t(x1) * 5u;
            const float* p01 = row1 + size_t(x0) * 5u;
            const float* p11 = row1 + size_t(x1) * 5u;
            aLA[i] = p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11;
            bLA[i] = p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11;
            aCA[i] = p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11;
            b1A[i] = p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11;
            b2A[i] = p00[4] * w00 + p10[4] * w10 + p01[4] * w01 + p11[4] * w11;
        }
        if (!allBounded) {
            for (int i = 0; i < n; ++i) {
                dstRow[xb + i] = applyTextureV5PixelFast(
                    srcRow[xb + i], aLA[i], bLA[i], aCA[i], b1A[i], b2A[i], gain,
                    field.targetGamut, srgbLut, texLuts, toPP, fromPP);
            }
            continue;
        }
        for (int i = 0; i < n; ++i) {
            const RGB& px = srcRow[xb + i];
            lrA[i] = srgbLut.decode(px.r);
            lgA[i] = srgbLut.decode(px.g);
            lbA[i] = srgbLut.decode(px.b);
        }
        if (isPP) {
            for (int i = 0; i < n; ++i) {
                prA[i] = std::max(0.0f, lrA[i]);
                pgA[i] = std::max(0.0f, lgA[i]);
                pbA[i] = std::max(0.0f, lbA[i]);
            }
        } else {
            for (int i = 0; i < n; ++i) {
                const float r = lrA[i], g = lgA[i], b = lbA[i];
                prA[i] = std::max(0.0f, toPP[0][0] * r + toPP[0][1] * g + toPP[0][2] * b);
                pgA[i] = std::max(0.0f, toPP[1][0] * r + toPP[1][1] * g + toPP[1][2] * b);
                pbA[i] = std::max(0.0f, toPP[2][0] * r + toPP[2][1] * g + toPP[2][2] * b);
            }
        }
        for (int i = 0; i < n; ++i) {
            texLuts.lookupLogAndUnroll(prA[i], lgrA[i], urA[i]);
            texLuts.lookupLogAndUnroll(pgA[i], lggA[i], ugA[i]);
            lgbA[i] = texLuts.lookupLogU(pbA[i]);
        }
        for (int i = 0; i < n; ++i) {
            const float L = texFastLog2((K::kLumaR * urA[i] + K::kLumaG * ugA[i] + K::kOffsetD) * kInvGray);
            const float c1 = lgrA[i] - lggA[i];
            const float c2 = lgbA[i] - lggA[i];
            const float Lp = std::min(L + gain * (L - aLA[i] * L - bLA[i]), 10.0f);
            const float c1p = std::clamp(c1 + gain * (c1 - aCA[i] * c1 - b1A[i]), -20.0f, 20.0f);
            const float c2p = std::clamp(c2 + gain * (c2 - aCA[i] * c2 - b2A[i]), -20.0f, 20.0f);
            const float k1 = texFastExp2(c1p);
            const float k2 = texFastExp2(c2p);
            const float yp = std::max(0.0f, K::kGray * texFastExp2(Lp) - K::kOffsetD);
            const float k = (yp + K::kOffsetD) / (K::kLumaR * k1 + K::kLumaG);
            const RGB ppOut = TextureV5Luts::recompressRgbFast(
                k * k1 - K::kOffsetD, k - K::kOffsetD, k * k2 - K::kOffsetD);
            if (isPP) {
                orA[i] = std::clamp(ppOut.r, 0.0f, 1.0f);
                ogA[i] = std::clamp(ppOut.g, 0.0f, 1.0f);
                obA[i] = std::clamp(ppOut.b, 0.0f, 1.0f);
            } else {
                orA[i] = std::clamp(fromPP[0][0] * ppOut.r + fromPP[0][1] * ppOut.g + fromPP[0][2] * ppOut.b, 0.0f, 1.0f);
                ogA[i] = std::clamp(fromPP[1][0] * ppOut.r + fromPP[1][1] * ppOut.g + fromPP[1][2] * ppOut.b, 0.0f, 1.0f);
                obA[i] = std::clamp(fromPP[2][0] * ppOut.r + fromPP[2][1] * ppOut.g + fromPP[2][2] * ppOut.b, 0.0f, 1.0f);
            }
        }
        for (int i = 0; i < n; ++i) {
            dstRow[xb + i] = RGB(srgbLut.encode(orA[i]), srgbLut.encode(ogA[i]), srgbLut.encode(obA[i]));
        }
    }
}

RGB applyTextureV5Pixel(
    const RGB& encodedPixel,
    float aL, float bL, float aC, float b1, float b2,
    float gain,
    TargetGamut targetGamut
) noexcept {
    if (gain == 0.0f) return encodedPixel;
    return applyTextureV5PixelFast(encodedPixel, aL, bL, aC, b1, b2, gain, targetGamut,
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
