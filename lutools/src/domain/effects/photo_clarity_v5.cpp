#include "domain/effects/photo_clarity_v5.h"

#include "base/area_resample.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"
#include "base/simd_float.h"
#include "domain/effects/photo_atmosphere.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace sony2fuji {
namespace {

using K = ClarityV5Constants;

inline bool finiteRgb(const RGB& p) noexcept {
    return std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b);
}

inline bool inGamutRgb(const RGB& p) noexcept {
    return p.r >= 0.0f && p.r <= 1.0f && p.g >= 0.0f && p.g <= 1.0f && p.b >= 0.0f && p.b <= 1.0f;
}

inline float decodeClarityFast(const simd::SrgbTransferLut& lut, float v) noexcept {
    return (v >= 0.0f && v <= 1.0f) ? lut.decode(v) : decodeSrgbWorkingTrc(v);
}

inline float encodeClarityFast(const simd::SrgbTransferLut& lut, float v) noexcept {
    return (v >= 0.0f && v <= 1.0f) ? lut.encode(v) : encodeSrgbWorkingTrc(v);
}

inline float unrollScalarExact(float y) noexcept {
    const float yc = std::clamp(y, 0.0f, 1.0f);
    if (yc <= 0.0f) return 0.0f;
    if (yc >= 1.0f) return K::kWhite;
    const float denom = K::kOneMinusT + K::kT * (1.0f - yc);
    const float arg = (K::kK * K::kT * yc) / denom;
    return std::min(K::kWhite, K::kGray * std::pow(arg, 2.0f / 3.0f));
}

// L1d-resident 16 KB LUT for fast exact shoulder unroll + log2 on [0, 1] (same budget as TextureV5).
struct ClarityV5Lut {
    static constexpr int kN = 2048;
    float unroll[kN + 1];

    ClarityV5Lut() {
        for (int i = 0; i <= kN; ++i) {
            unroll[i] = unrollScalarExact(float(i) / float(kN));
        }
    }

    static const ClarityV5Lut& instance() noexcept {
        static const ClarityV5Lut lut;
        return lut;
    }

    inline float evalUnroll(float x) const noexcept {
        if (x <= 0.0f) return 0.0f;
        if (x >= 1.0f) return K::kWhite;
        if (x < (4.0f / float(kN))) return unrollScalarExact(x);
        const float pos = x * float(kN);
        const int idx = static_cast<int>(pos);
        const float t = pos - float(idx);
        return unroll[idx] + (unroll[idx + 1] - unroll[idx]) * t;
    }
};

// Montgomery 3-channel simultaneous division for shoulder recompress (1 division instead of 3).
inline void recompressRgbFast(float u0, float u1, float u2, float& o0, float& o1, float& o2) noexcept {
    u0 = std::clamp(u0, 0.0f, K::kWhite);
    u1 = std::clamp(u1, 0.0f, K::kWhite);
    u2 = std::clamp(u2, 0.0f, K::kWhite);
    const float a0 = u0 * std::sqrt(u0), a1 = u1 * std::sqrt(u1), a2 = u2 * std::sqrt(u2);
    const float d0 = a0 + K::kC, d1 = a1 + K::kC, d2 = a2 + K::kC;
    const float d01 = d0 * d1;
    const float inv012 = K::kInvT / (d01 * d2);
    o0 = std::min(1.0f, a0 * (d1 * d2 * inv012));
    o1 = std::min(1.0f, a1 * (d0 * d2 * inv012));
    o2 = std::min(1.0f, a2 * (d01 * inv012));
}

inline float interpPiecewise(float x, const float* xs, const float* ys, int count) noexcept {
    if (x <= xs[0]) return ys[0];
    if (x >= xs[count - 1]) return ys[count - 1];
    for (int i = 0; i < count - 1; ++i) {
        if (x <= xs[i + 1]) {
            const float t = (x - xs[i]) / std::max(xs[i + 1] - xs[i], 1.0e-7f);
            return ys[i] + (ys[i + 1] - ys[i]) * t;
        }
    }
    return ys[count - 1];
}

