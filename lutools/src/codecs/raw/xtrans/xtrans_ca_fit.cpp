// 富士 X-Trans 奇次五阶 (rho, rho^3, rho^5) 径向横向色差曲线稳健拟合与五重门禁校验：
// 1) 四段半径 (0.12-0.35, 0.35-0.55, 0.55-0.75, 0.75-1.00) 残差加权中位数在 ±0.20 px 内且不比对齐前差；
// 2) 左、右、上、下四个方位半边均须具备证据且残差满足同样条件；
// 3) 始终校验在线权重占比 (>= 57%)，不因内点数多而免检；
// 4) 最外可靠内点半径 maxRho 以外保持恒定位移，不向外外推；
// 5) 保留棋盘格不相交两半交叉核对 (<= 0.35 px)。

#include "codecs/raw/xtrans/xtrans_ca_fit.h"
#include "codecs/raw/xtrans/xtrans_demosaic.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace sony2fuji::xtrans {

namespace {

constexpr float kMaxSplitHalfDisagreementPx = 0.35f;

struct QuinticFitResult {
    bool valid = false;
    std::array<float, 3> c{0.0f, 0.0f, 0.0f}; // a1, a3, a5
    float maxSupRho = 0.0f;
    float inlierWeightFrac = 0.0f;
    int inliers = 0;
    int activeQuads = 0;
};

inline float evalQuinticAt(const std::array<float, 3>& c, float maxSupRho, float rho) noexcept {
    const float r = std::clamp(rho, 0.0f, maxSupRho);
    const float r2 = r * r;
    return std::clamp(c[0] * r + c[1] * r * r2 + c[2] * r * r2 * r2,
                      -kMaxXTransCaShiftPx, kMaxXTransCaShiftPx);
}

bool solveLinear3x3(double A[3][3], const double b[3], std::array<double, 3>& outX) noexcept {
    double M[3][4]{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) M[r][c] = A[r][c];
        M[r][3] = b[r];
    }
    for (int i = 0; i < 3; ++i) {
        int piv = i;
        for (int r = i + 1; r < 3; ++r) {
            if (std::abs(M[r][i]) > std::abs(M[piv][i])) piv = r;
        }
        if (piv != i) std::swap(M[i], M[piv]);
        if (std::abs(M[i][i]) < 1e-14) return false;
        for (int r = i + 1; r < 3; ++r) {
            const double f = M[r][i] / M[i][i];
            for (int c = i; c < 4; ++c) M[r][c] -= f * M[i][c];
        }
    }
    for (int i = 2; i >= 0; --i) {
        double sum = M[i][3];
        for (int c = i + 1; c < 3; ++c) sum -= M[i][c] * outX[size_t(c)];
        outX[size_t(i)] = sum / M[i][i];
    }
    return std::isfinite(outX[0]) && std::isfinite(outX[1]) && std::isfinite(outX[2]);
}

double maxQuinticAbsOnRange(const std::array<double, 3>& c, double rLim) noexcept {
    double mx = 0.0;
    for (int k = 1; k <= 20; ++k) {
        const double g = rLim * (0.05 * double(k));
        const double g2 = g * g;
        mx = std::max(mx, std::abs(c[0] * g + c[1] * g * g2 + c[2] * g * g2 * g2));
    }
    return mx;
}

