// 富士 X-Trans 128 行分带低内存（共享三缓冲，峰值远低于 8 B/px）单遍色差对齐与导向色差残差精修实现。
// 公开论文依据：Dubois (IEEE SPL 2005)、Leung-Jeon-Dubois (IEEE TIP 2011)、Kiku 等 (IEEE TIP 2016)。

#include "codecs/raw/xtrans/xtrans_demosaic.h"
#include "codecs/raw/xtrans/xtrans_green_only.h"
#include "codecs/raw/xtrans/xtrans_lslc_hwy.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sony2fuji::xtrans {

namespace {

// 每个阶段相对 128 行输出带的最大上下扩展行数（含 6x6 周期边界回卷安全余量）。
constexpr int kMaxBuf0Rows = kXTransBandRows + 48; // rawBand，随后复用为 g1Band
constexpr int kMaxBuf1Rows = kXTransBandRows + 36; // gPureBand，随后复用为 stage1 g0Band
constexpr int kMaxBuf2Rows = kXTransBandRows + 26; // alignedBand

thread_local int gFailBandForTesting = -1;

struct ImageRollbackGuard {
    uint16_t (*image)[4] = nullptr;
    int width = 0;
    int height = 0;
    const uint8_t (*xtrans)[6] = nullptr;
    bool committed = false;

