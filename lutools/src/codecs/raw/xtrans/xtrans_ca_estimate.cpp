// 直接从原始未修改 X-Trans 马赛克盲估整幅径向红/蓝横向色差曲线（含不相交分半交叉验证）。
// 亚像素插值参考公开论文：R. G. Keys, "Cubic convolution interpolation for digital image processing," IEEE Trans. ASSP, 1981.

#include "codecs/raw/xtrans/xtrans_demosaic.h"
#include "codecs/raw/xtrans/xtrans_green_only.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <vector>

namespace sony2fuji::xtrans {

namespace {

constexpr int kEstPatchW = 12;
constexpr int kEstHalo = 6;
constexpr int kEstTileW = kEstPatchW + 2 * kEstHalo;
// 分半交叉验证允许的最大分歧（像素）：在 rho = 0.71 与 rho = 1.0 处两半差超过 0.35 像素则判为证据不足。
constexpr float kMaxSplitHalfDisagreementPx = 0.35f;

inline float sampleBicubicTile(const float* tile, int stride, float x, float y) noexcept {
    x = std::clamp(x, 1.0f, float(stride - 3));
    y = std::clamp(y, 1.0f, float(stride - 3));
    const int x0 = std::clamp(int(std::floor(x)), 1, stride - 3);
    const int y0 = std::clamp(int(std::floor(y)), 1, stride - 3);
    const float fx = std::clamp(x - float(x0), 0.0f, 1.0f);
    const float fy = std::clamp(y - float(y0), 0.0f, 1.0f);
    auto wCubic = [](float t, float w[4]) noexcept {
        const float t2 = t * t, t3 = t2 * t;
        w[0] = -0.5f * t + t2 - 0.5f * t3;
        w[1] = 1.0f - 2.5f * t2 + 1.5f * t3;
        w[2] = 0.5f * t + 2.0f * t2 - 1.5f * t3;
        w[3] = -0.5f * t2 + 0.5f * t3;
    };
    float wx[4], wy[4];
    wCubic(fx, wx);
    wCubic(fy, wy);
    float sum = 0.0f;
    for (int j = 0; j < 4; ++j) {
        const float* row = tile + (y0 - 1 + j) * stride + (x0 - 1);
        sum += wy[j] * (wx[0] * row[0] + wx[1] * row[1] + wx[2] * row[2] + wx[3] * row[3]);
    }
    return sum;
}

struct CandidateCellPatch {
    bool valid = false;
    int bx0 = 0;
    int by0 = 0;
    int halfId = 0; // 0 或 1：按网格单元棋盘格奇偶 (gy + gx) & 1 严格划分到不相交的两半
    float rho = 0.0f;
    float rad = 1.0f;
    float ex = 0.0f;
    float ey = 0.0f;
    float score = 0.0f;
    float radialRatio = 0.5f;
};

struct MeasuredShiftSample {
    float rho = 0.0f;
    float shift = 0.0f;
    float weight = 0.0f;
    int quadrant = 0;
    int halfId = 0;
};

void scanSingleCell(
    const XTransRawMosaicView& view,
    const float satGate[3],
    int scanStep,
    int xStart,
    int xEnd,
    int yStart,
    int yEnd,
    int halfId,
    float cx,
    float cy,
    float rMax,
    CandidateCellPatch& outBest1,
    CandidateCellPatch& outBest2,
    float& outQuietVar
) noexcept {
    float minNoiseVar = 1e30f;
    CandidateCellPatch best1{}, best2{};
    float pBuf[kEstPatchW][kEstPatchW];

    for (int by0 = ((yStart + 5) / 6) * 6; by0 <= yEnd; by0 += scanStep) {
        for (int bx0 = ((xStart + 5) / 6) * 6; bx0 <= xEnd; bx0 += scanStep) {
            int unclippedInner = 0;
            float minCh[3]{1e30f, 1e30f, 1e30f};
            float maxCh[3]{-1e30f, -1e30f, -1e30f};
            for (int iy = 0; iy < kEstPatchW; ++iy) {
                const int yy = by0 + iy;
                const int py = yy % 6;
                for (int ix = 0; ix < kEstPatchW; ++ix) {
                    const int xx = bx0 + ix;
                    const uint8_t ch = view.xtrans[py][xx % 6] < 3 ? view.xtrans[py][xx % 6] : 1;
                    const float v = view.sample(yy, xx);
                    pBuf[iy][ix] = v;
                    if (v < satGate[ch]) {
                        ++unclippedInner;
                        minCh[ch] = std::min(minCh[ch], v);
                        maxCh[ch] = std::max(maxCh[ch], v);
                    }
                }
            }
            if (unclippedInner < 14) continue;

            const float dx = (float(bx0) + 5.5f) - cx;
            const float dy = (float(by0) + 5.5f) - cy;
            const float rad = std::hypot(dx, dy);
            const float rho = rad / rMax;
            const float ex = rad > 1e-4f ? (dx / rad) : 1.0f;
            const float ey = rad > 1e-4f ? (dy / rad) : 0.0f;

            float eRad = 0.0f, eTan = 0.0f, crossVar = 0.0f;
            int gQuads = 0;
            for (int iy = 0; iy < kEstPatchW - 1; ++iy) {
                const int py0 = (by0 + iy) % 6, py1 = (by0 + iy + 1) % 6;
                for (int ix = 0; ix < kEstPatchW - 1; ++ix) {
                    const int px0 = (bx0 + ix) % 6, px1 = (bx0 + ix + 1) % 6;
                    if (view.xtrans[py0][px0] == 1 && view.xtrans[py0][px1] == 1 &&
                        view.xtrans[py1][px0] == 1 && view.xtrans[py1][px1] == 1) {
                        const float g00 = pBuf[iy][ix], g01 = pBuf[iy][ix + 1];
                        const float g10 = pBuf[iy + 1][ix], g11 = pBuf[iy + 1][ix + 1];
                        const float gx2 = 0.5f * (g01 - g00 + g11 - g10);
                        const float gy2 = 0.5f * (g10 - g00 + g11 - g01);
                        const float gCross = 0.5f * ((g00 + g11) - (g01 + g10));
                        const float gr = gx2 * ex + gy2 * ey;
                        const float gt = -gx2 * ey + gy2 * ex;
                        eRad += gr * gr;
                        eTan += gt * gt;
                        crossVar += gCross * gCross;
                        ++gQuads;
                    }
                }
            }
            if (gQuads >= 4) minNoiseVar = std::min(minNoiseVar, crossVar / float(gQuads));
            if (rho < 0.12f || rho > 0.98f || gQuads < 4) continue;
            eRad /= float(gQuads);
            eTan /= float(gQuads);
            if (eRad < 0.55f * eTan) continue;
            const float radRatio = eRad / std::max(1e-12f, eRad + eTan);
            const float rngR = std::max(0.0f, maxCh[0] - minCh[0]);
            const float rngG = std::max(1e-5f, maxCh[1] - minCh[1]);
            const float rngB = std::max(0.0f, maxCh[2] - minCh[2]);
            const float broadband = 0.30f + 0.70f * std::min(1.0f, std::min(rngR, rngB) / rngG);
            const float rankScore = eRad * broadband;
            const CandidateCellPatch cur{true, bx0, by0, halfId, rho, rad, ex, ey, rankScore, radRatio};
            if (rankScore > best1.score) {
                if (best1.valid && (std::abs(bx0 - best1.bx0) >= kEstPatchW || std::abs(by0 - best1.by0) >= kEstPatchW)) {
                    best2 = best1;
                }
                best1 = cur;
            } else if (rankScore > best2.score &&
                       (std::abs(bx0 - best1.bx0) >= kEstPatchW || std::abs(by0 - best1.by0) >= kEstPatchW)) {
                best2 = cur;
            }
        }
    }
    outBest1 = best1;
    outBest2 = best2;
    outQuietVar = (minNoiseVar < 1e29f) ? minNoiseVar : -1.0f;
}

bool measurePatchChannelShift(
    const XTransRawMosaicView& view,
    const float* gTile,
    const CandidateCellPatch& cand,
    float cx,
    float cy,
    float noiseSigmaG,
    float satCh,
    float satG,
    int targetCh,
    MeasuredShiftSample& outSample
) noexcept {
    int nPts = 0, nStrictUnclipped = 0;
    float obs[40]{}, sxBase[40]{}, syBase[40]{}, vx[40]{}, vy[40]{};
    float obsMean = 0.0f;
    for (int iy = 0; iy < kEstPatchW; ++iy) {
        const int y = cand.by0 + iy;
        const int py = y % 6;
        for (int ix = 0; ix < kEstPatchW; ++ix) {
            const int x = cand.bx0 + ix;
            if (view.xtrans[py][x % 6] != targetCh || nPts >= 40) continue;
            const int gIdx = (kEstHalo + iy) * kEstTileW + (kEstHalo + ix);
            if (gTile[gIdx] >= satG) continue;
            const float sampleVal = view.sample(y, x);
            if (sampleVal >= satCh) {
                const float gGrad = std::abs(gTile[gIdx + 1] - gTile[gIdx - 1]) +
                                    std::abs(gTile[gIdx + kEstTileW] - gTile[gIdx - kEstTileW]);
                if (gTile[gIdx] >= 0.992f * satG || gGrad > 0.045f * satG) continue;
            } else {
                ++nStrictUnclipped;
            }
            obs[nPts] = sampleVal;
            obsMean += sampleVal;
            sxBase[nPts] = float(kEstHalo + ix);
            syBase[nPts] = float(kEstHalo + iy);
            vx[nPts] = (float(x) - cx) / cand.rad;
            vy[nPts] = (float(y) - cy) / cand.rad;
            ++nPts;
        }
    }
    if (nPts < 6 || nStrictUnclipped < 4) return false;
    obsMean /= float(nPts);

    float om[40]{};
    float om2 = 0.0f;
    for (int i = 0; i < nPts; ++i) {
        om[i] = obs[i] - obsMean;
        om2 += om[i] * om[i];
    }
    const float obsStd = std::sqrt(om2 / float(nPts));
    if (obsStd < std::max(std::min(3.5f * noiseSigmaG, 0.06f), 0.0015f)) return false;

    auto evalR2 = [&](float d, float& outAlphaRatio) noexcept -> float {
        float gs[40];
        float gMean = 0.0f;
        for (int i = 0; i < nPts; ++i) {
            gs[i] = sampleBicubicTile(gTile, kEstTileW, sxBase[i] - d * vx[i], syBase[i] - d * vy[i]);
            gMean += gs[i];
        }
        gMean /= float(nPts);
        float cov = 0.0f, gm2 = 0.0f;
        for (int i = 0; i < nPts; ++i) {
            const float gm = gs[i] - gMean;
            cov += gm * om[i];
            gm2 += gm * gm;
        }
        if (cov <= 0.0f || gm2 <= 1e-12f || om2 <= 1e-12f) {
            outAlphaRatio = 0.0f;
            return 0.0f;
        }
        const float relObs = obsStd / (std::abs(obsMean) + 0.004f);
        const float relG = std::sqrt(gm2 / float(nPts)) / (std::abs(gMean) + 0.004f);
        outAlphaRatio = relG > 1e-6f ? (relObs / relG) : 0.0f;
        return (cov * cov) / (gm2 * om2);
    };

    const float maxSearch = std::min(4.4f, 0.80f + 3.80f * cand.rho);
    constexpr float kCoarseStep = 0.20f;
    const int halfSteps = std::max(3, int(std::floor(maxSearch / kCoarseStep)));
    const int nCoarse = 2 * halfSteps + 1;
    float r2Coarse[64]{}, ratioCoarse[64]{};
    int bestIdx = -1;
    float bestR2 = -1.0f;
    for (int i = 0; i < nCoarse; ++i) {
        const float d = float(i - halfSteps) * kCoarseStep;
        r2Coarse[i] = evalR2(d, ratioCoarse[i]);
        if (r2Coarse[i] > bestR2) { bestR2 = r2Coarse[i]; bestIdx = i; }
    }
    if (bestIdx <= 0 || bestIdx >= nCoarse - 1 || bestR2 < 0.94f) return false;
    if (ratioCoarse[bestIdx] < 0.25f || ratioCoarse[bestIdx] > 4.0f) return false;

    for (int i = 1; i < nCoarse - 1; ++i) {
        if (std::abs(i - bestIdx) >= 3 && r2Coarse[i] >= r2Coarse[i - 1] &&
            r2Coarse[i] >= r2Coarse[i + 1] && r2Coarse[i] > bestR2 - 0.035f) {
            return false;
        }
    }

    const float centerD = float(bestIdx - halfSteps) * kCoarseStep;
    constexpr int kFineCount = 17;
    constexpr float kFineStep = 0.025f;
    float r2Fine[kFineCount]{}, ratioFine[kFineCount]{};
    int bestFine = -1;
    float bestFineR2 = -1.0f;
    for (int i = 0; i < kFineCount; ++i) {
        const float d = centerD + float(i - kFineCount / 2) * kFineStep;
        r2Fine[i] = evalR2(d, ratioFine[i]);
        if (r2Fine[i] > bestFineR2) { bestFineR2 = r2Fine[i]; bestFine = i; }
    }
    if (bestFine <= 0 || bestFine >= kFineCount - 1 || bestFineR2 < 0.955f) return false;
    if (ratioFine[bestFine] < 0.25f || ratioFine[bestFine] > 4.0f) return false;

    const float y1 = r2Fine[bestFine - 1], y2 = r2Fine[bestFine], y3 = r2Fine[bestFine + 1];
    const float curv = y1 - 2.0f * y2 + y3;
    if (curv >= -1e-6f) return false;

    const float dPeak = centerD + float(bestFine - kFineCount / 2) * kFineStep +
                        0.5f * (y1 - y3) / curv * kFineStep;
    const float r2Pow = bestFineR2 * bestFineR2 * bestFineR2 * bestFineR2;
    const float sharpW = std::min(1.0f, r2Pow * r2Pow * (-curv) * 2000.0f) * cand.radialRatio;
    outSample = {
        cand.rho, dPeak, sharpW * cand.rho,
        (cand.ex >= 0.0f ? 0 : 1) + (cand.ey >= 0.0f ? 0 : 2),
        cand.halfId
    };
    return true;
}

void scoreRansacCandidates(
    const std::vector<MeasuredShiftSample>& samples,
    double& outBestA1,
    double& outBestA3
) {
    std::vector<size_t> order(samples.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return samples[a].weight > samples[b].weight;
    });
    const size_t topN = std::min<size_t>(44, order.size());
    double wTotal = 0.0;
    for (const auto& s : samples) wTotal += double(s.weight);

