#include "domain/effects/photo_clarity_v5.h"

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
    const double sx = double(width) / double(aw);
    const double sy = double(height) / double(ah);
    const double invArea = 1.0 / (sx * sy);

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
                const float lr = srgbLut.decode(enc.r);
                const float lg = srgbLut.decode(enc.g);
                const float lb = srgbLut.decode(enc.b);
                const float ppr = std::max(0.0f, m00 * lr + m01 * lg + m02 * lb);
                const float ppg = std::max(0.0f, m10 * lr + m11 * lg + m12 * lb);
                const float y = K::kLumaR * ppr + K::kLumaG * ppg;
                rowL[size_t(ix)] = std::log2((lut.evalUnroll(y) + K::kOffsetD) * invGray);
                rowE[size_t(ix)] = srgbLut.encode(std::clamp(y, 0.0f, 1.0f));
            }
        };

        for (int oy = oyBegin; oy < oyEnd; ++oy) {
            checkProcessingCancellation();
            const double top = double(oy) * sy;
            const double bottom = double(oy + 1) * sy;
            const int iy0 = std::max(0, static_cast<int>(std::floor(top)));
            const int iy1 = std::min(height, static_cast<int>(std::ceil(bottom)));
            float* dstL = outL.data() + size_t(oy) * size_t(aw);
            float* dstE = outE.data() + size_t(oy) * size_t(aw);
            std::vector<double> accL(size_t(aw), 0.0);
            std::vector<double> accE(size_t(aw), 0.0);
            for (int iy = iy0; iy < iy1; ++iy) {
                const double wy = std::min(bottom, double(iy + 1)) - std::max(top, double(iy));
                if (!(wy > 0.0)) continue;
                fillSrcRow(iy);
                for (int ox = 0; ox < aw; ++ox) {
                    const double left = double(ox) * sx;
                    const double right = double(ox + 1) * sx;
                    const int ix0 = std::max(0, static_cast<int>(std::floor(left)));
                    const int ix1 = std::min(width, static_cast<int>(std::ceil(right)));
                    double sumL = 0.0, sumE = 0.0;
                    for (int ix = ix0; ix < ix1; ++ix) {
                        const double wx = std::min(right, double(ix + 1)) - std::max(left, double(ix));
                        sumL += wx * double(rowL[size_t(ix)]);
                        sumE += wx * double(rowE[size_t(ix)]);
                    }
                    accL[size_t(ox)] += wy * sumL;
                    accE[size_t(ox)] += wy * sumE;
                }
            }
            for (int ox = 0; ox < aw; ++ox) {
                dstL[ox] = static_cast<float>(accL[size_t(ox)] * invArea);
                dstE[ox] = static_cast<float>(accE[size_t(ox)] * invArea);
            }
        }
    });
}

// Separable 5-tap [1,4,6,4,1]/16 Gaussian downsample (mode='nearest', [::2, ::2]).
void pyrDown5(const float* src, int w, int h, std::vector<float>& dst, std::vector<float>& tmp) {
    const int nw = (w + 1) / 2;
    const int nh = (h + 1) / 2;
    tmp.resize(size_t(nw) * size_t(h));
    for (int y = 0; y < h; ++y) {
        const float* s = src + size_t(y) * size_t(w);
        float* t = tmp.data() + size_t(y) * size_t(nw);
        for (int ox = 0; ox < nw; ++ox) {
            const int x = ox * 2;
            const int xm2 = std::max(0, x - 2), xm1 = std::max(0, x - 1);
            const int xp1 = std::min(w - 1, x + 1), xp2 = std::min(w - 1, x + 2);
            t[ox] = (s[xm2] + 4.0f * s[xm1] + 6.0f * s[x] + 4.0f * s[xp1] + s[xp2]) * 0.0625f;
        }
    }
    dst.resize(size_t(nw) * size_t(nh));
    for (int oy = 0; oy < nh; ++oy) {
        const int y = oy * 2;
        const float* r0 = tmp.data() + size_t(std::max(0, y - 2)) * size_t(nw);
        const float* r1 = tmp.data() + size_t(std::max(0, y - 1)) * size_t(nw);
        const float* r2 = tmp.data() + size_t(y) * size_t(nw);
        const float* r3 = tmp.data() + size_t(std::min(h - 1, y + 1)) * size_t(nw);
        const float* r4 = tmp.data() + size_t(std::min(h - 1, y + 2)) * size_t(nw);
        float* d = dst.data() + size_t(oy) * size_t(nw);
        for (int ox = 0; ox < nw; ++ox) {
            d[ox] = (r0[ox] + 4.0f * r1[ox] + 6.0f * r2[ox] + 4.0f * r3[ox] + r4[ox]) * 0.0625f;
        }
    }
}