    ~ImageRollbackGuard() noexcept {
        if (committed || !image) return;
        for (int y = 0; y < height; ++y) {
            const int py = y % 6;
            uint16_t (*row)[4] = image + size_t(y) * size_t(width);
            for (int x = 0; x < width; ++x) {
                const uint8_t ch = xtrans[py][x % 6] < 3 ? xtrans[py][x % 6] : 1;
                const uint16_t orig = row[x][3];
                row[x][0] = 0;
                row[x][1] = 0;
                row[x][2] = 0;
                row[x][3] = 0;
                row[x][ch] = orig;
            }
        }
    }
};

inline int mirrorCoord(int idx, int limit) noexcept {
    if (limit <= 1) return 0;
    while (idx < 0 || idx >= limit) {
        if (idx < 0) idx = -idx;
        if (idx >= limit) idx = 2 * (limit - 1) - idx;
    }
    return idx;
}

inline int phaseSafeCoord(int idx, int limit) noexcept {
    if (limit <= 6) return mirrorCoord(idx, limit);
    while (idx < 0) idx += 6;
    while (idx >= limit) idx -= 6;
    return idx;
}

void expandMirrorInterval(int inLo, int inHi, int radius, int height, int& outLo, int& outHi) noexcept {
    int lo = inLo, hi = inHi - 1;
    for (int y = inLo; y < inHi; ++y) {
        for (int dy = -radius; dy <= radius; ++dy) {
            const int my = mirrorCoord(y + dy, height);
            lo = std::min(lo, my);
            hi = std::max(hi, my);
        }
    }
    outLo = lo;
    outHi = hi + 1;
}

void expandPhaseSafeInterval(int inLo, int inHi, int radius, int height, int& outLo, int& outHi) noexcept {
    int lo = inLo, hi = inHi - 1;
    for (int y = inLo; y < inHi; ++y) {
        for (int dy = -radius; dy <= radius; ++dy) {
            const int py = phaseSafeCoord(y + dy, height);
            lo = std::min(lo, py);
            hi = std::max(hi, py);
        }
    }
    outLo = lo;
    outHi = hi + 1;
}

void alignBandRows(
    const float* rawBuf,
    int rawLo,
    const float* gPureBuf,
    int gpLo,
    int gpHi,
    int alLo,
    int alHi,
    int width,
    int height,
    const uint8_t xtrans[6][6],
    const XTransRadialCaModel& model,
    const float sat[3],
    float* alignedBuf
) {
    const float cx = 0.5f * float(width - 1);
    const float cy = 0.5f * float(height - 1);
    const float invRMax = 1.0f / std::max(1.0f, std::hypot(cx, cy));
    const float maxX = float(std::max(0, width - 1));
    const float maxY = float(std::max(0, height - 1));

    parallelRowRanges(alHi - alLo, width, [&](int r0, int r1) {
        for (int ri = r0; ri < r1; ++ri) {
            const int y = alLo + ri;
            const int py = y % 6;
            const float dy = float(y) - cy;
            const float* rawRow = rawBuf + size_t(y - rawLo) * size_t(width);
            const float* gHereRow = gPureBuf + size_t(y - gpLo) * size_t(width);
            float* dstRow = alignedBuf + size_t(ri) * size_t(width);

            for (int x = 0; x < width; ++x) {
                const uint8_t ch = xtrans[py][x % 6];
                const float m = rawRow[x];
                if (ch == 1 || (ch == 0 && !model.redApplied) || (ch == 2 && !model.blueApplied)) {
                    dstRow[x] = m;
                    continue;
                }
                const float uc = m / sat[ch];
                if (uc >= 0.96f) {
                    dstRow[x] = m;
                    continue;
                }
                const float dx = float(x) - cx;
                const float r = std::hypot(dx, dy);
                if (r < 1e-4f || width < 2 || height < 2) {
                    dstRow[x] = m;
                    continue;
                }
                const float rho = r * invRMax;
                const float dRad = (ch == 0) ? model.evalRed(rho) : model.evalBlue(rho);
                const float sx = std::clamp(float(x) - dRad * (dx / r), 0.0f, maxX);
                const float sy = std::clamp(float(y) - dRad * (dy / r), float(gpLo), std::min(maxY, float(gpHi - 1)));
                const int x0i = std::clamp(int(sx), 0, width - 2);
                const int y0i = std::clamp(int(sy), gpLo, std::max(gpLo, gpHi - 2));
                const float fx = std::clamp(sx - float(x0i), 0.0f, 1.0f);
                const float fy = std::clamp(sy - float(y0i), 0.0f, 1.0f);
                const size_t base = size_t(y0i - gpLo) * size_t(width) + size_t(x0i);
                const float gShift =
                    gPureBuf[base] * (1.0f - fx) * (1.0f - fy) +
                    gPureBuf[base + 1] * fx * (1.0f - fy) +
                    gPureBuf[base + size_t(width)] * (1.0f - fx) * fy +
                    gPureBuf[base + size_t(width) + 1] * fx * fy;

                const float gHere = gHereRow[x];
                const float ug = std::max(gHere, gShift) / sat[1];
                const float u = std::max(uc, ug);
                if (u >= 0.96f) {
                    dstRow[x] = m;
                    continue;
                }
                float wSat = 1.0f;
                if (u > 0.84f) {
                    const float t = (u - 0.84f) / (0.96f - 0.84f);
                    wSat = 1.0f - t * t * (3.0f - 2.0f * t);
                }
                const float shifted = m + wSat * (gHere - gShift);
                dstRow[x] = std::clamp(shifted, 0.0f, std::max(m, 0.98f * sat[ch]));
            }
        }
    });
}

void refineStage2AGreenBand(
    const float* alignedBuf,
    int alLo,
    const float* g0Buf,
    int s0Lo,
    int s1Lo,
    int s1Hi,
    int width,
    int height,
    const uint8_t xtrans[6][6],
    const XTransRefinedLslcTables& tables,
    float noiseSigmaG,
    float* outG1Buf
) {
    const float noiseFloor = std::max(0.0006f, 2.8f * noiseSigmaG);
    parallelRowRanges(s1Hi - s1Lo, width, [&](int r0, int r1) {
        for (int ri = r0; ri < r1; ++ri) {
            const int y = s1Lo + ri;
            const int py = y % 6;
            const int mRows[5] = {
                mirrorCoord(y - 2, height), mirrorCoord(y - 1, height), y,
                mirrorCoord(y + 1, height), mirrorCoord(y + 2, height)
            };
            const float* gRowC = g0Buf + size_t(y - s0Lo) * size_t(width);
            const float* gRowU = g0Buf + size_t(mRows[1] - s0Lo) * size_t(width);
            const float* gRowD = g0Buf + size_t(mRows[3] - s0Lo) * size_t(width);
            const float* mRowC = alignedBuf + size_t(y - alLo) * size_t(width);
            float* dstRow = outG1Buf + size_t(ri) * size_t(width);

            for (int x = 0; x < width; ++x) {
                const int px = x % 6;
                const uint8_t ch = xtrans[py][px];
                if (ch == 1) {
                    dstRow[x] = mRowC[x];
                    continue;
                }
                const float gc = gRowC[x];
                const int xm = (x > 0) ? (x - 1) : mirrorCoord(-1, width);
                const int xp = (x + 1 < width) ? (x + 1) : mirrorCoord(width, width);
                const float grad = 0.25f * (std::abs(gRowC[xp] - gc) + std::abs(gRowC[xm] - gc) +
                                            std::abs(gRowU[x] - gc) + std::abs(gRowD[x] - gc));
                const float sigmaR = std::max(noiseFloor, 0.95f * grad + 0.006f * std::max(0.0f, gc));
                const float invSigmaR2 = 1.0f / (sigmaR * sigmaR);

                const ChromaTapList& tl = tables.pass1Taps[size_t(py * 6 + px)];
                const int nTaps = (ch == 0) ? tl.redCount : tl.blueCount;
                const auto& taps = (ch == 0) ? tl.redTaps : tl.blueTaps;

                float sumD = 0.0f, sumD2 = 0.0f, sumW = 0.0f;
                for (int t = 0; t < nTaps; ++t) {
                    const ChromaPhaseTap& tp = taps[size_t(t)];
                    const int ny = mRows[tp.dy + 2];
                    const int nx = (x >= 2 && x + 2 < width) ? (x + tp.dx) : mirrorCoord(x + tp.dx, width);
                    const float gq = g0Buf[size_t(ny - s0Lo) * size_t(width) + size_t(nx)];
                    const float dg = gq - gc;
                    const float w = tp.spatialW / (1.0f + dg * dg * invSigmaR2);
                    const float diff = alignedBuf[size_t(ny - alLo) * size_t(width) + size_t(nx)] - gq;
                    sumD += w * diff;
                    sumD2 += w * diff * diff;
                    sumW += w;
                }
                const float invW = sumW > 0.0f ? (1.0f / sumW) : 0.0f;
                const float diffMean = sumD * invW;
                const float diffSpread = std::sqrt(std::max(0.0f, sumD2 * invW - diffMean * diffMean));

                float gMin = 1e30f, gMax = -1e30f;
                float gPureSum = 0.0f, gPureW = 0.0f, gLinSum = 0.0f;
                int gLinCnt = 0;
                const int ys3[3] = {mRows[1], y, mRows[3]};
                const int xs3[3] = {xm, x, xp};
                for (int r = 0; r < 3; ++r) {
                    const int ry = ys3[r];
                    const int rpy = ry % 6;
                    const float* mr = alignedBuf + size_t(ry - alLo) * size_t(width);
                    for (int c = 0; c < 3; ++c) {
                        const int cx3 = xs3[c];
                        if (xtrans[rpy][cx3 % 6] != 1) continue;
                        const float v = mr[cx3];
                        if (v < gMin) gMin = v;
                        if (v > gMax) gMax = v;
                        gLinSum += v;
                        ++gLinCnt;
                        const float distW = (r == 1 || c == 1) ? 1.0f : 0.707f;
                        const float dv = v - gc;
                        const float w = distW / (1.0f + dv * dv * invSigmaR2);
                        gPureSum += w * v;
                        gPureW += w;
                    }
                }
                const float gLinMean = gLinCnt > 0 ? (gLinSum / float(gLinCnt)) : gc;
                const float gPure = gPureW > 0.0f ? (gPureSum / gPureW) : gLinMean;
                const float gRef = std::max(gLinMean, 1e-4f);
                const float darkNoiseGate = (noiseSigmaG > 0.0004f)
                    ? (gRef / (gRef + 4.5f * noiseSigmaG))
                    : 1.0f;
                const float cExcess = std::max(0.0f, std::abs(diffMean) - 0.55f * gRef);
                const float spreadExcess = std::max(0.0f, diffSpread - 1.5f * noiseSigmaG);
                const float chromaRatio = (cExcess + 2.2f * spreadExcess) / (gRef + 0.015f);
                const float pureMix = std::clamp((chromaRatio * chromaRatio) / (1.0f + chromaRatio * chromaRatio), 0.0f, 0.85f);
                const float chromaSafeG = (1.0f - pureMix) * gc + pureMix * gPure;
                const float baseG = darkNoiseGate * chromaSafeG + (1.0f - darkNoiseGate) * gLinMean;
                const float gamma = (0.70f * darkNoiseGate) / (1.0f + 1.6f * chromaRatio * chromaRatio);

                const float gEst = mRowC[x] - diffMean;
                const float margin = 0.22f * std::max(0.0f, gMax - gMin) + 0.002f;
                const float clamped = std::clamp(gEst, std::max(0.0f, gMin - margin), gMax + margin);
                dstRow[x] = gamma * clamped + (1.0f - gamma) * baseG;
            }
        }
    });
}

void finalizeStage2BImageBand(
    const float* alignedBuf,
    int alLo,
    const float* g1Buf,
    int s1Lo,
    int y0,
    int y1,
    int width,
    int height,
    const uint8_t xtrans[6][6],
    const XTransRefinedLslcTables& tables,
    float noiseSigmaG,
    uint16_t (*image)[4]
) {
    const float noiseFloor = std::max(0.0006f, 2.5f * noiseSigmaG);
    parallelRowRanges(y1 - y0, width, [&](int r0, int r1) {
        for (int ri = r0; ri < r1; ++ri) {
            const int y = y0 + ri;
            const int py = y % 6;
            const int mRows[5] = {
                mirrorCoord(y - 2, height), mirrorCoord(y - 1, height), y,
                mirrorCoord(y + 1, height), mirrorCoord(y + 2, height)
            };
            const float* gRowC = g1Buf + size_t(y - s1Lo) * size_t(width);
            const float* gRowU = g1Buf + size_t(mRows[1] - s1Lo) * size_t(width);
            const float* gRowD = g1Buf + size_t(mRows[3] - s1Lo) * size_t(width);
            const float* mRowC = alignedBuf + size_t(y - alLo) * size_t(width);
            uint16_t (*dstRow)[4] = image + size_t(y) * size_t(width);

            for (int x = 0; x < width; ++x) {
                const int px = x % 6;
                const uint8_t ch = xtrans[py][px];
                const float gc = gRowC[x];
                const int xm = (x > 0) ? (x - 1) : mirrorCoord(-1, width);
                const int xp = (x + 1 < width) ? (x + 1) : mirrorCoord(width, width);
                const float grad = 0.25f * (std::abs(gRowC[xp] - gc) + std::abs(gRowC[xm] - gc) +
                                            std::abs(gRowU[x] - gc) + std::abs(gRowD[x] - gc));
                const float sigmaR = std::max(noiseFloor, 0.80f * grad + 0.006f * std::max(0.0f, gc));
                const float invSigmaR2 = 1.0f / (sigmaR * sigmaR);
                const ChromaTapList& tl = tables.pass2Taps[size_t(py * 6 + px)];

                const float g = std::max(0.0f, gc);
                float r = mRowC[x];
                if (ch != 0) {
                    float sumR = 0.0f, wR = 0.0f;
                    for (int t = 0; t < tl.redCount; ++t) {
                        const ChromaPhaseTap& tp = tl.redTaps[size_t(t)];
                        const int ny = mRows[tp.dy + 2];
                        const int nx = (x >= 2 && x + 2 < width) ? (x + tp.dx) : mirrorCoord(x + tp.dx, width);
                        const float gq = g1Buf[size_t(ny - s1Lo) * size_t(width) + size_t(nx)];
                        const float dg = gq - gc;
                        const float w = tp.spatialW / (1.0f + dg * dg * invSigmaR2);
                        sumR += w * (alignedBuf[size_t(ny - alLo) * size_t(width) + size_t(nx)] - gq);
                        wR += w;
                    }
                    r = std::max(0.0f, g + (wR > 0.0f ? (sumR / wR) : 0.0f));
                }

                float b = mRowC[x];
                if (ch != 2) {
                    float sumB = 0.0f, wB = 0.0f;
                    for (int t = 0; t < tl.blueCount; ++t) {
                        const ChromaPhaseTap& tp = tl.blueTaps[size_t(t)];
                        const int ny = mRows[tp.dy + 2];
                        const int nx = (x >= 2 && x + 2 < width) ? (x + tp.dx) : mirrorCoord(x + tp.dx, width);
                        const float gq = g1Buf[size_t(ny - s1Lo) * size_t(width) + size_t(nx)];
                        const float dg = gq - gc;
                        const float w = tp.spatialW / (1.0f + dg * dg * invSigmaR2);
                        sumB += w * (alignedBuf[size_t(ny - alLo) * size_t(width) + size_t(nx)] - gq);
                        wB += w;
                    }
                    b = std::max(0.0f, g + (wB > 0.0f ? (sumB / wB) : 0.0f));
                }

                // 仅写回 [0..2] 三色通道，保留 [3] 中暂存的原始马赛克供下一行带光晕读取及失败兜底还原。
                dstRow[x][0] = uint16_t(std::clamp(std::lround(r * 65535.0f), 0l, 65535l));
                dstRow[x][1] = uint16_t(std::clamp(std::lround(g * 65535.0f), 0l, 65535l));
                dstRow[x][2] = uint16_t(std::clamp(std::lround(b * 65535.0f), 0l, 65535l));
            }
        }
    });
}

} // namespace