    auto scoreHyp = [&](double a1, double a3) -> double {
        double sc = 0.0;
        for (const auto& s : samples) {
            const double pred = a1 * double(s.rho) + a3 * double(s.rho) * double(s.rho) * double(s.rho);
            const double u = (double(s.shift) - pred) / 0.15;
            if (std::abs(u) < 1.0) {
                const double t = 1.0 - u * u;
                sc += double(s.weight) * t * t;
            }
        }
        return sc - 0.006 * a3 * a3 * wTotal;
    };

    outBestA1 = 0.0;
    outBestA3 = 0.0;
    double bestScore = scoreHyp(0.0, 0.0);
    for (size_t i = 0; i < topN; ++i) {
        const auto& sa = samples[order[i]];
        const double a1 = double(sa.shift) / std::max(0.12, double(sa.rho));
        if (std::abs(a1) <= 6.0) {
            const double sc = scoreHyp(a1, 0.0);
            if (sc > bestScore) { bestScore = sc; outBestA1 = a1; outBestA3 = 0.0; }
        }
        for (size_t j = i + 1; j < topN; ++j) {
            const auto& sb = samples[order[j]];
            if (std::abs(sa.rho - sb.rho) < 0.25f) continue;
            const double r1 = sa.rho, r2 = sb.rho;
            const double det = r1 * r2 * (r2 * r2 - r1 * r1);
            if (std::abs(det) < 1e-5) continue;
            const double c1 = (double(sa.shift) * r2 * r2 * r2 - double(sb.shift) * r1 * r1 * r1) / det;
            const double c3 = (r1 * double(sb.shift) - r2 * double(sa.shift)) / det;
            if (std::abs(c1) > 6.5 || std::abs(c3) > 6.0) continue;
            const double sc = scoreHyp(c1, c3);
            if (sc > bestScore) { bestScore = sc; outBestA1 = c1; outBestA3 = c3; }
        }
    }
}

void fitRadialCurveSubset(
    const std::vector<MeasuredShiftSample>& samples,
    int minInliers,
    bool requireMinShift,
    bool& outValid,
    float& outA1,
    float& outA3,
    int& outInliers
) {
    outValid = false;
    outA1 = outA3 = 0.0f;
    outInliers = 0;
    if (static_cast<int>(samples.size()) < minInliers) return;

    double bestA1 = 0.0, bestA3 = 0.0;
    scoreRansacCandidates(samples, bestA1, bestA3);

    double sumR2 = 0.0, sumR4 = 0.0;
    for (const auto& s : samples) {
        const double r2 = double(s.rho) * double(s.rho);
        sumR2 += double(s.weight) * r2;
        sumR4 += double(s.weight) * r2 * r2;
    }
    double mu2 = sumR2 > 1e-12 ? (sumR4 / sumR2) : 0.45;
    double bu0 = bestA1 + mu2 * bestA3;
    double bu1 = bestA3;

    for (int iter = 0; iter < 8; ++iter) {
        const double cutoff = (iter < 3) ? 0.24 : ((iter < 6) ? 0.18 : 0.15);
        double inR2 = 0.0, inR4 = 0.0, wIn = 0.0;
        for (const auto& s : samples) {
            const double rh = s.rho;
            const double res = double(s.shift) - (bu0 * rh + bu1 * (rh * rh * rh - mu2 * rh));
            const double u = res / cutoff;
            if (std::abs(u) >= 1.0) continue;
            const double t = 1.0 - u * u;
            const double w = double(s.weight) * t * t;
            wIn += w;
            inR2 += w * rh * rh;
            inR4 += w * rh * rh * rh * rh;
        }
        if (wIn <= 1e-12 || inR2 <= 1e-12) return;
        const double nextMu2 = inR4 / inR2;
        const double a1Prev = bu0 - mu2 * bu1;
        mu2 = nextMu2;
        bu0 = a1Prev + mu2 * bu1;

        double n00 = 0.0, n01 = 0.0, n11 = 0.0, r0 = 0.0, r1 = 0.0;
        for (const auto& s : samples) {
            const double rh = s.rho;
            const double u3 = rh * rh * rh - mu2 * rh;
            const double res = double(s.shift) - (bu0 * rh + bu1 * u3);
            const double u = res / cutoff;
            if (std::abs(u) >= 1.0) continue;
            const double t = 1.0 - u * u;
            const double w = double(s.weight) * t * t;
            n00 += w * rh * rh;
            n01 += w * rh * u3;
            n11 += w * u3 * u3;
            r0 += w * rh * double(s.shift);
            r1 += w * u3 * double(s.shift);
        }
        n00 += 1e-5 * wIn;
        n11 += 0.055 * wIn;
        const double det = n00 * n11 - n01 * n01;
        if (std::abs(det) <= 1e-16) break;
        bu0 = (n11 * r0 - n01 * r1) / det;
        bu1 = (n00 * r1 - n01 * r0) / det;
    }

    const float a1 = float(bu0 - mu2 * bu1);
    const float a3 = float(bu1);
    int inliers = 0, quadMask = 0;
    float minInRho = 1.0f, maxInRho = 0.0f;
    double wInlierSum = 0.0, wAllSum = 0.0;
    std::vector<float> inlierAbsRes;
    inlierAbsRes.reserve(samples.size());
    for (const auto& s : samples) {
        wAllSum += double(s.weight);
        const float pred = a1 * s.rho + a3 * s.rho * s.rho * s.rho;
        const float err = std::abs(s.shift - pred);
        if (err <= 0.18f) {
            ++inliers;
            wInlierSum += double(s.weight);
            inlierAbsRes.push_back(err);
            quadMask |= (1 << (s.quadrant & 3));
            minInRho = std::min(minInRho, s.rho);
            maxInRho = std::max(maxInRho, s.rho);
        }
    }
    int quadCount = 0;
    for (int q = 0; q < 4; ++q) quadCount += (quadMask >> q) & 1;

    float inlierMad = 1.0f;
    if (!inlierAbsRes.empty()) {
        auto midIt = inlierAbsRes.begin() + static_cast<std::ptrdiff_t>(inlierAbsRes.size() / 2);
        std::nth_element(inlierAbsRes.begin(), midIt, inlierAbsRes.end());
        inlierMad = *midIt;
    }
    const double inlierFrac = wAllSum > 1e-12 ? (wInlierSum / wAllSum) : 0.0;
    float maxAbsShift = 0.0f;
    for (int k = 1; k <= 20; ++k) {
        const float rh = 0.05f * float(k);
        maxAbsShift = std::max(maxAbsShift, std::abs(a1 * rh + a3 * rh * rh * rh));
    }
    const int lowCountGate = std::max(10, (minInliers * 11) / 6);
    if (inliers < minInliers || (inliers < lowCountGate && inlierFrac < 0.25) ||
        (quadCount < 2 && (maxInRho - minInRho) < 0.20f) ||
        inlierMad > 0.095f || (requireMinShift && maxAbsShift < 0.035f)) {
        return;
    }
    outValid = true;
    outA1 = a1;
    outA3 = a3;
    outInliers = inliers;
}

void fitValidatedChannelCurve(
    const std::vector<MeasuredShiftSample>& samples,
    bool& outApplied,
    float& outA1,
    float& outA3,
    int& outInliers,
    float& outDiff071,
    float& outDiff100,
    bool& outRejectedBySplit
) {
    outApplied = false;
    outRejectedBySplit = false;
    outA1 = outA3 = outDiff071 = outDiff100 = 0.0f;
    outInliers = 0;

    bool fullOk = false;
    float fullA1 = 0.0f, fullA3 = 0.0f;
    int fullInliers = 0;
    fitRadialCurveSubset(samples, 12, true, fullOk, fullA1, fullA3, fullInliers);
    if (!fullOk) return;

    std::vector<MeasuredShiftSample> half0, half1;
    half0.reserve(samples.size() / 2 + 4);
    half1.reserve(samples.size() / 2 + 4);
    for (const auto& s : samples) {
        if ((s.halfId & 1) == 0) half0.push_back(s);
        else half1.push_back(s);
    }

    bool ok0 = false, ok1 = false;
    float a1_0 = 0.0f, a3_0 = 0.0f, a1_1 = 0.0f, a3_1 = 0.0f;
    int in0 = 0, in1 = 0;
    fitRadialCurveSubset(half0, 6, false, ok0, a1_0, a3_0, in0);
    fitRadialCurveSubset(half1, 6, false, ok1, a1_1, a3_1, in1);
    if (!ok0 || !ok1) {
        outRejectedBySplit = true;
        outInliers = fullInliers;
        return;
    }

    auto evalCurve = [](float c1, float c3, float rho) noexcept {
        return std::clamp(c1 * rho + c3 * rho * rho * rho, -kMaxXTransCaShiftPx, kMaxXTransCaShiftPx);
    };
    constexpr float kRho071 = 0.70710678f;
    outDiff071 = std::abs(evalCurve(a1_0, a3_0, kRho071) - evalCurve(a1_1, a3_1, kRho071));
    outDiff100 = std::abs(evalCurve(a1_0, a3_0, 1.0f) - evalCurve(a1_1, a3_1, 1.0f));
    outInliers = fullInliers;
    if (outDiff071 > kMaxSplitHalfDisagreementPx || outDiff100 > kMaxSplitHalfDisagreementPx) {
        outRejectedBySplit = true;
        return;
    }

    outApplied = true;
    outA1 = fullA1;
    outA3 = fullA3;
}

void evaluateCandidatePatches(
    const XTransRawMosaicView& view,
    const float satGate[3],
    const XTransGreenOnlyTables& matchedTables,
    const std::vector<CandidateCellPatch>& activePatches,
    float cx,
    float cy,
    float minEdgeEnergy,
    float noiseSigmaG,
    std::vector<MeasuredShiftSample>& outListR,
    std::vector<MeasuredShiftSample>& outListB
) {
    const int nActive = static_cast<int>(activePatches.size());
    const size_t activeCount = static_cast<size_t>(nActive);
    std::vector<uint8_t> hasR(activeCount, 0), hasB(activeCount, 0);
    std::vector<MeasuredShiftSample> sampR(activeCount), sampB(activeCount);

    constexpr int kRawWinH = kEstTileW + 2 * kGreenRadius;
    constexpr int kRawWinW = kEstTileW + 2 * kGreenRadius;

    parallelRowRanges(nActive, 1024, [&](int i0, int i1) {
        float rawWin[kRawWinH][kRawWinW];
        float gTile[kEstTileW * kEstTileW];
        const float* rowPtrs[kGreenWin]{};

        for (int idx = i0; idx < i1; ++idx) {
            const CandidateCellPatch& cand = activePatches[size_t(idx)];
            const int tx0 = cand.bx0 - kEstHalo;
            const int ty0 = cand.by0 - kEstHalo;
            if (tx0 < kGreenRadius + 1 || ty0 < kGreenRadius + 1 ||
                tx0 + kEstTileW + kGreenRadius >= view.width ||
                ty0 + kEstTileW + kGreenRadius >= view.height) {
                continue;
            }

            const int wx0 = tx0 - kGreenRadius;
            const int wy0 = ty0 - kGreenRadius;
            int unclippedTile = 0;
            for (int ry = 0; ry < kRawWinH; ++ry) {
                const int yy = wy0 + ry;
                const int py = yy % 6;
                for (int rx = 0; rx < kRawWinW; ++rx) {
                    const int xx = wx0 + rx;
                    const float v = view.sample(yy, xx);
                    rawWin[ry][rx] = v;
                    if (ry >= kGreenRadius && ry < kGreenRadius + kEstTileW &&
                        rx >= kGreenRadius && rx < kGreenRadius + kEstTileW) {
                        const uint8_t ch = view.xtrans[py][xx % 6] < 3 ? view.xtrans[py][xx % 6] : 1;
                        if (v < satGate[ch]) ++unclippedTile;
                    }
                }
            }
            if (unclippedTile < 28) continue;

            for (int ty = 0; ty < kEstTileW; ++ty) {
                const int y = ty0 + ty;
                const int py = y % 6;
                for (int ky = 0; ky < kGreenWin; ++ky) rowPtrs[ky] = rawWin[ty + ky];
                for (int tx = 0; tx < kEstTileW; ++tx) {
                    const int x = tx0 + tx;
                    gTile[ty * kEstTileW + tx] = evalXTransGreenAtPixelScalar(
                        rowPtrs, tx + kGreenRadius, matchedTables.phases[size_t(py * 6 + (x % 6))]);
                }
            }

            float eRad = 0.0f, eTan = 0.0f;
            for (int iy = 0; iy < kEstPatchW; ++iy) {
                const int ty = kEstHalo + iy;
                for (int ix = 0; ix < kEstPatchW; ++ix) {
                    const int tx = kEstHalo + ix;
                    const float gx = 0.5f * (gTile[ty * kEstTileW + tx + 1] - gTile[ty * kEstTileW + tx - 1]);
                    const float gy = 0.5f * (gTile[(ty + 1) * kEstTileW + tx] - gTile[(ty - 1) * kEstTileW + tx]);
                    const float gr = gx * cand.ex + gy * cand.ey;
                    const float gt = -gx * cand.ey + gy * cand.ex;
                    eRad += gr * gr;
                    eTan += gt * gt;
                }
            }
            eRad /= float(kEstPatchW * kEstPatchW);
            eTan /= float(kEstPatchW * kEstPatchW);
            if (eRad < minEdgeEnergy || eRad < 0.50f * eTan) continue;

            if (measurePatchChannelShift(view, gTile, cand, cx, cy, noiseSigmaG,
                                         satGate[0], satGate[1], 0, sampR[size_t(idx)])) {
                hasR[size_t(idx)] = 1;
            }
            if (measurePatchChannelShift(view, gTile, cand, cx, cy, noiseSigmaG,
                                         satGate[2], satGate[1], 2, sampB[size_t(idx)])) {
                hasB[size_t(idx)] = 1;
            }
        }
    });

    outListR.clear();
    outListB.clear();
    for (int i = 0; i < nActive; ++i) {
        if (hasR[size_t(i)]) outListR.push_back(sampR[size_t(i)]);
        if (hasB[size_t(i)]) outListB.push_back(sampB[size_t(i)]);
    }
}

} // namespace

