// 富士 X-Trans 阶段 1 局部最小二乘亮度-双色差解调与纯绿 G0 的 Highway SIMD 行核实现。
// 公开论文依据：Dubois (IEEE SPL 2005)、Leung-Jeon-Dubois (IEEE TIP 2011)。

#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "codecs/raw/xtrans/xtrans_lslc_hwy.cpp"
#include <hwy/foreach_target.h>
#include <hwy/highway.h>

#include "codecs/raw/xtrans/xtrans_lslc_hwy.h"

#include <algorithm>
#include <cmath>
#include <cstring>

HWY_BEFORE_NAMESPACE();
namespace sony2fuji::xtrans::HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

inline int phaseSafeX(int idx, int limit) noexcept {
    if (limit <= 6) {
        if (limit <= 1) return 0;
        while (idx < 0 || idx >= limit) {
            if (idx < 0) idx = -idx;
            if (idx >= limit) idx = 2 * (limit - 1) - idx;
        }
        return idx;
    }
    while (idx < 0) idx += 6;
    while (idx >= limit) idx -= 6;
    return idx;
}

void evalGreenOnlyRowImpl(
    const float* const* rawRows,
    int width,
    int py,
    const uint8_t* xtransRow,
    const XTransGreenOnlyTables* tables,
    float* outGreenRow
) {
    const hn::CappedTag<float, 8> df;
    const size_t N = hn::Lanes(df);
    const float* centerRow = rawRows[kGreenRadius];

    for (int x = 0; x < width; ++x) {
        const int px = x % 6;
        if (xtransRow[px] == 1) {
            outGreenRow[x] = centerRow[x];
            continue;
        }

        const XTransGreenPhaseKernel& pk = tables->phases[size_t(py * 6 + px)];
        float samples[kMaxGreenTaps];
        if (x >= kGreenRadius && x + kGreenRadius < width) {
            for (int t = 0; t < pk.tapCount; ++t) {
                samples[t] = rawRows[pk.dy[t] + kGreenRadius][x + pk.dx[t]];
            }
        } else {
            for (int t = 0; t < pk.tapCount; ++t) {
                samples[t] = rawRows[pk.dy[t] + kGreenRadius][phaseSafeX(x + pk.dx[t], width)];
            }
        }

        alignas(32) float s2[kGreenSimdDirs]{};
        alignas(32) float b0[kGreenSimdDirs]{};
        alignas(32) float b1[kGreenSimdDirs]{};
        alignas(32) float b2[kGreenSimdDirs]{};
        alignas(32) float b3[kGreenSimdDirs]{};

        for (size_t d = 0; d < kGreenDirs; d += N) {
            auto vs2 = hn::Zero(df);
            auto vb0 = hn::Zero(df);
            auto vb1 = hn::Zero(df);
            auto vb2 = hn::Zero(df);
            auto vb3 = hn::Zero(df);
            for (int t = 0; t < pk.tapCount; ++t) {
                const float v = samples[t];
                const auto vv = hn::Set(df, v);
                const auto vv2 = hn::Set(df, v * v);
                vs2 = hn::MulAdd(hn::Load(df, pk.weight[t] + d), vv2, vs2);
                vb0 = hn::MulAdd(hn::Load(df, pk.dw0[t] + d), vv, vb0);
                vb1 = hn::MulAdd(hn::Load(df, pk.dw1[t] + d), vv, vb1);
                vb2 = hn::MulAdd(hn::Load(df, pk.dw2[t] + d), vv, vb2);
                vb3 = hn::MulAdd(hn::Load(df, pk.dw3[t] + d), vv, vb3);
            }
            hn::Store(vs2, df, s2 + d);
            hn::Store(vb0, df, b0 + d);
            hn::Store(vb1, df, b1 + d);
            hn::Store(vb2, df, b2 + d);
            hn::Store(vb3, df, b3 + d);
        }

        float valDir[kGreenDirs];
        float costDir[kGreenDirs];
        float minCost = 1e30f;
        for (int d = 0; d < kGreenDirs; ++d) {
            const float th0 = pk.invGram[0][0][d] * b0[d] + pk.invGram[0][1][d] * b1[d] +
                              pk.invGram[0][2][d] * b2[d] + pk.invGram[0][3][d] * b3[d];
            const float th1 = pk.invGram[1][0][d] * b0[d] + pk.invGram[1][1][d] * b1[d] +
                              pk.invGram[1][2][d] * b2[d] + pk.invGram[1][3][d] * b3[d];
            const float th2 = pk.invGram[2][0][d] * b0[d] + pk.invGram[2][1][d] * b1[d] +
                              pk.invGram[2][2][d] * b2[d] + pk.invGram[2][3][d] * b3[d];
            const float th3 = pk.invGram[3][0][d] * b0[d] + pk.invGram[3][1][d] * b1[d] +
                              pk.invGram[3][2][d] * b2[d] + pk.invGram[3][3][d] * b3[d];
            const float proj = th0 * b0[d] + th1 * b1[d] + th2 * b2[d] + th3 * b3[d];
            const float resid = std::max(0.0f, s2[d] - proj) * pk.invWeightSum[d];
            const float cost = resid + pk.slopePenalty[d] * th1 * th1;
            valDir[d] = th0;
            costDir[d] = cost;
            if (cost < minCost) minCost = cost;
        }

        const float eps = 1e-10f + 0.05f * minCost;
        float wSum = 0.0f, acc = 0.0f;
        for (int d = 0; d < kGreenDirs; ++d) {
            const float denom = costDir[d] + eps;
            const float w = 1.0f / (denom * denom);
            wSum += w;
            acc += w * valDir[d];
        }
        outGreenRow[x] = acc / std::max(wSum, 1e-20f);
    }
}