void setXTransFailBandForTesting(int bandIndex) noexcept {
    gFailBandForTesting = bandIndex;
}

uint64_t estimateXTransAlignedDemosaicWorkBytes(int width, int height) noexcept {
    if (width <= 0 || height <= 0) return 0;
    const uint64_t rows0 = uint64_t(std::min(height + 48, kMaxBuf0Rows));
    const uint64_t rows1 = uint64_t(std::min(height + 36, kMaxBuf1Rows));
    const uint64_t rows2 = uint64_t(std::min(height + 26, kMaxBuf2Rows));
    return (rows0 + rows1 + rows2) * uint64_t(width) * sizeof(float) + 256ull * 1024ull;
}

void demosaicXTransAlignedIntoImage(
    uint16_t (*image)[4],
    int width,
    int height,
    const uint8_t xtrans[6][6],
    const XTransRadialCaModel& caModel,
    const float channelSat[3],
    const XTransProgressFn& onProgress
) {
    processingCancellation.check();
    float sat[3]{1.0f, 1.0f, 1.0f};
    if (channelSat) {
        for (int c = 0; c < 3; ++c) sat[c] = std::max(1e-4f, channelSat[c]);
    }

    // 预先分配全部共享行带工作缓冲：若内存不足在触碰 image 前直接抛出 bad_alloc，由外层回落到 Markesteijn。
    std::vector<float> buf0(size_t(std::min(height + 48, kMaxBuf0Rows)) * size_t(width));
    std::vector<float> buf1(size_t(std::min(height + 36, kMaxBuf1Rows)) * size_t(width));
    std::vector<float> buf2(size_t(std::min(height + 26, kMaxBuf2Rows)) * size_t(width));

    XTransGreenOnlyTables greenTables;
    if (caModel.applied) {
        buildXTransGreenOnlyTables(xtrans, false, greenTables);
    }
    XTransRefinedLslcTables lslcTables;
    buildXTransRefinedLslcTables(xtrans, lslcTables);

    // 原子无抛异常地将原始单通道马赛克样本暂存至 image[i][3]，并立即交由 RAII 守卫负责失败时的无条件精确还原。
    for (int y = 0; y < height; ++y) {
        const int py = y % 6;
        uint16_t (*row)[4] = image + size_t(y) * size_t(width);
        for (int x = 0; x < width; ++x) {
            const uint8_t ch = xtrans[py][x % 6];
            row[x][3] = row[x][ch];
        }
    }
    ImageRollbackGuard rollbackGuard{image, width, height, xtrans, false};

    constexpr float kInv65535 = 1.0f / 65535.0f;
    const int numBands = (height + kXTransBandRows - 1) / kXTransBandRows;
    for (int band = 0; band < numBands; ++band) {
        if (onProgress) onProgress(band, numBands);
        processingCancellation.check();
        if (gFailBandForTesting == band) {
            throw std::bad_alloc();
        }

        const int y0 = band * kXTransBandRows;
        const int y1 = std::min(height, y0 + kXTransBandRows);

        int s1Lo = 0, s1Hi = 0;
        expandMirrorInterval(y0, y1, 2, height, s1Lo, s1Hi);

        int s0Lo = 0, s0Hi = 0;
        expandMirrorInterval(s1Lo, s1Hi, 2, height, s0Lo, s0Hi);

        int alLo = 0, alHi = 0;
        expandPhaseSafeInterval(s0Lo, s0Hi, kLslcRadius, height, alLo, alHi);
        alLo = std::min(alLo, s0Lo);
        alHi = std::max(alHi, s0Hi);

        if (caModel.applied) {
            const int gpLo = std::max(0, alLo - 6);
            const int gpHi = std::min(height, alHi + 7);
            int rawLo = 0, rawHi = 0;
            expandPhaseSafeInterval(gpLo, gpHi, kGreenRadius, height, rawLo, rawHi);
            rawLo = std::min(rawLo, alLo);
            rawHi = std::max(rawHi, alHi);

            buf0.resize(std::max(buf0.size(), size_t(rawHi - rawLo) * size_t(width)));
            buf1.resize(std::max(buf1.size(), size_t(gpHi - gpLo) * size_t(width)));
            buf2.resize(std::max(buf2.size(), size_t(alHi - alLo) * size_t(width)));

            parallelRowRanges(rawHi - rawLo, width, [&](int r0, int r1) {
                for (int ri = r0; ri < r1; ++ri) {
                    const int y = rawLo + ri;
                    const uint16_t (*srcRow)[4] = image + size_t(y) * size_t(width);
                    float* dstRow = buf0.data() + size_t(ri) * size_t(width);
                    for (int x = 0; x < width; ++x) dstRow[x] = float(srcRow[x][3]) * kInv65535;
                }
            });

            parallelRowRanges(gpHi - gpLo, width, [&](int r0, int r1) {
                const float* rawRowPtrs[kGreenWin]{};
                for (int ri = r0; ri < r1; ++ri) {
                    const int y = gpLo + ri;
                    for (int ky = 0; ky < kGreenWin; ++ky) {
                        const int ry = phaseSafeCoord(y + ky - kGreenRadius, height);
                        rawRowPtrs[ky] = buf0.data() + size_t(ry - rawLo) * size_t(width);
                    }
                    evalXTransGreenOnlyRow(rawRowPtrs, width, y % 6, xtrans, greenTables,
                                           buf1.data() + size_t(ri) * size_t(width));
                }
            });

            alignBandRows(buf0.data(), rawLo, buf1.data(), gpLo, gpHi, alLo, alHi,
                          width, height, xtrans, caModel, sat, buf2.data());
        } else {
            buf2.resize(std::max(buf2.size(), size_t(alHi - alLo) * size_t(width)));
            parallelRowRanges(alHi - alLo, width, [&](int r0, int r1) {
                for (int ri = r0; ri < r1; ++ri) {
                    const int y = alLo + ri;
                    const uint16_t (*srcRow)[4] = image + size_t(y) * size_t(width);
                    float* dstRow = buf2.data() + size_t(ri) * size_t(width);
                    for (int x = 0; x < width; ++x) dstRow[x] = float(srcRow[x][3]) * kInv65535;
                }
            });
        }

        // 复用 buf1 存放阶段 1 的 g0Band，复用 buf0 存放阶段 2A 的 g1Band。
        buf1.resize(std::max(buf1.size(), size_t(s0Hi - s0Lo) * size_t(width)));
        parallelRowRanges(s0Hi - s0Lo, width, [&](int r0, int r1) {
            const float* alRowPtrs[kLslcWin]{};
            for (int ri = r0; ri < r1; ++ri) {
                const int y = s0Lo + ri;
                for (int ky = 0; ky < kLslcWin; ++ky) {
                    const int ry = phaseSafeCoord(y + ky - kLslcRadius, height);
                    alRowPtrs[ky] = buf2.data() + size_t(ry - alLo) * size_t(width);
                }
                evalXTransStage1LslcRow(alRowPtrs, width, y % 6, xtrans, lslcTables,
                                        buf1.data() + size_t(ri) * size_t(width));
            }
        });

        buf0.resize(std::max(buf0.size(), size_t(s1Hi - s1Lo) * size_t(width)));
        refineStage2AGreenBand(buf2.data(), alLo, buf1.data(), s0Lo, s1Lo, s1Hi,
                               width, height, xtrans, lslcTables, caModel.noiseSigmaG, buf0.data());

        finalizeStage2BImageBand(buf2.data(), alLo, buf0.data(), s1Lo, y0, y1,
                                 width, height, xtrans, lslcTables, caModel.noiseSigmaG, image);
    }

    if (onProgress) onProgress(numBands, numBands);

    // 全部行带成功写回后，无异常地清零暂存槽 image[i][3] 并标记提交完成。
    for (int y = 0; y < height; ++y) {
        uint16_t (*row)[4] = image + size_t(y) * size_t(width);
        for (int x = 0; x < width; ++x) row[x][3] = 0;
    }
    rollbackGuard.committed = true;
}

} // namespace sony2fuji::xtrans