// Exact continuous 2D area-average downsample matching cl3.area and GPU atmoAnalysisImage.
void clarityV5DownsampleCpu(
    const RGB* pixels, int width, int height, TargetGamut targetGamut,
    int aw, int ah, std::vector<float>& outL, std::vector<float>& outE
) {
    outL.assign(size_t(aw) * size_t(ah), 0.0f);
    outE.assign(size_t(aw) * size_t(ah), 0.0f);
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    const auto& lut = ClarityV5Lut::instance();
    const auto& toPP = targetToProPhotoMatrix(targetGamut);
    const float m00 = toPP[0][0], m01 = toPP[0][1], m02 = toPP[0][2];
    const float m10 = toPP[1][0], m11 = toPP[1][1], m12 = toPP[1][2];
    const float invGray = 1.0f / K::kGray;
    std::vector<AreaSpan1D> xSpans(static_cast<size_t>(aw));
    for (int ox = 0; ox < aw; ++ox) xSpans[size_t(ox)] = computeAreaSpan1D(ox, width, aw);
    std::vector<AreaSpan1D> ySpans(static_cast<size_t>(ah));
    for (int oy = 0; oy < ah; ++oy) ySpans[size_t(oy)] = computeAreaSpan1D(oy, height, ah);

    parallelRowRanges(ah, aw, [&](int oyBegin, int oyEnd) {
        std::vector<float> rowL(static_cast<size_t>(width));
        std::vector<float> rowE(static_cast<size_t>(width));
        int cachedRow = -1;
        auto fillSrcRow = [&](int iy) {
            if (iy == cachedRow) return;
            cachedRow = iy;
            const RGB* src = pixels + size_t(iy) * size_t(width);
            for (int ix = 0; ix < width; ++ix) {
                const RGB enc = src[ix];
                if (!finiteRgb(enc)) {
                    rowL[size_t(ix)] = std::log2(K::kOffsetD * invGray);
                    rowE[size_t(ix)] = 0.0f;
                    continue;
                }
                const float lr = decodeClarityFast(srgbLut, enc.r);
                const float lg = decodeClarityFast(srgbLut, enc.g);
                const float lb = decodeClarityFast(srgbLut, enc.b);
                const float ppr = std::max(0.0f, m00 * lr + m01 * lg + m02 * lb);
                const float ppg = std::max(0.0f, m10 * lr + m11 * lg + m12 * lb);
                const float y = K::kLumaR * ppr + K::kLumaG * ppg;
                rowL[size_t(ix)] = std::log2((lut.evalUnroll(y) + K::kOffsetD) * invGray);
                rowE[size_t(ix)] = srgbLut.encode(std::clamp(y, 0.0f, 1.0f));
            }
        };

        std::vector<double> accL(static_cast<size_t>(aw), 0.0);
        std::vector<double> accE(static_cast<size_t>(aw), 0.0);
        for (int oy = oyBegin; oy < oyEnd; ++oy) {
            checkProcessingCancellation();
            const AreaSpan1D& ys = ySpans[size_t(oy)];
            float* dstL = outL.data() + size_t(oy) * size_t(aw);
            float* dstE = outE.data() + size_t(oy) * size_t(aw);
            std::fill(accL.begin(), accL.end(), 0.0);
            std::fill(accE.begin(), accE.end(), 0.0);
            for (int iy = ys.begin; iy < ys.end; ++iy) {
                const double wy = (ys.end - ys.begin == 1) ? 1.0
                    : (iy == ys.begin ? double(ys.wFirst) : (iy == ys.end - 1 ? double(ys.wLast) : 1.0));
                if (!(wy > 0.0)) continue;
                fillSrcRow(iy);
                for (int ox = 0; ox < aw; ++ox) {
                    const AreaSpan1D& xs = xSpans[size_t(ox)];
                    double sumL = 0.0, sumE = 0.0;
                    if (xs.end - xs.begin == 1) {
                        sumL = double(rowL[size_t(xs.begin)]);
                        sumE = double(rowE[size_t(xs.begin)]);
                    } else {
                        sumL = double(xs.wFirst) * double(rowL[size_t(xs.begin)]);
                        sumE = double(xs.wFirst) * double(rowE[size_t(xs.begin)]);
                        for (int ix = xs.begin + 1; ix < xs.end - 1; ++ix) {
                            sumL += double(rowL[size_t(ix)]);
                            sumE += double(rowE[size_t(ix)]);
                        }
                        sumL += double(xs.wLast) * double(rowL[size_t(xs.end - 1)]);
                        sumE += double(xs.wLast) * double(rowE[size_t(xs.end - 1)]);
                        sumL *= double(xs.invSum);
                        sumE *= double(xs.invSum);
                    }
                    accL[size_t(ox)] += wy * sumL;
                    accE[size_t(ox)] += wy * sumE;
                }
            }
            for (int ox = 0; ox < aw; ++ox) {
                dstL[ox] = static_cast<float>(accL[size_t(ox)] * double(ys.invSum));
                dstE[ox] = static_cast<float>(accE[size_t(ox)] * double(ys.invSum));
            }
        }
    });
}

// Fast portable auto-vectorizable exp(-x) for x >= 0 (max rel err < 2e-7).
inline float fastExpNeg(float x) noexcept {
    if (!(x < 87.3365f)) return 0.0f;
    const float z = -x * 1.4426950408889634f; // in (-126, 0]
    const int n = static_cast<int>(z - 0.5f);
    const float f = z - static_cast<float>(n); // in [-0.5, 0.5]
    const float p = ((((0.00133335581f * f + 0.00961812911f) * f + 0.05550410866f) * f +
                      0.24022650696f) * f + 0.69314718056f) * f + 1.0f;
    const uint32_t bits = static_cast<uint32_t>(n + 127) << 23u;
    float pow2n = 0.0f;
    std::memcpy(&pow2n, &bits, sizeof(float));
    return p * pow2n;
}

