// 直接从原始未修改 X-Trans 马赛克盲估整幅奇次五阶 (rho, rho^3, rho^5) 径向红/蓝横向色差曲线，
// 含分段、分方位、在线权重占比、最外可靠半径恒定截断与棋盘格分半五重保险。
// 亚像素插值参考公开论文：R. G. Keys, "Cubic convolution interpolation for digital image processing," IEEE Trans. ASSP, 1981.

#include "codecs/raw/xtrans/xtrans_ca_fit.h"
#include "codecs/raw/xtrans/xtrans_demosaic.h"
#include "codecs/raw/xtrans/xtrans_green_only.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <new>
#include <stdexcept>
#include <vector>

namespace sony2fuji::xtrans {

namespace {

thread_local int gFailEstimateModeForTesting = 0;

constexpr int kEstPatchW = 12;
constexpr int kEstHalo = 6;
constexpr int kEstTileW = kEstPatchW + 2 * kEstHalo;
constexpr int kRawWinH = kEstTileW + 2 * kGreenRadius;
constexpr int kRawWinW = kEstTileW + 2 * kGreenRadius;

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
        cand.rho, dPeak, sharpW * cand.rho, cand.ex, cand.ey,
        (cand.ex >= 0.0f ? 0 : 1) + (cand.ey >= 0.0f ? 0 : 2),
        cand.halfId
    };
    return true;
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

void setXTransFailEstimateForTesting(int mode) noexcept {
    gFailEstimateModeForTesting = mode;
}

XTransRadialCaModel estimateXTransRadialCaFromRaw(const XTransRawMosaicView& view) {
    processingCancellation.check();
    if (gFailEstimateModeForTesting == 1) throw std::bad_alloc();
    if (gFailEstimateModeForTesting == 2) throw std::runtime_error("injected X-Trans CA estimate error");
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

    auto matchedTables = std::make_unique<XTransGreenOnlyTables>();
    buildXTransGreenOnlyTables(view.xtrans, true, *matchedTables);

    std::vector<MeasuredShiftSample> listR, listB;
    evaluateCandidatePatches(view, satGate, *matchedTables, activePatches, cx, cy,
                             minEdgeEnergy, model.noiseSigmaG, listR, listB);

    processingCancellation.check();
    fitValidatedChannelCurve(
        listR, model.redApplied, model.redA1, model.redA3, model.redA5, model.redMaxRho,
        model.redInlierWeightFrac, model.redInliers, model.redSplitDiff071, model.redSplitDiff100,
        model.redRejectedBySplit, model.redZoneBefore, model.redZoneAfter, model.redZoneCount);
    fitValidatedChannelCurve(
        listB, model.blueApplied, model.blueA1, model.blueA3, model.blueA5, model.blueMaxRho,
        model.blueInlierWeightFrac, model.blueInliers, model.blueSplitDiff071, model.blueSplitDiff100,
        model.blueRejectedBySplit, model.blueZoneBefore, model.blueZoneAfter, model.blueZoneCount);
    model.applied = model.redApplied || model.blueApplied;
    return model;
}

} // namespace sony2fuji::xtrans
