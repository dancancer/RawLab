#include "codecs/raw/xtrans/xtrans_green_only.h"
#include "codecs/raw/xtrans/xtrans_demosaic.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sony2fuji::xtrans {

namespace {

bool invert4x4(const double a[4][4], double inv[4][4]) noexcept {
    double aug[4][8]{};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            aug[i][j] = a[i][j];
            aug[i][4 + j] = (i == j) ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        double best = std::abs(aug[col][col]);
        for (int row = col + 1; row < 4; ++row) {
            const double v = std::abs(aug[row][col]);
            if (v > best) { best = v; pivot = row; }
        }
        if (best < 1e-12) return false;
        if (pivot != col) {
            for (int j = 0; j < 8; ++j) std::swap(aug[col][j], aug[pivot][j]);
        }
        const double diag = aug[col][col];
        for (int j = 0; j < 8; ++j) aug[col][j] /= diag;
        for (int row = 0; row < 4; ++row) {
            if (row == col) continue;
            const double f = aug[row][col];
            for (int j = 0; j < 8; ++j) aug[row][j] -= f * aug[col][j];
        }
    }
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) inv[i][j] = aug[i][4 + j];
    }
    return true;
}

} // namespace

bool isRecognizedCanonicalXTrans(const uint8_t xtrans[6][6]) noexcept {
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 6; ++c) {
            if (xtrans[r][c] > 2) return false;
        }
    }
    for (int swapRB = 0; swapRB < 2; ++swapRB) {
        for (int trans = 0; trans < 2; ++trans) {
            for (int fy = 0; fy < 2; ++fy) {
                for (int fx = 0; fx < 2; ++fx) {
                    for (int oy = 0; oy < 6; ++oy) {
                        for (int ox = 0; ox < 6; ++ox) {
                            bool ok = true;
                            for (int r = 0; r < 6 && ok; ++r) {
                                for (int c = 0; c < 6; ++c) {
                                    int sr = (r + oy) % 6;
                                    int sc = (c + ox) % 6;
                                    if (fy) sr = (6 - sr) % 6;
                                    if (fx) sc = (6 - sc) % 6;
                                    if (trans) std::swap(sr, sc);
                                    uint8_t expected = kCanonicalXTransPattern[size_t(sr)][size_t(sc)];
                                    if (swapRB && expected != 1) expected = uint8_t(2 - expected);
                                    if (xtrans[r][c] != expected) {
                                        ok = false;
                                        break;
                                    }
                                }
                            }
                            if (ok) return true;
                        }
                    }
                }
            }
        }
    }
    return false;
}

void buildXTransGreenOnlyTables(
    const uint8_t xtrans[6][6],
    bool leaveCenterOut,
    XTransGreenOnlyTables& tables
) noexcept {
    std::memset(&tables, 0, sizeof(tables));
    constexpr double kPi = 3.14159265358979323846;

    for (int py = 0; py < 6; ++py) {
        for (int px = 0; px < 6; ++px) {
            XTransGreenPhaseKernel& pk = tables.phases[size_t(py * 6 + px)];
            int tapCount = 0;
            for (int dy = -kGreenRadius; dy <= kGreenRadius; ++dy) {
                const int ny = (py + dy + 60) % 6;
                for (int dx = -kGreenRadius; dx <= kGreenRadius; ++dx) {
                    if (leaveCenterOut && dy == 0 && dx == 0) continue;
                    const int nx = (px + dx + 60) % 6;
                    if (xtrans[ny][nx] != 1 || tapCount >= kMaxGreenTaps) continue;
                    pk.dy[tapCount] = static_cast<int8_t>(dy);
                    pk.dx[tapCount] = static_cast<int8_t>(dx);
                    ++tapCount;
                }
            }
            pk.tapCount = tapCount;

            for (int d = 0; d < kGreenDirs; ++d) {
                const bool isIso = (d == 8);
                const double angle = isIso ? 0.0 : (double(d) * (kPi / 8.0));
                const double ca = std::cos(angle);
                const double sa = std::sin(angle);
                const double sp = isIso ? 1.15 : 2.00;
                const double sq = isIso ? 1.15 : 0.62;
                const double invP2 = 1.0 / (2.0 * sp * sp);
                const double invQ2 = 1.0 / (2.0 * sq * sq);
                pk.slopePenalty[d] = isIso ? 0.0f : 0.05f;

                double gram[4][4]{};
                double wSum = 0.0;
                for (int t = 0; t < tapCount; ++t) {
                    const double dx = double(pk.dx[t]);
                    const double dy = double(pk.dy[t]);
                    const double u = dx * ca + dy * sa;
                    const double v = -dx * sa + dy * ca;
                    const double w = std::exp(-(u * u) * invP2 - (v * v) * invQ2);
                    if (w < 1e-4) continue;
                    const double quad = isIso ? (0.5 * (u * u + v * v)) : (v * v);
                    const double row[4] = {1.0, u, v, quad};
                    pk.weight[t][d] = float(w);
                    pk.dw0[t][d] = float(w * row[0]);
                    pk.dw1[t][d] = float(w * row[1]);
                    pk.dw2[t][d] = float(w * row[2]);
                    pk.dw3[t][d] = float(w * row[3]);
                    wSum += w;
                    for (int p = 0; p < 4; ++p) {
                        for (int q = 0; q < 4; ++q) gram[p][q] += (w * row[p]) * row[q];
                    }
                }
                gram[1][1] += 1e-4 * wSum;
                gram[2][2] += 1e-4 * wSum;
                gram[3][3] += 3e-3 * wSum;
                double inv[4][4]{};
                if (!invert4x4(gram, inv)) {
                    for (int i = 0; i < 4; ++i) inv[i][i] = 1.0;
                }
                pk.invWeightSum[d] = float(1.0 / std::max(wSum, 1e-8));
                for (int i = 0; i < 4; ++i) {
                    for (int j = 0; j < 4; ++j) pk.invGram[i][j][d] = float(inv[i][j]);
                }
            }
            for (int d = kGreenDirs; d < kGreenSimdDirs; ++d) {
                pk.invWeightSum[d] = 1.0f;
            }
        }
    }
}

float evalXTransGreenAtPixelScalar(
    const float* const rowPtrs[kGreenWin],
    int xCenter,
    const XTransGreenPhaseKernel& pk
) noexcept {
    float valDir[kGreenDirs];
    float costDir[kGreenDirs];
    float minCost = 1e30f;

    float s2[kGreenDirs]{};
    float b0[kGreenDirs]{}, b1[kGreenDirs]{}, b2[kGreenDirs]{}, b3[kGreenDirs]{};
    for (int t = 0; t < pk.tapCount; ++t) {
        const float v = rowPtrs[pk.dy[t] + kGreenRadius][xCenter + pk.dx[t]];
        const float v2 = v * v;
        for (int d = 0; d < kGreenDirs; ++d) {
            s2[d] += pk.weight[t][d] * v2;
            b0[d] += pk.dw0[t][d] * v;
            b1[d] += pk.dw1[t][d] * v;
            b2[d] += pk.dw2[t][d] * v;
            b3[d] += pk.dw3[t][d] * v;
        }
    }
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
    return acc / std::max(wSum, 1e-20f);
}

} // namespace sony2fuji::xtrans