// Exact cl_ll.up: zero-insertion [::2, ::2] + 5-tap mode='constant' divided by normalized mask.
void pyrUp5(const float* src, int sw, int sh, int dw, int dh, std::vector<float>& dst, std::vector<float>& tmp) {
    tmp.resize(size_t(dw) * size_t(sh));
    for (int sy = 0; sy < sh; ++sy) {
        const float* s = src + size_t(sy) * size_t(sw);
        float* t = tmp.data() + size_t(sy) * size_t(dw);
        for (int dx = 0; dx < dw; ++dx) {
            if ((dx & 1) == 0) {
                const int i = dx >> 1;
                float sum = 6.0f * s[i], wt = 6.0f;
                if (i > 0) { sum += s[i - 1]; wt += 1.0f; }
                if (i + 1 < sw) { sum += s[i + 1]; wt += 1.0f; }
                t[dx] = sum / wt;
            } else {
                const int i = dx >> 1;
                if (i + 1 < sw) t[dx] = 0.5f * (s[i] + s[i + 1]);
                else t[dx] = s[i];
            }
        }
    }
    dst.resize(size_t(dw) * size_t(dh));
    for (int dy = 0; dy < dh; ++dy) {
        float* d = dst.data() + size_t(dy) * size_t(dw);
        if ((dy & 1) == 0) {
            const int i = dy >> 1;
            const float* rC = tmp.data() + size_t(i) * size_t(dw);
            const bool hasL = (i > 0), hasR = (i + 1 < sh);
            const float* rL = hasL ? (tmp.data() + size_t(i - 1) * size_t(dw)) : nullptr;
            const float* rR = hasR ? (tmp.data() + size_t(i + 1) * size_t(dw)) : nullptr;
            const float invW = 1.0f / (6.0f + (hasL ? 1.0f : 0.0f) + (hasR ? 1.0f : 0.0f));
            for (int dx = 0; dx < dw; ++dx) {
                float sum = 6.0f * rC[dx];
                if (hasL) sum += rL[dx];
                if (hasR) sum += rR[dx];
                d[dx] = sum * invW;
            }
        } else {
            const int i = dy >> 1;
            const float* r0 = tmp.data() + size_t(i) * size_t(dw);
            if (i + 1 < sh) {
                const float* r1 = tmp.data() + size_t(i + 1) * size_t(dw);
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
        for (int x = 0; x < w; ++x) {
            const int xm = std::max(0, x - 1), xp = std::min(w - 1, x + 1);
            t[x] = (s[xm] + s[x] + s[xp]) * kInv3;
        }
    }
    for (int y = 0; y < h; ++y) {
        const float* r0 = tmp + size_t(std::max(0, y - 1)) * size_t(w);
        const float* r1 = tmp + size_t(y) * size_t(w);
        const float* r2 = tmp + size_t(std::min(h - 1, y + 1)) * size_t(w);
        float* d = dst + size_t(y) * size_t(w);
        for (int x = 0; x < w; ++x) {
            d[x] = (r0[x] + r1[x] + r2[x]) * kInv3;
        }
    }
}

void gaussianBlurNearest(const float* src, float* dst, int w, int h, float sigma) {
    const size_t n = size_t(w) * size_t(h);
    const int radius = (sigma > 1.0e-6f) ? static_cast<int>(K::kNegTruncate * sigma + 0.5f) : 0;
    if (radius <= 0) {
        std::memcpy(dst, src, n * sizeof(float));
        return;
    }
    std::vector<float> kernel(size_t(2 * radius + 1));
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
    for (int y = 0; y < h; ++y) {
        const float* s = src + size_t(y) * size_t(w);
        float* t = tmp.data() + size_t(y) * size_t(w);
        for (int x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int k = -radius; k <= radius; ++k) {
                acc += s[std::clamp(x + k, 0, w - 1)] * kernel[size_t(k + radius)];
            }
            t[x] = acc;
        }
    }
    for (int y = 0; y < h; ++y) {
        float* d = dst + size_t(y) * size_t(w);
        for (int x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int k = -radius; k <= radius; ++k) {
                acc += tmp[size_t(std::clamp(y + k, 0, h - 1)) * size_t(w) + size_t(x)] * kernel[size_t(k + radius)];
            }
            d[x] = acc;
        }
    }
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
    const std::array<float, 4> invTwoSigmaSq{{
        -0.5f / (K::kSigmas[0] * K::kSigmas[0]),
        -0.5f / (K::kSigmas[1] * K::kSigmas[1]),
        -0.5f / (K::kSigmas[2] * K::kSigmas[2]),
        -0.5f / (K::kSigmas[3] * K::kSigmas[3]),
    }};
    auto processStepRange = [&](int sBegin, int sEnd, std::array<std::vector<float>, K::kLevels>& localAcc) {
        std::vector<float> remap0(n), remap1(n);
        std::array<std::vector<float>, K::kLevels + 1> R1;
        std::vector<float> R0_1, upBuf, scratchTmp;
        for (int si = sBegin; si < sEnd; ++si) {
            checkProcessingCancellation();
            const float g0 = static_cast<float>(double(n0 + si) * double(K::kStep));
            float k0[4], k1[4];
            for (int s = 0; s < 4; ++s) {
                k0[s] = interpPiecewise(g0, K::kRefNodes.data(), K::kCoef[0][size_t(s)].data(), 5);
                k1[s] = interpPiecewise(g0, K::kRefNodes.data(), K::kCoef[1][size_t(s)].data(), 5);
            }
            const float* g0Data = G[0].data();
            for (size_t i = 0; i < n; ++i) {
                const float d = g0Data[i] - g0, d2 = d * d;
                const float e0 = std::exp(d2 * invTwoSigmaSq[0]), e1 = std::exp(d2 * invTwoSigmaSq[1]);
                const float e2 = std::exp(d2 * invTwoSigmaSq[2]), e3 = std::exp(d2 * invTwoSigmaSq[3]);
                remap0[i] = d * (k0[0] * e0 + k0[1] * e1 + k0[2] * e2 + k0[3] * e3);
                remap1[i] = d * (k1[0] * e0 + k1[1] * e1 + k1[2] * e2 + k1[3] * e3);
            }
            pyrDown5(remap0.data(), lw[0], lh[0], R0_1, scratchTmp);
            pyrUp5(R0_1.data(), lw[1], lh[1], lw[0], lh[0], upBuf, scratchTmp);
            float* dst0 = localAcc[0].data();
            for (size_t i = 0; i < n; ++i) {
                const float w = 1.0f - std::abs(g0Data[i] - g0) * invStep;
                if (w > 0.0f) dst0[i] += w * (remap0[i] - upBuf[i]);
            }
            R1[0].swap(remap1);
            for (int l = 0; l < K::kLevels; ++l) {
                pyrDown5(R1[size_t(l)].data(), lw[size_t(l)], lh[size_t(l)], R1[size_t(l + 1)], scratchTmp);
            }
            R1[0].swap(remap1);
            for (int l = 1; l < K::kLevels; ++l) {
                const int cw = lw[size_t(l)], ch = lh[size_t(l)];
                const size_t cn = size_t(cw) * size_t(ch);
                pyrUp5(R1[size_t(l + 1)].data(), lw[size_t(l + 1)], lh[size_t(l + 1)], cw, ch, upBuf, scratchTmp);
                const float* gl = G[size_t(l)].data(), *rl = R1[size_t(l)].data();
                float* dstL = localAcc[size_t(l)].data();
                for (size_t i = 0; i < cn; ++i) {
                    const float w = 1.0f - std::abs(gl[i] - g0) * invStep;
                    if (w > 0.0f) dstL[i] += w * (rl[i] - upBuf[i]);
                }
            }
        }
    };
    const int workerCount = (numSteps >= 4 && n >= 4096u) ? std::min(numSteps, 8) : 1;
    if (workerCount <= 1) { processStepRange(0, numSteps, acc); return; }
    std::vector<std::array<std::vector<float>, K::kLevels>> partials(static_cast<size_t>(workerCount));
    parallelRowRanges(workerCount, 1024, [&](int wBegin, int wEnd) {
        for (int wi = wBegin; wi < wEnd; ++wi) {
            for (int l = 0; l < K::kLevels; ++l)
                partials[size_t(wi)][size_t(l)].assign(size_t(lw[size_t(l)]) * size_t(lh[size_t(l)]), 0.0f);
            processStepRange((wi * numSteps) / workerCount, ((wi + 1) * numSteps) / workerCount, partials[size_t(wi)]);
        }
    });
    for (int wi = 0; wi < workerCount; ++wi) {
        for (int l = 0; l < K::kLevels; ++l) {
            float* dstL = acc[size_t(l)].data();
            const float* srcL = partials[size_t(wi)][size_t(l)].data();
            for (size_t i = 0; i < acc[size_t(l)].size(); ++i) dstL[i] += srcL[i];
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
    std::vector<float> downTmp;
    for (int l = 0; l < K::kLevels; ++l) {
        lw[size_t(l + 1)] = (lw[size_t(l)] + 1) / 2;
        lh[size_t(l + 1)] = (lh[size_t(l)] + 1) / 2;
        pyrDown5(G[size_t(l)].data(), lw[size_t(l)], lh[size_t(l)], G[size_t(l + 1)], downTmp);
    }
    std::array<std::vector<float>, K::kLevels> acc;
    for (int l = 0; l < K::kLevels; ++l) acc[size_t(l)].assign(size_t(lw[size_t(l)]) * size_t(lh[size_t(l)]), 0.0f);
    accumulateLocalLaplacianLevels(G, lw, lh, minL, maxL, acc);

    // 3. Reconstruct D0 coarse-to-fine (coarsest residual not added).
    std::vector<float> o = std::move(acc[K::kLevels - 1]);
    std::vector<float> upBuf, scratchTmp;
    for (int l = K::kLevels - 2; l >= 0; --l) {
        pyrUp5(o.data(), lw[size_t(l + 1)], lh[size_t(l + 1)], lw[size_t(l)], lh[size_t(l)], upBuf, scratchTmp);
        const float* al = acc[size_t(l)].data();
        const size_t cn = upBuf.size();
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
    const float lr = srgbLut.decode(enc.r);
    const float lg = srgbLut.decode(enc.g);
    const float lb = srgbLut.decode(enc.b);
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
    }
    const RGB outPx(srgbLut.encode(or0), srgbLut.encode(og0), srgbLut.encode(ob0));
    return bounded ? RGB(std::clamp(outPx.r, 0.0f, 1.0f),
                         std::clamp(outPx.g, 0.0f, 1.0f),
                         std::clamp(outPx.b, 0.0f, 1.0f))
                   : outPx;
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