void evalStage1LslcRowImpl(
    const float* const* alignedRows,
    int width,
    int py,
    const uint8_t* xtransRow,
    const XTransRefinedLslcTables* tables,
    float* outG0Row
) {
    const hn::CappedTag<float, 8> df;
    const size_t N = hn::Lanes(df);
    const float* centerRow = alignedRows[kLslcRadius];

    for (int x = 0; x < width; ++x) {
        const int px = x % 6;
        const uint8_t ch = xtransRow[px] < 3 ? xtransRow[px] : 1;
        if (ch == 1) {
            outG0Row[x] = centerRow[x];
            continue;
        }

        float patch[kLslcTaps];
        if (x >= kLslcRadius && x + kLslcRadius < width) {
            int t = 0;
            for (int ky = 0; ky < kLslcWin; ++ky) {
                const float* rPtr = alignedRows[ky] + (x - kLslcRadius);
                for (int kx = 0; kx < kLslcWin; ++kx) patch[t++] = rPtr[kx];
            }
        } else {
            int t = 0;
            for (int ky = 0; ky < kLslcWin; ++ky) {
                const float* rPtr = alignedRows[ky];
                for (int dx = -kLslcRadius; dx <= kLslcRadius; ++dx) {
                    patch[t++] = rPtr[phaseSafeX(x + dx, width)];
                }
            }
        }

        const XTransLslcPhaseKernel& pk = tables->phases[size_t(py * 6 + px)];
        alignas(32) float s2[kLslcOctDirs]{};
        alignas(32) float b[6][kLslcOctDirs]{};

        for (size_t d = 0; d < kLslcOctDirs; d += N) {
            auto vs2 = hn::Zero(df);
            auto vb0 = hn::Zero(df);
            auto vb1 = hn::Zero(df);
            auto vb2 = hn::Zero(df);
            auto vb3 = hn::Zero(df);
            auto vb4 = hn::Zero(df);
            auto vb5 = hn::Zero(df);
            for (int t = 0; t < kLslcTaps; ++t) {
                const float v = patch[t];
                const auto vv = hn::Set(df, v);
                const auto vv2 = hn::Set(df, v * v);
                vs2 = hn::MulAdd(hn::Load(df, pk.weight[t] + d), vv2, vs2);
                vb0 = hn::MulAdd(hn::Load(df, pk.dw[0][t] + d), vv, vb0);
                vb1 = hn::MulAdd(hn::Load(df, pk.dw[1][t] + d), vv, vb1);
                vb2 = hn::MulAdd(hn::Load(df, pk.dw[2][t] + d), vv, vb2);
                vb3 = hn::MulAdd(hn::Load(df, pk.dw[3][t] + d), vv, vb3);
                vb4 = hn::MulAdd(hn::Load(df, pk.dw[4][t] + d), vv, vb4);
                vb5 = hn::MulAdd(hn::Load(df, pk.dw[5][t] + d), vv, vb5);
            }
            hn::Store(vs2, df, s2 + d);
            hn::Store(vb0, df, b[0] + d);
            hn::Store(vb1, df, b[1] + d);
            hn::Store(vb2, df, b[2] + d);
            hn::Store(vb3, df, b[3] + d);
            hn::Store(vb4, df, b[4] + d);
            hn::Store(vb5, df, b[5] + d);
        }

        float c1Dir[kLslcTotalDirs];
        float c2Dir[kLslcTotalDirs];
        float costDir[kLslcTotalDirs];
        float minCost = 1e30f;

        for (int d = 0; d < kLslcOctDirs; ++d) {
            float theta[6]{};
            for (int i = 0; i < 6; ++i) {
                theta[i] = pk.invGram[i][0][d] * b[0][d] + pk.invGram[i][1][d] * b[1][d] +
                           pk.invGram[i][2][d] * b[2][d] + pk.invGram[i][3][d] * b[3][d] +
                           pk.invGram[i][4][d] * b[4][d] + pk.invGram[i][5][d] * b[5][d];
            }
            const float proj = theta[0] * b[0][d] + theta[1] * b[1][d] + theta[2] * b[2][d] +
                               theta[3] * b[3][d] + theta[4] * b[4][d] + theta[5] * b[5][d];
            const float resid = std::max(0.0f, s2[d] - proj) * pk.invWeightSum[d];
            const float cost = (resid + pk.slopePenalty[d] * theta[1] * theta[1]) * pk.priorScale[d];
            c1Dir[d] = theta[4];
            c2Dir[d] = theta[5];
            costDir[d] = cost;
            if (cost < minCost) minCost = cost;
        }

        // 第 9 个全向方向（读取已驻留 L1 缓存的 patch[49]）
        {
            float isoS2 = 0.0f;
            float isoB[6]{};
            for (int t = 0; t < kLslcTaps; ++t) {
                const float v = patch[t];
                isoS2 += pk.isoWeight[t] * (v * v);
                isoB[0] += pk.isoDw[0][t] * v;
                isoB[1] += pk.isoDw[1][t] * v;
                isoB[2] += pk.isoDw[2][t] * v;
                isoB[3] += pk.isoDw[3][t] * v;
                isoB[4] += pk.isoDw[4][t] * v;
                isoB[5] += pk.isoDw[5][t] * v;
            }
            float theta[6]{};
            for (int i = 0; i < 6; ++i) {
                theta[i] = pk.isoInvGram[i][0] * isoB[0] + pk.isoInvGram[i][1] * isoB[1] +
                           pk.isoInvGram[i][2] * isoB[2] + pk.isoInvGram[i][3] * isoB[3] +
                           pk.isoInvGram[i][4] * isoB[4] + pk.isoInvGram[i][5] * isoB[5];
            }
            const float proj = theta[0] * isoB[0] + theta[1] * isoB[1] + theta[2] * isoB[2] +
                               theta[3] * isoB[3] + theta[4] * isoB[4] + theta[5] * isoB[5];
            const float resid = std::max(0.0f, isoS2 - proj) * pk.isoInvWeightSum;
            const float cost = resid * pk.isoPriorScale;
            c1Dir[8] = theta[4];
            c2Dir[8] = theta[5];
            costDir[8] = cost;
            if (cost < minCost) minCost = cost;
        }

        const float eps = 1e-8f + 0.08f * minCost;
        float wSum = 0.0f, c1 = 0.0f, c2 = 0.0f;
        for (int d = 0; d < kLslcTotalDirs; ++d) {
            const float denom = costDir[d] + eps;
            const float w = 1.0f / (denom * denom);
            wSum += w;
            c1 += w * c1Dir[d];
            c2 += w * c2Dir[d];
        }
        const float invW = 1.0f / std::max(wSum, 1e-20f);
        c1 *= invW;
        c2 *= invW;
        const float s = centerRow[x];
        const float luma = s - tables->alpha1[ch] * c1 - tables->alpha2[ch] * c2;
        outG0Row[x] = luma + tables->gFromC2 * c2;
    }
}

} // namespace sony2fuji::xtrans::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace sony2fuji::xtrans {