XTransRadialCaModel estimateXTransRadialCaFromRaw(const XTransRawMosaicView& view) {
    processingCancellation.check();
    XTransRadialCaModel model{};
    const int margin = kEstHalo + kGreenRadius + 2;
    if (!view.rawImage || view.width < 2 * margin + 48 || view.height < 2 * margin + 48) {
        return model;
    }

    float sat[3]{1.0f, 1.0f, 1.0f};
    for (int c = 0; c < 3; ++c) sat[c] = std::max(1e-4f, view.fixedScale[c]);
    const float satGate[3]{0.995f * sat[0], 0.995f * sat[1], 0.995f * sat[2]};

    const float cx = 0.5f * float(view.width - 1);
    const float cy = 0.5f * float(view.height - 1);
    const float rMax = std::hypot(cx, cy);

    const int gridX = std::clamp((view.width - 2 * margin) / 30, 8, 28);
    const int gridY = std::clamp((view.height - 2 * margin) / 30, 6, 20);
    const int totalCells = gridX * gridY;
    const int scanStep = (size_t(view.width) * size_t(view.height) < 4000000ull) ? 6 : kEstPatchW;
    const size_t cellCount = static_cast<size_t>(totalCells);
    std::vector<CandidateCellPatch> cellBest1(cellCount), cellBest2(cellCount);
    std::vector<float> cellQuietVar(cellCount, -1.0f);

    parallelRowRanges(gridY, gridX * 64, [&](int row0, int row1) {
        for (int gy = row0; gy < row1; ++gy) {
            const int yStart = margin + gy * (view.height - 2 * margin) / gridY;
            const int yEnd = margin + (gy + 1) * (view.height - 2 * margin) / gridY - kEstPatchW;
            for (int gx = 0; gx < gridX; ++gx) {
                const int cellIdx = gy * gridX + gx;
                const int xStart = margin + gx * (view.width - 2 * margin) / gridX;
                const int xEnd = margin + (gx + 1) * (view.width - 2 * margin) / gridX - kEstPatchW;
                scanSingleCell(view, satGate, scanStep, xStart, xEnd, yStart, yEnd, (gy + gx) & 1, cx, cy, rMax,
                               cellBest1[size_t(cellIdx)], cellBest2[size_t(cellIdx)], cellQuietVar[size_t(cellIdx)]);
            }
        }
    });

    std::vector<float> validVars;
    validVars.reserve(cellCount);
    for (float v : cellQuietVar) if (v >= 0.0f) validVars.push_back(v);
    if (!validVars.empty()) {
        auto qIt = validVars.begin() + static_cast<std::ptrdiff_t>(validVars.size() * 10 / 100);
        std::nth_element(validVars.begin(), qIt, validVars.end());
        model.noiseSigmaG = std::sqrt(std::max(0.0f, *qIt));
    }
    const float effNoise = std::min(model.noiseSigmaG, 0.025f);
    const float minEdgeEnergy = std::max(14.0f * effNoise * effNoise, 1.5e-6f * sat[1] * sat[1]);

    std::vector<CandidateCellPatch> activePatches;
    activePatches.reserve(cellCount * 2);
    for (size_t i = 0; i < cellCount; ++i) {
        if (cellBest1[i].valid && cellBest1[i].score >= minEdgeEnergy) activePatches.push_back(cellBest1[i]);
        if (cellBest2[i].valid && cellBest2[i].score >= minEdgeEnergy) activePatches.push_back(cellBest2[i]);
    }
    if (activePatches.size() < 10) return model;

    XTransGreenOnlyTables matchedTables;
    buildXTransGreenOnlyTables(view.xtrans, true, matchedTables);

    std::vector<MeasuredShiftSample> listR, listB;
    evaluateCandidatePatches(view, satGate, matchedTables, activePatches, cx, cy,
                             minEdgeEnergy, model.noiseSigmaG, listR, listB);

    processingCancellation.check();
    fitValidatedChannelCurve(listR, model.redApplied, model.redA1, model.redA3, model.redInliers,
                             model.redSplitDiff071, model.redSplitDiff100, model.redRejectedBySplit);
    fitValidatedChannelCurve(listB, model.blueApplied, model.blueA1, model.blueA3, model.blueInliers,
                             model.blueSplitDiff071, model.blueSplitDiff100, model.blueRejectedBySplit);
    model.applied = model.redApplied || model.blueApplied;
    return model;
}

} // namespace sony2fuji::xtrans