// Separable 5-tap [1,4,6,4,1]/16 Gaussian downsample (mode='nearest', [::2, ::2]).
// Caller provides pre-sized dst ((w+1)/2 * (h+1)/2) and tmp ((w+1)/2 * h).
void pyrDown5Raw(const float* src, int w, int h, float* dst, float* tmp) noexcept {
    const int nw = (w + 1) / 2;
    const int nh = (h + 1) / 2;
    for (int y = 0; y < h; ++y) {
        const float* s = src + size_t(y) * size_t(w);
        float* t = tmp + size_t(y) * size_t(nw);
        if (nw <= 2) {
            for (int ox = 0; ox < nw; ++ox) {
                const int x = ox * 2;
                t[ox] = (s[std::max(0, x - 2)] + 4.0f * s[std::max(0, x - 1)] + 6.0f * s[x] +
                         4.0f * s[std::min(w - 1, x + 1)] + s[std::min(w - 1, x + 2)]) * 0.0625f;
            }
        } else {
            t[0] = (5.0f * s[0] + 6.0f * s[0] + 4.0f * s[1] + s[std::min(w - 1, 2)]) * 0.0625f;
            const int endOx = nw - 1;
            for (int ox = 1; ox < endOx; ++ox) {
                const int x = ox * 2;
                t[ox] = (s[x - 2] + 4.0f * s[x - 1] + 6.0f * s[x] + 4.0f * s[x + 1] + s[x + 2]) * 0.0625f;
            }
            const int xl = endOx * 2;
            t[endOx] = (s[xl - 2] + 4.0f * s[xl - 1] + 6.0f * s[xl] +
                        4.0f * s[std::min(w - 1, xl + 1)] + s[std::min(w - 1, xl + 2)]) * 0.0625f;
        }
    }
    for (int oy = 0; oy < nh; ++oy) {
        const int y = oy * 2;
        const float* r0 = tmp + size_t(std::max(0, y - 2)) * size_t(nw);
        const float* r1 = tmp + size_t(std::max(0, y - 1)) * size_t(nw);
        const float* r2 = tmp + size_t(y) * size_t(nw);
        const float* r3 = tmp + size_t(std::min(h - 1, y + 1)) * size_t(nw);
        const float* r4 = tmp + size_t(std::min(h - 1, y + 2)) * size_t(nw);
        float* d = dst + size_t(oy) * size_t(nw);
        for (int ox = 0; ox < nw; ++ox) {
            d[ox] = (r0[ox] + 4.0f * r1[ox] + 6.0f * r2[ox] + 4.0f * r3[ox] + r4[ox]) * 0.0625f;
        }
    }
}

// Exact cl_ll.up: zero-insertion [::2, ::2] + 5-tap mode='constant' divided by normalized mask.
// Caller provides pre-sized dst (dw * dh) and tmp (dw * sh).
void pyrUp5Raw(const float* src, int sw, int sh, int dw, int dh, float* dst, float* tmp) noexcept {
    constexpr float kInv7 = 1.0f / 7.0f;
    for (int sy = 0; sy < sh; ++sy) {
        const float* s = src + size_t(sy) * size_t(sw);
        float* t = tmp + size_t(sy) * size_t(dw);
        if (sw <= 2 || dw <= 4) {
            for (int dx = 0; dx < dw; ++dx) {
                const int i = dx >> 1;
                if ((dx & 1) == 0) {
                    float sum = 6.0f * s[i], wt = 6.0f;
                    if (i > 0) { sum += s[i - 1]; wt += 1.0f; }
                    if (i + 1 < sw) { sum += s[i + 1]; wt += 1.0f; }
                    t[dx] = sum / wt;
                } else {
                    t[dx] = (i + 1 < sw) ? (0.5f * (s[i] + s[i + 1])) : s[i];
                }
            }
        } else {
            t[0] = (6.0f * s[0] + s[1]) * kInv7;
            t[1] = 0.5f * (s[0] + s[1]);
            const int endI = sw - 1;
            for (int i = 1; i < endI; ++i) {
                t[i * 2] = (s[i - 1] + 6.0f * s[i] + s[i + 1]) * 0.125f;
                t[i * 2 + 1] = 0.5f * (s[i] + s[i + 1]);
            }
            const int lastEven = endI * 2;
            if (lastEven < dw) t[lastEven] = (s[endI - 1] + 6.0f * s[endI]) * kInv7;
            if (lastEven + 1 < dw) t[lastEven + 1] = s[endI];
        }
    }
    for (int dy = 0; dy < dh; ++dy) {
        float* d = dst + size_t(dy) * size_t(dw);
        const int i = dy >> 1;
        if ((dy & 1) == 0) {
            const float* rC = tmp + size_t(i) * size_t(dw);
            const bool hasL = (i > 0), hasR = (i + 1 < sh);
            if (hasL && hasR) {
                const float* rL = tmp + size_t(i - 1) * size_t(dw);
                const float* rR = tmp + size_t(i + 1) * size_t(dw);
                for (int dx = 0; dx < dw; ++dx) d[dx] = (rL[dx] + 6.0f * rC[dx] + rR[dx]) * 0.125f;
            } else if (hasL) {
                const float* rL = tmp + size_t(i - 1) * size_t(dw);
                for (int dx = 0; dx < dw; ++dx) d[dx] = (rL[dx] + 6.0f * rC[dx]) * kInv7;
            } else if (hasR) {
                const float* rR = tmp + size_t(i + 1) * size_t(dw);
                for (int dx = 0; dx < dw; ++dx) d[dx] = (6.0f * rC[dx] + rR[dx]) * kInv7;
            } else {
                std::memcpy(d, rC, size_t(dw) * sizeof(float));
            }
        } else {
            const float* r0 = tmp + size_t(i) * size_t(dw);
            if (i + 1 < sh) {
                const float* r1 = tmp + size_t(i + 1) * size_t(dw);
                for (int dx = 0; dx < dw; ++dx) d[dx] = 0.5f * (r0[dx] + r1[dx]);
            } else {
                std::memcpy(d, r0, size_t(dw) * sizeof(float));
            }
        }
    }
}