namespace {

bool invert6x6(const double a[6][6], double inv[6][6]) noexcept {
    double aug[6][12]{};
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) {
            aug[i][j] = a[i][j];
            aug[i][6 + j] = (i == j) ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 6; ++col) {
        int pivot = col;
        double best = std::abs(aug[col][col]);
        for (int row = col + 1; row < 6; ++row) {
            const double v = std::abs(aug[row][col]);
            if (v > best) { best = v; pivot = row; }
        }
        if (best < 1e-12) return false;
        if (pivot != col) {
            for (int j = 0; j < 12; ++j) std::swap(aug[col][j], aug[pivot][j]);
        }
        const double diag = aug[col][col];
        for (int j = 0; j < 12; ++j) aug[col][j] /= diag;
        for (int row = 0; row < 6; ++row) {
            if (row == col) continue;
            const double factor = aug[row][col];
            for (int j = 0; j < 12; ++j) aug[row][j] -= factor * aug[col][j];
        }
    }
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) inv[i][j] = aug[i][6 + j];
    }
    return true;
}

void buildChromaTapTable(const uint8_t xtrans[6][6], float sigma, std::array<ChromaTapList, 36>& out) noexcept {
    const float inv2S2 = 1.0f / (2.0f * sigma * sigma);
    for (int py = 0; py < 6; ++py) {
        for (int px = 0; px < 6; ++px) {
            ChromaTapList& list = out[size_t(py * 6 + px)];
            list.redCount = 0;
            list.blueCount = 0;
            for (int dy = -2; dy <= 2; ++dy) {
                const int ny = (py + dy + 60) % 6;
                for (int dx = -2; dx <= 2; ++dx) {
                    const int nx = (px + dx + 60) % 6;
                    const uint8_t ch = xtrans[ny][nx];
                    if (ch == 1) continue;
                    const float w = std::exp(-float(dx * dx + dy * dy) * inv2S2);
                    if (ch == 0) {
                        list.redTaps[size_t(list.redCount++)] = {int8_t(dy), int8_t(dx), w};
                    } else {
                        list.blueTaps[size_t(list.blueCount++)] = {int8_t(dy), int8_t(dx), w};
                    }
                }
            }
        }
    }
}

} // namespace