float weightedMedianPairs(std::vector<std::pair<float, float>>& vw) noexcept {
    if (vw.empty()) return 0.0f;
    std::sort(vw.begin(), vw.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    double total = 0.0;
    for (const auto& p : vw) total += std::max(double(p.second), 1e-9);
    double acc = 0.0;
    for (const auto& p : vw) {
        acc += std::max(double(p.second), 1e-9);
        if (acc >= 0.5 * total) return p.first;
    }
    return vw.back().first;
}

void generateQuinticSeeds(
    const std::vector<MeasuredShiftSample>& samples,
    const std::vector<double>& effW,
    double maxObsRho,
    std::vector<std::array<double, 3>>& outTopSeeds
) {
    auto scoreCurve = [&](const std::array<double, 3>& c) noexcept -> double {
        double sc = 0.0;
        for (size_t i = 0; i < samples.size(); ++i) {
            const double r = samples[i].rho, r2 = r * r;
            const double u = (double(samples[i].shift) - (c[0] * r + c[1] * r * r2 + c[2] * r * r2 * r2)) / 0.21;
            if (std::abs(u) < 1.0) {
                const double t = 1.0 - u * u;
                sc += effW[i] * t * t;
            }
        }
        return sc;
    };

    std::array<std::vector<size_t>, 5> sbins;
    for (size_t i = 0; i < samples.size(); ++i) {
        const float r = samples[i].rho;
        const size_t bi = (r < 0.32f) ? 0 : ((r < 0.50f) ? 1 : ((r < 0.68f) ? 2 : ((r < 0.83f) ? 3 : 4)));
        sbins[bi].push_back(i);
    }
    for (auto& b : sbins) {
        std::stable_sort(b.begin(), b.end(), [&](size_t a, size_t d) { return samples[a].weight > samples[d].weight; });
        if (b.size() > 5) b.resize(5);
    }

    const double rCap = std::max(0.85, maxObsRho);
    std::vector<std::pair<double, std::array<double, 3>>> starts3, starts12;
    starts12.push_back({scoreCurve({0.0, 0.0, 0.0}), {0.0, 0.0, 0.0}});

    for (size_t b0 = 0; b0 < 5; ++b0) {
        for (size_t b1 = b0 + 1; b1 < 5; ++b1) {
            for (size_t b2 = b1 + 1; b2 < 5; ++b2) {
                for (size_t i0 : sbins[b0]) {
                    const double r0 = samples[i0].rho, s0 = samples[i0].shift;
                    for (size_t i1 : sbins[b1]) {
                        const double r1 = samples[i1].rho, s1 = samples[i1].shift;
                        for (size_t i2 : sbins[b2]) {
                            const double r2 = samples[i2].rho, s2 = samples[i2].shift;
                            if (r2 - r0 < 0.25) continue;
                            double A[3][3] = {
                                {r0, r0 * r0 * r0, r0 * r0 * r0 * r0 * r0},
                                {r1, r1 * r1 * r1, r1 * r1 * r1 * r1 * r1},
                                {r2, r2 * r2 * r2, r2 * r2 * r2 * r2 * r2},
                            };
                            const double rhs[3] = {s0, s1, s2};
                            std::array<double, 3> c{};
                            if (solveLinear3x3(A, rhs, c) && maxQuinticAbsOnRange(c, rCap) <= 5.5) {
                                starts3.push_back({scoreCurve(c), c});
                            }
                        }
                    }
                }
            }
        }
    }

    std::vector<size_t> pool12;
    for (const auto& b : sbins) pool12.insert(pool12.end(), b.begin(), b.end());
    for (size_t a = 0; a < pool12.size(); ++a) {
        const auto& sa = samples[pool12[a]];
        const std::array<double, 3> c1{double(sa.shift) / std::max(0.12, double(sa.rho)), 0.0, 0.0};
        if (maxQuinticAbsOnRange(c1, 1.0) <= 5.5) starts12.push_back({scoreCurve(c1), c1});
        for (size_t d = a + 1; d < pool12.size(); ++d) {
            const auto& sb = samples[pool12[d]];
            const double r0 = sa.rho, r1 = sb.rho;
            if (std::abs(r1 - r0) < 0.18) continue;
            const double det = r0 * r1 * (r1 * r1 - r0 * r0);
            if (std::abs(det) <= 1e-6) continue;
            const std::array<double, 3> c2{
                (double(sa.shift) * r1 * r1 * r1 - double(sb.shift) * r0 * r0 * r0) / det,
                (r0 * double(sb.shift) - r1 * double(sa.shift)) / det,
                0.0
            };
            if (maxQuinticAbsOnRange(c2, 1.0) <= 5.5) starts12.push_back({scoreCurve(c2), c2});
        }
    }

    auto cmpDesc = [](const auto& x, const auto& y) { return x.first > y.first; };
    std::stable_sort(starts3.begin(), starts3.end(), cmpDesc);
    std::stable_sort(starts12.begin(), starts12.end(), cmpDesc);
    outTopSeeds.clear();
    for (const auto& st : starts3) {
        bool distinct = true;
        for (const auto& u : outTopSeeds) {
            if (std::max({std::abs(st.second[0] - u[0]), std::abs(st.second[1] - u[1]),
                          std::abs(st.second[2] - u[2])}) <= 0.06) {
                distinct = false;
                break;
            }
        }
        if (distinct) {
            outTopSeeds.push_back(st.second);
            if (outTopSeeds.size() >= 6) break;
        }
    }
    for (size_t k = 0; k < std::min<size_t>(3, starts12.size()); ++k) {
        outTopSeeds.push_back(starts12[k].second);
    }
}

QuinticFitResult fitQuinticCurveSubset(const std::vector<MeasuredShiftSample>& samples, int minInliers) {
    QuinticFitResult out{};
    if (static_cast<int>(samples.size()) < minInliers) return out;

    double bandW[4]{};
    double rawTotalW = 0.0;
    double maxObsRho = 0.0;
    for (const auto& s : samples) {
        const double w0 = std::max(double(s.weight), 1e-9);
        rawTotalW += w0;
        maxObsRho = std::max(maxObsRho, double(s.rho));
        const int bi = (s.rho < 0.35f) ? 0 : ((s.rho < 0.55f) ? 1 : ((s.rho < 0.75f) ? 2 : 3));
        bandW[bi] += w0;
    }
    int activeBands = 0;
    double sumBandW = 0.0;
    for (double bw : bandW) {
        if (bw > 0.0) { ++activeBands; sumBandW += bw; }
    }
    if (activeBands == 0 || rawTotalW <= 1e-12) return out;
    const double meanBandW = sumBandW / double(activeBands);

    std::vector<double> effW(samples.size());
    for (size_t i = 0; i < samples.size(); ++i) {
        const float r = samples[i].rho;
        const int bi = (r < 0.35f) ? 0 : ((r < 0.55f) ? 1 : ((r < 0.75f) ? 2 : 3));
        const double scale = std::clamp(std::pow(meanBandW / std::max(1e-9, bandW[bi]), 0.65), 0.5, 2.5);
        effW[i] = std::max(double(samples[i].weight), 1e-9) * scale;
    }

    std::vector<std::array<double, 3>> seeds;
    generateQuinticSeeds(samples, effW, maxObsRho, seeds);

    const double rCap = std::max(0.85, maxObsRho);
    double bestScore = -1.0;
    std::array<double, 3> bestC{};
    bool hasBest = false;

    for (const auto& initC : seeds) {
        std::array<double, 3> c = initC;
        for (int it = 0; it < 36; ++it) {
            const double cut = (it < 8) ? 0.32 : 0.21;
            double A[3][3]{};
            double rhs[3]{};
            double wSum = 0.0;
            int cnt = 0;
            for (size_t i = 0; i < samples.size(); ++i) {
                const double r = samples[i].rho, r2 = r * r;
                const double xs[3] = {r, r * r2, r * r2 * r2};
                const double pred = c[0] * xs[0] + c[1] * xs[1] + c[2] * xs[2];
                const double u = (double(samples[i].shift) - pred) / cut;
                if (std::abs(u) >= 1.0) continue;
                const double t = 1.0 - u * u;
                const double ww = effW[i] * t * t;
                wSum += ww;
                ++cnt;
                for (int p = 0; p < 3; ++p) {
                    rhs[p] += ww * xs[p] * double(samples[i].shift);
                    for (int q = 0; q < 3; ++q) A[p][q] += ww * xs[p] * xs[q];
                }
            }
            if (cnt < std::max(6, minInliers * 3 / 4) || wSum <= 1e-12) break;
            // 仅对高阶项施加 1e-4 极小数值稳定约束，保留真实镜头先增后减的五阶回弯形态。
            A[1][1] += 1e-4 * wSum;
            A[2][2] += 1e-4 * wSum;
            std::array<double, 3> nextC{};
            if (!solveLinear3x3(A, rhs, nextC)) break;
            const double diff = std::max({std::abs(nextC[0] - c[0]), std::abs(nextC[1] - c[1]),
                                          std::abs(nextC[2] - c[2])});
            c = nextC;
            if (diff < 1e-5 && it >= 8) break;
        }
        if (maxQuinticAbsOnRange(c, rCap) > 5.5) continue;
        double sc = 0.0;
        for (size_t i = 0; i < samples.size(); ++i) {
            const double r = samples[i].rho, r2 = r * r;
            const double u = (double(samples[i].shift) - (c[0] * r + c[1] * r * r2 + c[2] * r * r2 * r2)) / 0.21;
            if (std::abs(u) < 1.0) {
                const double t = 1.0 - u * u;
                sc += effW[i] * t * t;
            }
        }
        if (sc > bestScore) { bestScore = sc; bestC = c; hasBest = true; }
    }
    if (!hasBest) return out;

    std::vector<float> inlierRhos;
    inlierRhos.reserve(samples.size());
    int quadCounts[4]{};
    double wInlierSum = 0.0;
    for (const auto& s : samples) {
        const double r = s.rho, r2 = r * r;
        const double pred = bestC[0] * r + bestC[1] * r * r2 + bestC[2] * r * r2 * r2;
        if (std::abs(double(s.shift) - pred) <= 0.20) {
            inlierRhos.push_back(s.rho);
            wInlierSum += std::max(double(s.weight), 1e-9);
            ++quadCounts[s.quadrant & 3];
        }
    }
    if (static_cast<int>(inlierRhos.size()) < minInliers) return out;
    std::sort(inlierRhos.begin(), inlierRhos.end());

    out.valid = true;
    out.c = {float(bestC[0]), float(bestC[1]), float(bestC[2])};
    out.inliers = static_cast<int>(inlierRhos.size());
    out.maxSupRho = (inlierRhos.size() >= 2) ? inlierRhos[inlierRhos.size() - 2] : inlierRhos.back();
    out.inlierWeightFrac = float(wInlierSum / rawTotalW);
    for (int qc : quadCounts) {
        if (qc >= 2) ++out.activeQuads;
    }
    return out;
}

bool verifyAndSummarizeZones(
    const std::vector<MeasuredShiftSample>& samples,
    bool candidateValid,
    const std::array<float, 3>& c,
    float maxSupRho,
    std::array<float, 8>& outBefore,
    std::array<float, 8>& outAfter,
    std::array<int, 8>& outCount
) {
    outBefore.fill(0.0f);
    outAfter.fill(0.0f);
    outCount.fill(0);

    std::array<std::vector<const MeasuredShiftSample*>, 8> zones;
    for (const auto& s : samples) {
        const int bi = (s.rho < 0.35f) ? 0 : ((s.rho < 0.55f) ? 1 : ((s.rho < 0.75f) ? 2 : 3));
        zones[size_t(bi)].push_back(&s);
        zones[size_t(s.ex < 0.0f ? 4 : 5)].push_back(&s);
        zones[size_t(s.ey < 0.0f ? 6 : 7)].push_back(&s);
    }

    std::vector<std::pair<float, float>> bufBefS, bufAftS, bufBefA, bufAftA;
    bool allPass = candidateValid;
    for (size_t z = 0; z < 8; ++z) {
        const auto& zl = zones[z];
        outCount[z] = static_cast<int>(zl.size());
        if (z >= 4 && zl.size() < 6) allPass = false; // 左、右、上、下任一方位缺失有效证据则不予通过
        if (zl.empty()) continue;

        bufBefS.clear();
        bufAftS.clear();
        bufBefA.clear();
        bufAftA.clear();
        for (const auto* sp : zl) {
            const float pred = candidateValid ? evalQuinticAt(c, maxSupRho, sp->rho) : 0.0f;
            const float res = sp->shift - pred;
            bufBefS.push_back({sp->shift, sp->weight});
            bufAftS.push_back({res, sp->weight});
            bufBefA.push_back({std::abs(sp->shift), sp->weight});
            bufAftA.push_back({std::abs(res), sp->weight});
        }
        const float befS = weightedMedianPairs(bufBefS);
        const float aftS = weightedMedianPairs(bufAftS);
        outBefore[z] = befS;
        outAfter[z] = candidateValid ? aftS : befS;

        if (allPass && zl.size() >= 8) {
            const float befA = weightedMedianPairs(bufBefA);
            const float aftA = weightedMedianPairs(bufAftA);
            // 分段与分方位核对：有效小块 >= 8 时，对齐后加权中位剩余错位须在 ±0.20 px 以内且不比对齐前差。
            const float absTol = (aftA <= 0.15f) ? 0.025f : 0.015f;
            if (std::abs(aftS) > 0.20f || aftA > befA + absTol ||
                (std::abs(befS) >= 0.08f && std::abs(aftS) > std::abs(befS) + 0.015f)) {
                allPass = false;
            }
        }
    }
    if (!allPass) outAfter = outBefore;
    return allPass;
}

} // namespace