void box3x3Nearest(const float* src, float* tmp, float* dst, int w, int h) noexcept {
    constexpr float kInv3 = 1.0f / 3.0f;
    for (int y = 0; y < h; ++y) {
        const float* s = src + size_t(y) * size_t(w);
        float* t = tmp + size_t(y) * size_t(w);
        if (w <= 2) {
            for (int x = 0; x < w; ++x)
                t[x] = (s[std::max(0, x - 1)] + s[x] + s[std::min(w - 1, x + 1)]) * kInv3;
        } else {
            t[0] = (2.0f * s[0] + s[1]) * kInv3;
            for (int x = 1; x < w - 1; ++x) t[x] = (s[x - 1] + s[x] + s[x + 1]) * kInv3;
            t[w - 1] = (s[w - 2] + 2.0f * s[w - 1]) * kInv3;
        }
    }
    for (int y = 0; y < h; ++y) {
        const float* r0 = tmp + size_t(std::max(0, y - 1)) * size_t(w);
        const float* r1 = tmp + size_t(y) * size_t(w);
        const float* r2 = tmp + size_t(std::min(h - 1, y + 1)) * size_t(w);
        float* d = dst + size_t(y) * size_t(w);
        for (int x = 0; x < w; ++x) d[x] = (r0[x] + r1[x] + r2[x]) * kInv3;
    }
}

void gaussianBlurNearest(const float* src, float* dst, int w, int h, float sigma) {
    const size_t n = size_t(w) * size_t(h);
    const int radius = (sigma > 1.0e-6f) ? static_cast<int>(K::kNegTruncate * sigma + 0.5f) : 0;
    if (radius <= 0) {
        std::memcpy(dst, src, n * sizeof(float));
        return;
    }
    const int taps = 2 * radius + 1;
    std::vector<float> kernel(static_cast<size_t>(taps));
    const double inv2s2 = 0.5 / (double(sigma) * double(sigma));
    double sumW = 0.0;
    for (int k = -radius; k <= radius; ++k) {
        const double wt = std::exp(-double(k * k) * inv2s2);
        kernel[size_t(k + radius)] = static_cast<float>(wt);
        sumW += wt;
    }
    const float invSum = static_cast<float>(1.0 / std::max(sumW, 1.0e-12));
    for (float& wt : kernel) wt *= invSum;

    std::vector<float> tmp(n);
    const int parCols = std::max(w, 1024);
    parallelRowRanges(h, parCols, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            simd::convolveRowHorizontal(src + size_t(y) * size_t(w), tmp.data() + size_t(y) * size_t(w), w, kernel.data(), radius);
        }
    });
    parallelRowRanges(h, parCols, [&](int y0, int y1) {
        std::vector<const float*> rowPtrs(static_cast<size_t>(taps));
        for (int y = y0; y < y1; ++y) {
            for (int k = -radius; k <= radius; ++k) {
                rowPtrs[size_t(k + radius)] = tmp.data() + size_t(std::clamp(y + k, 0, h - 1)) * size_t(w);
            }
            simd::convolveRowVertical(rowPtrs.data(), dst + size_t(y) * size_t(w), w, kernel.data(), taps);
        }
    });
}