void buildXTransRefinedLslcTables(
    const uint8_t xtrans[6][6],
    XTransRefinedLslcTables& tables
) noexcept {
    std::memset(&tables, 0, sizeof(tables));
    int count[3]{0, 0, 0};
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 6; ++c) ++count[xtrans[r][c] < 3 ? xtrans[r][c] : 1];
    }
    const float wG = count[1] > 0 ? float(count[1]) / 36.0f : (20.0f / 36.0f);
    tables.alpha1[0] = 0.5f;
    tables.alpha1[1] = 0.0f;
    tables.alpha1[2] = -0.5f;
    tables.alpha2[0] = -wG;
    tables.alpha2[1] = 1.0f - wG;
    tables.alpha2[2] = -wG;
    tables.gFromC2 = 1.0f - wG;

    constexpr double kPi = 3.14159265358979323846;
    for (int py = 0; py < 6; ++py) {
        for (int px = 0; px < 6; ++px) {
            XTransLslcPhaseKernel& pk = tables.phases[size_t(py * 6 + px)];
            if (xtrans[py][px] == 1) {
                pk.isGreen = true;
                continue;
            }
            pk.isGreen = false;
            for (int d = 0; d < kLslcTotalDirs; ++d) {
                const bool isIso = (d == 8);
                const double angle = isIso ? 0.0 : (double(d) * (kPi / 8.0));
                const double ca = std::cos(angle);
                const double sa = std::sin(angle);
                const bool isAxis = (d == 0 || d == 4);
                const double sp = isIso ? 1.25 : (isAxis ? 1.75 : 1.85);
                const double sq = isIso ? 1.25 : (isAxis ? 0.72 : 0.75);
                const double invPar2 = 1.0 / (2.0 * sp * sp);
                const double invPerp2 = 1.0 / (2.0 * sq * sq);

                double gram[6][6]{};
                double wSum = 0.0;
                int tapIdx = 0;
                for (int dy = -kLslcRadius; dy <= kLslcRadius; ++dy) {
                    const int ny = (py + dy + 60) % 6;
                    for (int dx = -kLslcRadius; dx <= kLslcRadius; ++dx, ++tapIdx) {
                        const int nx = (px + dx + 60) % 6;
                        const double uPar = dx * ca + dy * sa;
                        const double uPerp = -dx * sa + dy * ca;
                        const double w = std::exp(-(uPar * uPar) * invPar2 - (uPerp * uPerp) * invPerp2);
                        if (w < 8e-4) continue;
                        const uint8_t ch = xtrans[ny][nx] < 3 ? xtrans[ny][nx] : 1;
                        const double quad = isIso ? (0.5 * (uPar * uPar + uPerp * uPerp)) : (uPerp * uPerp);
                        const double row[6] = {
                            1.0, uPar, uPerp, quad,
                            double(tables.alpha1[ch]),
                            double(tables.alpha2[ch])
                        };
                        wSum += w;
                        if (!isIso) {
                            pk.weight[tapIdx][d] = float(w);
                            for (int p = 0; p < 6; ++p) pk.dw[p][tapIdx][d] = float(w * row[p]);
                        } else {
                            pk.isoWeight[tapIdx] = float(w);
                            for (int p = 0; p < 6; ++p) pk.isoDw[p][tapIdx] = float(w * row[p]);
                        }
                        for (int p = 0; p < 6; ++p) {
                            for (int q = 0; q < 6; ++q) gram[p][q] += (w * row[p]) * row[q];
                        }
                    }
                }
                gram[1][1] += 1e-5 * wSum;
                gram[2][2] += 1e-5 * wSum;
                gram[3][3] += 2e-3 * wSum;
                gram[4][4] += 1e-6 * wSum;
                gram[5][5] += 1e-6 * wSum;
                double inv[6][6]{};
                if (!invert6x6(gram, inv)) {
                    for (int i = 0; i < 6; ++i) inv[i][i] = 1.0;
                }
                if (!isIso) {
                    pk.invWeightSum[d] = float(1.0 / std::max(wSum, 1e-8));
                    pk.slopePenalty[d] = 0.28f;
                    pk.priorScale[d] = isAxis ? 1.0f : 1.03f;
                    for (int i = 0; i < 6; ++i) {
                        for (int j = 0; j < 6; ++j) pk.invGram[i][j][d] = float(inv[i][j]);
                    }
                } else {
                    pk.isoInvWeightSum = float(1.0 / std::max(wSum, 1e-8));
                    pk.isoPriorScale = 1.12f;
                    for (int i = 0; i < 6; ++i) {
                        for (int j = 0; j < 6; ++j) pk.isoInvGram[i][j] = float(inv[i][j]);
                    }
                }
            }
        }
    }
    buildChromaTapTable(xtrans, 1.35f, tables.pass1Taps);
    buildChromaTapTable(xtrans, 1.25f, tables.pass2Taps);
}

HWY_EXPORT(evalGreenOnlyRowImpl);
HWY_EXPORT(evalStage1LslcRowImpl);

void evalXTransGreenOnlyRow(
    const float* const rawRows[kGreenWin],
    int width,
    int py,
    const uint8_t xtrans[6][6],
    const XTransGreenOnlyTables& tables,
    float* outGreenRow
) noexcept {
    HWY_DYNAMIC_DISPATCH(evalGreenOnlyRowImpl)(rawRows, width, py, xtrans[py], &tables, outGreenRow);
}

void evalXTransStage1LslcRow(
    const float* const alignedRows[kLslcWin],
    int width,
    int py,
    const uint8_t xtrans[6][6],
    const XTransRefinedLslcTables& tables,
    float* outG0Row
) noexcept {
    HWY_DYNAMIC_DISPATCH(evalStage1LslcRowImpl)(alignedRows, width, py, xtrans[py], &tables, outG0Row);
}

} // namespace sony2fuji::xtrans
#endif