void fitValidatedChannelCurve(
    const std::vector<MeasuredShiftSample>& samples,
    bool& outApplied,
    float& outA1,
    float& outA3,
    float& outA5,
    float& outMaxRho,
    float& outWeightFrac,
    int& outInliers,
    float& outDiff071,
    float& outDiff100,
    bool& outRejectedBySplit,
    std::array<float, 8>& outZoneBefore,
    std::array<float, 8>& outZoneAfter,
    std::array<int, 8>& outZoneCount
) {
    outApplied = false;
    outRejectedBySplit = false;
    outA1 = outA3 = outA5 = outMaxRho = outWeightFrac = outDiff071 = outDiff100 = 0.0f;
    outInliers = 0;

    const QuinticFitResult fullFit = fitQuinticCurveSubset(samples, 12);
    if (!fullFit.valid) {
        verifyAndSummarizeZones(samples, false, {}, 0.0f, outZoneBefore, outZoneAfter, outZoneCount);
        return;
    }
    outInliers = fullFit.inliers;
    outWeightFrac = fullFit.inlierWeightFrac;

    // 1) 保留棋盘格不相交两半交叉验证（在公共支持半径内比较 0.71 与最外支持点，相差 > 0.35 px 记为分半拒绝）。
    std::vector<MeasuredShiftSample> half0, half1;
    half0.reserve(samples.size() / 2 + 4);
    half1.reserve(samples.size() / 2 + 4);
    for (const auto& s : samples) {
        if ((s.halfId & 1) == 0) half0.push_back(s);
        else half1.push_back(s);
    }
    const QuinticFitResult fit0 = fitQuinticCurveSubset(half0, 6);
    const QuinticFitResult fit1 = fitQuinticCurveSubset(half1, 6);
    if (!fit0.valid || !fit1.valid) {
        outRejectedBySplit = true;
    } else {
        constexpr float kRho071 = 0.70710678f;
        const float rCommon = std::min({fullFit.maxSupRho, fit0.maxSupRho, fit1.maxSupRho});
        const float rMid = std::min(kRho071, rCommon);
        outDiff071 = std::abs(evalQuinticAt(fit0.c, fit0.maxSupRho, rMid) -
                              evalQuinticAt(fit1.c, fit1.maxSupRho, rMid));
        outDiff100 = std::abs(evalQuinticAt(fit0.c, fit0.maxSupRho, rCommon) -
                              evalQuinticAt(fit1.c, fit1.maxSupRho, rCommon));
        if (outDiff071 > kMaxSplitHalfDisagreementPx || outDiff100 > kMaxSplitHalfDisagreementPx) {
            outRejectedBySplit = true;
        }
    }

    // 2) 始终检查落在线上的权重占比（>= 57%，基于 38 张实拍样片标定：可靠镜头曲线均 >= 59%，散乱误配 <= 56%）、
    //    径向覆盖度（maxSupRho >= 0.52）、至少 3 个象限存在内点，以及最小有效校正幅度（>= 0.08 px）。
    float maxShift = 0.0f;
    for (int k = 1; k <= 20; ++k) {
        maxShift = std::max(maxShift, std::abs(evalQuinticAt(fullFit.c, fullFit.maxSupRho, 0.05f * float(k))));
    }
    const bool coreGatesOk = !outRejectedBySplit &&
                             fullFit.inlierWeightFrac >= 0.57f &&
                             fullFit.maxSupRho >= 0.52f &&
                             fullFit.activeQuads >= 3 &&
                             maxShift >= 0.08f;

    // 3) 四段半径与左/右/上/下四方位残差核对（每区 >= 8 点时加权中位数须在 ±0.20 px 内且绝不变差）。
    if (!verifyAndSummarizeZones(samples, coreGatesOk, fullFit.c, fullFit.maxSupRho,
                                 outZoneBefore, outZoneAfter, outZoneCount)) {
        return;
    }

    outApplied = true;
    outA1 = fullFit.c[0];
    outA3 = fullFit.c[1];
    outA5 = fullFit.c[2];
    outMaxRho = fullFit.maxSupRho;
}

} // namespace sony2fuji::xtrans