void accumulateLocalLaplacianLevels(
    const std::array<std::vector<float>, K::kLevels + 1>& G,
    const std::array<int, K::kLevels + 1>& lw,
    const std::array<int, K::kLevels + 1>& lh,
    float minL,
    float maxL,
    std::array<std::vector<float>, K::kLevels>& acc
) {
    const size_t n = size_t(lw[0]) * size_t(lh[0]);
    const int n0 = static_cast<int>(std::floor(double(minL) / double(K::kStep)));
    const int n1 = static_cast<int>(std::ceil(double(maxL) / double(K::kStep)));
    const int numSteps = std::max(1, n1 - n0 + 1);
    const float invStep = 1.0f / K::kStep;
    const float inv2s2_2 = 0.5f / (K::kSigmas[2] * K::kSigmas[2]);
    const float inv2s2_3 = 0.5f / (K::kSigmas[3] * K::kSigmas[3]);

    // Flat per-level offsets inside one contiguous accumulator & scratch block per fixed group.
    std::array<size_t, K::kLevels + 2> lvlOff{};
    for (int l = 0; l <= K::kLevels; ++l) lvlOff[size_t(l + 1)] = lvlOff[size_t(l)] + size_t(lw[size_t(l)]) * size_t(lh[size_t(l)]);
    const size_t accTotal = lvlOff[K::kLevels];
    const size_t r1Tail = lvlOff[K::kLevels + 1] - n;
    const size_t l1Count = size_t(lw[1]) * size_t(lh[1]);
    const size_t tmpCount = std::max(size_t(lw[0]) * size_t(lh[1]), size_t(lw[1]) * size_t(lh[0]));
    const size_t scratchStride = n * 3u + l1Count + r1Tail + tmpCount;

    // Fixed group count (independent of CPU thread count) guarantees bit-exact determinism.
    constexpr int kFixedGroups = 8;
    const int numGroups = (numSteps >= 4 && n >= 4096u) ? std::min(numSteps, kFixedGroups) : 1;
    std::vector<float> partials(size_t(numGroups) * accTotal, 0.0f);
    std::vector<float> scratchAll(size_t(numGroups) * scratchStride);

    auto runGroup = [&](int gi) {
        const int sBegin = (gi * numSteps) / numGroups;
        const int sEnd = ((gi + 1) * numSteps) / numGroups;
        float* const localAccBase = partials.data() + size_t(gi) * accTotal;
        float* const sb = scratchAll.data() + size_t(gi) * scratchStride;
        float* const remap0 = sb;
        float* const remap1 = remap0 + n;
        float* const upBuf = remap1 + n;
        float* const r0_1 = upBuf + n;
        float* const r1Base = r0_1 + l1Count;
        float* const scratchTmp = r1Base + r1Tail;
        const float* const g0Data = G[0].data();

        for (int si = sBegin; si < sEnd; ++si) {
            checkProcessingCancellation();
            const float g0 = static_cast<float>(double(n0 + si) * double(K::kStep));
            float k0[4], k1[4];
            for (int s = 0; s < 4; ++s) {
                k0[s] = interpPiecewise(g0, K::kRefNodes.data(), K::kCoef[0][size_t(s)].data(), 5);
                k1[s] = interpPiecewise(g0, K::kRefNodes.data(), K::kCoef[1][size_t(s)].data(), 5);
            }
            const float k00 = k0[0], k01 = k0[1], k02 = k0[2], k03 = k0[3];
            const float k10 = k1[0], k11 = k1[1], k12 = k1[2], k13 = k1[3];
            for (size_t i = 0; i < n; ++i) {
                const float d = g0Data[i] - g0;
                const float d2 = d * d;
                const float e2 = fastExpNeg(d2 * inv2s2_2);
                const float e3 = fastExpNeg(d2 * inv2s2_3);
                const float e2sq = e2 * e2;
                const float e1 = e2sq * e2sq;
                const float e1sq = e1 * e1;
                const float e0 = e1sq * e1sq;
                remap0[i] = d * (k00 * e0 + k01 * e1 + k02 * e2 + k03 * e3);
                remap1[i] = d * (k10 * e0 + k11 * e1 + k12 * e2 + k13 * e3);
            }
            pyrDown5Raw(remap0, lw[0], lh[0], r0_1, scratchTmp);
            pyrUp5Raw(r0_1, lw[1], lh[1], lw[0], lh[0], upBuf, scratchTmp);
            float* const dst0 = localAccBase;
            for (size_t i = 0; i < n; ++i) {
                const float w = std::max(0.0f, 1.0f - std::abs(g0Data[i] - g0) * invStep);
                dst0[i] += w * (remap0[i] - upBuf[i]);
            }
            const float* rPrev = remap1;
            for (int l = 0; l < K::kLevels; ++l) {
                float* const rNext = r1Base + (lvlOff[size_t(l + 1)] - n);
                pyrDown5Raw(rPrev, lw[size_t(l)], lh[size_t(l)], rNext, scratchTmp);
                rPrev = rNext;
            }
            for (int l = 1; l < K::kLevels; ++l) {
                const int cw = lw[size_t(l)], ch = lh[size_t(l)];
                const size_t cn = size_t(cw) * size_t(ch);
                const float* const rl = r1Base + (lvlOff[size_t(l)] - n);
                const float* const rl1 = r1Base + (lvlOff[size_t(l + 1)] - n);
                pyrUp5Raw(rl1, lw[size_t(l + 1)], lh[size_t(l + 1)], cw, ch, upBuf, scratchTmp);
                const float* const gl = G[size_t(l)].data();
                float* const dstL = localAccBase + lvlOff[size_t(l)];
                for (size_t i = 0; i < cn; ++i) {
                    const float w = std::max(0.0f, 1.0f - std::abs(gl[i] - g0) * invStep);
                    dstL[i] += w * (rl[i] - upBuf[i]);
                }
            }
        }
    };

    if (numGroups <= 1) {
        runGroup(0);
    } else {
        parallelRowRanges(numGroups, 16384, [&](int gBegin, int gEnd) {
            for (int gi = gBegin; gi < gEnd; ++gi) runGroup(gi);
        });
    }
    // Fixed-order reduction across groups gi = 0..numGroups-1 -> thread-count-independent output.
    for (int gi = 0; gi < numGroups; ++gi) {
        const float* const srcBase = partials.data() + size_t(gi) * accTotal;
        for (int l = 0; l < K::kLevels; ++l) {
            float* const dstL = acc[size_t(l)].data();
            const float* const srcL = srcBase + lvlOff[size_t(l)];
            const size_t cn = acc[size_t(l)].size();
            for (size_t i = 0; i < cn; ++i) dstL[i] += srcL[i];
        }
    }
}

} // namespace

void buildClarityV5FieldFromSmall(
    const float* smallL,
    const float* smallE,
    int aw,
    int ah,
    TargetGamut targetGamut,
    ClarityField& outField
) {
    if (!smallL || !smallE || aw <= 0 || ah <= 0) {
        outField = {};
        return;
    }
    const size_t n = size_t(aw) * size_t(ah);
    std::array<int, K::kLevels + 1> lw{}, lh{};
    std::array<std::vector<float>, K::kLevels + 1> G;
    lw[0] = aw; lh[0] = ah;
    G[0].assign(smallL, smallL + n);
    float minL = G[0][0], maxL = G[0][0];
    double sumL = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const float v = std::isfinite(G[0][i]) ? G[0][i] : 0.0f;
        G[0][i] = v;
        if (v < minL) minL = v;
        if (v > maxL) maxL = v;
        sumL += double(v);
    }
    const size_t pyrTmpCap = std::max(size_t((aw + 1) / 2) * size_t(ah), size_t(aw) * size_t((ah + 1) / 2));
    std::vector<float> downTmp(pyrTmpCap);
    for (int l = 0; l < K::kLevels; ++l) {
        lw[size_t(l + 1)] = (lw[size_t(l)] + 1) / 2;
        lh[size_t(l + 1)] = (lh[size_t(l)] + 1) / 2;
        G[size_t(l + 1)].resize(size_t(lw[size_t(l + 1)]) * size_t(lh[size_t(l + 1)]));
        pyrDown5Raw(G[size_t(l)].data(), lw[size_t(l)], lh[size_t(l)], G[size_t(l + 1)].data(), downTmp.data());
    }
    std::array<std::vector<float>, K::kLevels> acc;
    for (int l = 0; l < K::kLevels; ++l) acc[size_t(l)].assign(size_t(lw[size_t(l)]) * size_t(lh[size_t(l)]), 0.0f);
    accumulateLocalLaplacianLevels(G, lw, lh, minL, maxL, acc);

    // 3. Reconstruct D0 coarse-to-fine (coarsest residual not added).
    std::vector<float> o(n), upBuf(n);
    std::memcpy(o.data(), acc[K::kLevels - 1].data(), acc[K::kLevels - 1].size() * sizeof(float));
    for (int l = K::kLevels - 2; l >= 0; --l) {
        const size_t cn = size_t(lw[size_t(l)]) * size_t(lh[size_t(l)]);
        pyrUp5Raw(o.data(), lw[size_t(l + 1)], lh[size_t(l + 1)], lw[size_t(l)], lh[size_t(l)], upBuf.data(), downTmp.data());
        const float* al = acc[size_t(l)].data();
        for (size_t i = 0; i < cn; ++i) upBuf[i] += al[i];
        o.swap(upBuf);
    }

    // 4. Add global tone curve D = D0 + curve(L - mean(L)).
    const float meanL = static_cast<float>(sumL / double(n));
    for (size_t i = 0; i < n; ++i) {
        o[i] += interpPiecewise(G[0][i] - meanL, K::kCurveX.data(), K::kCurveY.data(), 8);
    }

    // 5. Local 3x3 linear fit D ≈ a*L + b, then 3x3 mean on a and b.
    std::vector<float> mi(n), md(n), mLL(n), mLD(n), a0(n), b0(n), tmpBox(n);
    box3x3Nearest(G[0].data(), tmpBox.data(), mi.data(), aw, ah);
    box3x3Nearest(o.data(), tmpBox.data(), md.data(), aw, ah);
    for (size_t i = 0; i < n; ++i) {
        a0[i] = G[0][i] * G[0][i];
        b0[i] = G[0][i] * o[i];
    }
    box3x3Nearest(a0.data(), tmpBox.data(), mLL.data(), aw, ah);
    box3x3Nearest(b0.data(), tmpBox.data(), mLD.data(), aw, ah);
    for (size_t i = 0; i < n; ++i) {
        const float varL = std::max(0.0f, mLL[i] - mi[i] * mi[i]);
        const float a = (mLD[i] - mi[i] * md[i]) / (varL + K::kGuidedEps);
        a0[i] = a;
        b0[i] = md[i] - a * mi[i];
    }
    outField.medium.resize(n);
    outField.residual.resize(n);
    box3x3Nearest(a0.data(), tmpBox.data(), outField.medium.data(), aw, ah);
    box3x3Nearest(b0.data(), tmpBox.data(), outField.residual.data(), aw, ah);

    // 6. Negative blur field m = Gaussian(smallE, sigma = 0.012 * max(aw, ah)).
    std::vector<float> cleanE(n);
    for (size_t i = 0; i < n; ++i) {
        cleanE[i] = std::isfinite(smallE[i]) ? std::clamp(smallE[i], 0.0f, 1.0f) : 0.0f;
    }
    outField.negBlur.resize(n);
    gaussianBlurNearest(cleanE.data(), outField.negBlur.data(), aw, ah, K::kNegSigmaRatio * float(std::max(aw, ah)));

    outField.version = ProcessingVersion::BasicV5;
    outField.targetGamut = targetGamut;
    outField.width = aw;
    outField.height = ah;
    ++outField.builds;
}

const ClarityField& resolveClarityV5Field(
    const RGB* pixels, int width, int height, ClarityField* cache,
    int sourceWidth, int sourceHeight, TargetGamut targetGamut, ClarityField& scratch
) {
    auto& state = cache ? *cache : scratch;
    if (!pixels || width <= 0 || height <= 0) {
        if (!cache) scratch = {};
        return state;
    }
    if (sourceWidth <= 0 || sourceHeight <= 0) { sourceWidth = width; sourceHeight = height; }
    const auto [aw, ah] = clarityV5SmallSize(width, height);
    std::vector<float> smallL, smallE;
    clarityV5DownsampleCpu(pixels, width, height, targetGamut, aw, ah, smallL, smallE);

    // Hash smallL + smallE + gamut + version (fast: <= 384x384x2 floats).
    uint64_t key = 14695981039346656037ull;
    auto mixBytes = [&](const float* ptr, size_t count) noexcept {
        const auto* bytes = reinterpret_cast<const uint8_t*>(ptr);
        const size_t nBytes = count * sizeof(float);
        for (size_t i = 0; i < nBytes; ++i) {
            key ^= bytes[i];
            key *= 1099511628211ull;
        }
    };
    mixBytes(smallL.data(), smallL.size());
    mixBytes(smallE.data(), smallE.size());
    key = (key ^ static_cast<uint64_t>(targetGamut)) * 1099511628211ull;
    key = (key ^ static_cast<uint64_t>(ProcessingVersion::BasicV5)) * 1099511628211ull;
    if (key == 0) key = 1ull;

    const size_t n = size_t(aw) * size_t(ah);
    if (state.empty() || state.version != ProcessingVersion::BasicV5 ||
        state.targetGamut != targetGamut || state.fingerprint != key ||
        state.width != aw || state.height != ah ||
        state.medium.size() != n || state.residual.size() != n || state.negBlur.size() != n) {
        buildClarityV5FieldFromSmall(smallL.data(), smallE.data(), aw, ah, targetGamut, state);
        state.fingerprint = key;
        state.sourceWidth = sourceWidth;
        state.sourceHeight = sourceHeight;
        state.workingWidth = width;
        state.workingHeight = height;
    }
    return state;
}

ClarityField buildClarityV5Field(
    const RGB* pixels, int width, int height, int sourceWidth, int sourceHeight, TargetGamut targetGamut
) {
    ClarityField field;
    if (!pixels || width <= 0 || height <= 0) return field;
    resolveClarityV5Field(pixels, width, height, &field, sourceWidth, sourceHeight, targetGamut, field);
    return field;
}

RGB applyClarityV5Pixel(
    const RGB& enc, float aVal, float bVal, float mVal,
    float amount, float scaledAmt, TargetGamut targetGamut
) noexcept {
    if (!finiteRgb(enc) || amount == 0.0f || scaledAmt == 0.0f) return enc;
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    const auto& lut = ClarityV5Lut::instance();
    const auto& toPP = targetToProPhotoMatrix(targetGamut);
    const auto& fromPP = proPhotoToTargetMatrix(targetGamut);
    const bool bounded = inGamutRgb(enc);
    const float lr = bounded ? srgbLut.decode(enc.r) : decodeClarityFast(srgbLut, enc.r);
    const float lg = bounded ? srgbLut.decode(enc.g) : decodeClarityFast(srgbLut, enc.g);
    const float lb = bounded ? srgbLut.decode(enc.b) : decodeClarityFast(srgbLut, enc.b);
    const float ppr = std::max(0.0f, toPP[0][0] * lr + toPP[0][1] * lg + toPP[0][2] * lb);
    const float ppg = std::max(0.0f, toPP[1][0] * lr + toPP[1][1] * lg + toPP[1][2] * lb);
    const float ppb = std::max(0.0f, toPP[2][0] * lr + toPP[2][1] * lg + toPP[2][2] * lb);
    const float y = K::kLumaR * ppr + K::kLumaG * ppg;
    constexpr float kInvGray = 1.0f / K::kGray;
    const float Ly = std::log2((lut.evalUnroll(y) + K::kOffsetD) * kInvGray);

    float dL = 0.0f;
    if (amount > 0.0f) {
        dL = scaledAmt * (aVal * Ly + bVal);
    } else {
        const float e = srgbLut.encode(std::clamp(y, 0.0f, 1.0f));
        const float w = clarityV5NegWeight(e);
        const float e2 = std::clamp(e + scaledAmt * (e - mVal) * w, 0.0f, 1.0f);
        const float y2 = srgbLut.decode(e2);
        dL = std::log2((lut.evalUnroll(y2) + K::kOffsetD) * kInvGray) - Ly;
    }
    const float scale = std::exp2(std::clamp(dL, -20.0f, 20.0f));
    const float u0 = std::max(0.0f, (lut.evalUnroll(ppr) + K::kOffsetD) * scale - K::kOffsetD);
    const float u1 = std::max(0.0f, (lut.evalUnroll(ppg) + K::kOffsetD) * scale - K::kOffsetD);
    const float u2 = std::max(0.0f, (lut.evalUnroll(ppb) + K::kOffsetD) * scale - K::kOffsetD);
    float nr, ng, nb;
    recompressRgbFast(u0, u1, u2, nr, ng, nb);
    float or0 = fromPP[0][0] * nr + fromPP[0][1] * ng + fromPP[0][2] * nb;
    float og0 = fromPP[1][0] * nr + fromPP[1][1] * ng + fromPP[1][2] * nb;
    float ob0 = fromPP[2][0] * nr + fromPP[2][1] * ng + fromPP[2][2] * nb;
    if (bounded) {
        or0 = std::clamp(or0, 0.0f, 1.0f);
        og0 = std::clamp(og0, 0.0f, 1.0f);
        ob0 = std::clamp(ob0, 0.0f, 1.0f);
        return RGB(std::clamp(srgbLut.encode(or0), 0.0f, 1.0f),
                   std::clamp(srgbLut.encode(og0), 0.0f, 1.0f),
                   std::clamp(srgbLut.encode(ob0), 0.0f, 1.0f));
    }
    return RGB(encodeClarityFast(srgbLut, or0),
               encodeClarityFast(srgbLut, og0),
               encodeClarityFast(srgbLut, ob0));
}

void applyClarityV5RowWithField(
    const RGB* srcRow, RGB* dstRow, int imgWidth, int y, int imgHeight,
    float amount, const ClarityField& field, const SubRectMap& roiMap
) noexcept {
    if (amount == 0.0f || imgWidth <= 0 || imgHeight <= 0 || field.empty()) {
        if (srcRow != dstRow && imgWidth > 0) std::memcpy(dstRow, srcRow, size_t(imgWidth) * sizeof(RGB));
        return;
    }
    const float scaledAmt = clarityV5Amount(amount);
    if (scaledAmt == 0.0f) {
        if (srcRow != dstRow) std::memcpy(dstRow, srcRow, size_t(imgWidth) * sizeof(RGB));
        return;
    }
    const int fw = field.width, fh = field.height;
    const bool hasRoi = roiMap.active();
    float ay = hasRoi
        ? float(roiMap.sourceY0 + (double(y) + 0.5) * roiMap.sourceSpanY / double(imgHeight)) * float(fh) / float(roiMap.fullHeight) - 0.5f
        : (float(y) + 0.5f) * float(fh) / float(imgHeight) - 0.5f;
    ay = std::clamp(ay, 0.0f, float(fh - 1));
    const int y0 = int(ay), y1 = std::min(y0 + 1, fh - 1);
    const float dy = ay - float(y0), omdy = 1.0f - dy;

    const bool isPos = amount > 0.0f;
    const float* aRow0 = isPos ? (field.medium.data() + size_t(y0) * size_t(fw)) : nullptr;
    const float* aRow1 = isPos ? (field.medium.data() + size_t(y1) * size_t(fw)) : nullptr;
    const float* bRow0 = isPos ? (field.residual.data() + size_t(y0) * size_t(fw)) : nullptr;
    const float* bRow1 = isPos ? (field.residual.data() + size_t(y1) * size_t(fw)) : nullptr;
    const float* mRow0 = isPos ? nullptr : (field.negBlur.data() + size_t(y0) * size_t(fw));
    const float* mRow1 = isPos ? nullptr : (field.negBlur.data() + size_t(y1) * size_t(fw));

    const float maxAx = float(fw - 1);
    const double xStart = hasRoi
        ? (roiMap.sourceX0 + 0.5 * roiMap.sourceSpanX / double(imgWidth)) * double(fw) / double(roiMap.fullWidth) - 0.5
        : 0.5 * double(fw) / double(imgWidth) - 0.5;
    const double xStep = hasRoi
        ? (roiMap.sourceSpanX / double(imgWidth)) * double(fw) / double(roiMap.fullWidth)
        : double(fw) / double(imgWidth);

    const TargetGamut gamut = field.targetGamut;
    for (int x = 0; x < imgWidth; ++x) {
        const float ax = std::clamp(static_cast<float>(xStart + double(x) * xStep), 0.0f, maxAx);
        const int x0 = int(ax), x1 = std::min(x0 + 1, fw - 1);
        const float dx = ax - float(x0), omdx = 1.0f - dx;
        float aVal = 0.0f, bVal = 0.0f, mVal = 0.0f;
        if (isPos) {
            aVal = omdy * (omdx * aRow0[x0] + dx * aRow0[x1]) + dy * (omdx * aRow1[x0] + dx * aRow1[x1]);
            bVal = omdy * (omdx * bRow0[x0] + dx * bRow0[x1]) + dy * (omdx * bRow1[x0] + dx * bRow1[x1]);
        } else {
            mVal = omdy * (omdx * mRow0[x0] + dx * mRow0[x1]) + dy * (omdx * mRow1[x0] + dx * mRow1[x1]);
        }
        dstRow[x] = applyClarityV5Pixel(srcRow[x], aVal, bVal, mVal, amount, scaledAmt, gamut);
    }
}

} // namespace sony2fuji
