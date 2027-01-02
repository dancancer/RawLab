#pragma once

// 外部真实富士 X-Trans RAF / DNG 的新旧逐像素自动度量辅助（用于 --photo 手动核验，不打包样片）。

#include "xtrans_demosaic_scene.h"
#include "base/cpu_executor.h"
#include "nlohmann/json.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace rawlab::test::xtrans_inspect {

inline int inspectExternalPhotos(int argc, char** argv) {
    using namespace sony2fuji;
    using namespace rawlab::test::dng;
    using namespace rawlab::test::xtrans_scene;
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    for (int argi = 2; argi < argc; ++argi) {
        const std::string path = argv[argi];
        auto measureDecode = [&](int version, int workers, ImageData& out, RAWXTransDemosaicReport& rep) {
            CpuExecutor::ScopedMaxThreads guard(workers);
            RAWProcessor proc;
            require(proc.loadFile(path) == ErrorCode::Success, "load " + path);
            auto opts = xtransVersionOptions(version, true);
            opts.keepDemosaicCache = false;
            const auto t0 = Clock::now();
            require(proc.process(opts, out) == ErrorCode::Success, "process " + path);
            const auto t1 = Clock::now();
            rep = proc.getXTransDemosaicReport();
            return ms(t0, t1);
        };
        ImageData v4T8, v5T8, v5T1, v4T1;
        RAWXTransDemosaicReport r4, r5, r51, r41;
        const double msV4T8 = measureDecode(4, 8, v4T8, r4);
        const double msV5T8 = measureDecode(5, 8, v5T8, r5);
        const double msV4T1 = measureDecode(4, 1, v4T1, r41);
        const double msV5T1 = measureDecode(5, 1, v5T1, r51);
        require(identical(v5T1, v5T8), "real RAF 1-thread vs 8-thread bitwise parity: " + path);

        const int w = v4T8.width, h = v4T8.height;
        double sumDr = 0.0, sumDg = 0.0, sumDb = 0.0, sumDy = 0.0;
        double edgeChromaOld = 0.0, edgeChromaNew = 0.0;
        size_t edgeCount = 0;
        double clipFringeOld = 0.0, clipFringeNew = 0.0;
        size_t clipBorderCount = 0;
        size_t hotCrossOld = 0, hotCrossNew = 0;
        const size_t totalPx = size_t(w) * size_t(h);
        constexpr int kTile = 160;
        const int tilesX = std::max(1, w / kTile), tilesY = std::max(1, h / kTile);
        std::vector<double> tileRegress(size_t(tilesX) * size_t(tilesY), 0.0);
        std::vector<size_t> tileEdges(size_t(tilesX) * size_t(tilesY), 0);

        for (int y = 2; y < h - 2; ++y) {
            for (int x = 2; x < w - 2; ++x) {
                const auto& p0 = v4T8.at(x, y);
                const auto& p1 = v5T8.at(x, y);
                sumDr += double(p1.r - p0.r);
                sumDg += double(p1.g - p0.g);
                sumDb += double(p1.b - p0.b);
                sumDy += (0.2126 * (p1.r - p0.r) + 0.7152 * (p1.g - p0.g) + 0.0722 * (p1.b - p0.b));

                const double grad = std::abs(double(v4T8.at(x + 1, y).g - v4T8.at(x - 1, y).g)) +
                                    std::abs(double(v4T8.at(x, y + 1).g - v4T8.at(x, y - 1).g));
                const float max0 = std::max({p0.r, p0.g, p0.b});
                if (grad > 0.06 && max0 < 0.85f) {
                    auto edgeGrad = [&](const ImageData& im) {
                        return std::abs(double(im.at(x + 1, y).r - im.at(x + 1, y).g) - double(im.at(x - 1, y).r - im.at(x - 1, y).g)) +
                               std::abs(double(im.at(x + 1, y).b - im.at(x + 1, y).g) - double(im.at(x - 1, y).b - im.at(x - 1, y).g)) +
                               std::abs(double(im.at(x, y + 1).r - im.at(x, y + 1).g) - double(im.at(x, y - 1).r - im.at(x, y - 1).g)) +
                               std::abs(double(im.at(x, y + 1).b - im.at(x, y + 1).g) - double(im.at(x, y - 1).b - im.at(x, y - 1).g));
                    };
                    const double c0 = edgeGrad(v4T8), c1 = edgeGrad(v5T8);
                    edgeChromaOld += c0;
                    edgeChromaNew += c1;
                    ++edgeCount;
                    const size_t ti = size_t(std::min(tilesY - 1, y / kTile)) * size_t(tilesX) + size_t(std::min(tilesX - 1, x / kTile));
                    tileRegress[ti] += (c1 - c0);
                    ++tileEdges[ti];
                }
                if (max0 < 0.92f) {
                    bool nearClip = false;
                    for (int dy = -2; dy <= 2 && !nearClip; ++dy) {
                        for (int dx = -2; dx <= 2; ++dx) {
                            const auto& nb = v4T8.at(x + dx, y + dy);
                            if (std::max({nb.r, nb.g, nb.b}) >= 0.98f) { nearClip = true; break; }
                        }
                    }
                    if (nearClip) {
                        clipFringeOld += std::abs(double(p0.r - p0.g)) + std::abs(double(p0.b - p0.g));
                        clipFringeNew += std::abs(double(p1.r - p1.g)) + std::abs(double(p1.b - p1.g));
                        ++clipBorderCount;
                    }
                }
                auto isColoredCross = [&](const ImageData& im) {
                    const auto& c = im.at(x, y);
                    if (std::max(std::abs(c.r - c.g), std::abs(c.b - c.g)) < 0.25f) return false;
                    auto chr = [&](int xx, int yy) {
                        return std::max(std::abs(im.at(xx, yy).r - im.at(xx, yy).g), std::abs(im.at(xx, yy).b - im.at(xx, yy).g));
                    };
                    const float arm = 0.25f * (chr(x - 2, y) + chr(x + 2, y) + chr(x, y - 2) + chr(x, y + 2));
                    const float diag = 0.25f * (chr(x - 2, y - 2) + chr(x + 2, y - 2) + chr(x - 2, y + 2) + chr(x + 2, y + 2));
                    return arm > 0.12f && diag < 0.03f && arm > diag * 4.5f;
                };
                if (isColoredCross(v4T8)) ++hotCrossOld;
                if (isColoredCross(v5T8)) ++hotCrossNew;
            }
        }
        double worstTileDelta = -1e9;
        int worstTx = 0, worstTy = 0;
        for (int ty = 0; ty < tilesY; ++ty) {
            for (int tx = 0; tx < tilesX; ++tx) {
                const size_t ti = size_t(ty) * size_t(tilesX) + size_t(tx);
                if (tileEdges[ti] < 120) continue;
                const double d = tileRegress[ti] / double(tileEdges[ti]);
                if (d > worstTileDelta) { worstTileDelta = d; worstTx = tx; worstTy = ty; }
            }
        }
        auto evalRepCurve = [](bool app, float a1, float a3, float a5, float maxR, float rho) {
            if (!app) return 0.0f;
            const float r = std::clamp(rho, 0.0f, maxR), r2 = r * r;
            return std::clamp(a1 * r + a3 * r * r2 + a5 * r * r2 * r2, -4.5f, 4.5f);
        };
        const double innerPx = double(std::max<size_t>(1, size_t(w - 4) * size_t(h - 4)));
        nlohmann::json row{
            {"path", path}, {"width", w}, {"height", h}, {"mp", double(totalPx) / 1e6},
            {"v4_8t_ms", msV4T8}, {"v5_8t_ms", msV5T8}, {"v4_1t_ms", msV4T1}, {"v5_1t_ms", msV5T1},
            {"ca_est_8t_ms", r5.caEstimateMs}, {"ca_est_1t_ms", r51.caEstimateMs},
            {"applied", r5.applied}, {"red_ca", r5.redCaApplied}, {"blue_ca", r5.blueCaApplied},
            {"red_a1", r5.redA1}, {"red_a3", r5.redA3}, {"red_a5", r5.redA5}, {"red_max_rho", r5.redMaxRho},
            {"blue_a1", r5.blueA1}, {"blue_a3", r5.blueA3}, {"blue_a5", r5.blueA5}, {"blue_max_rho", r5.blueMaxRho},
            {"red_wfrac", r5.redInlierWeightFrac}, {"blue_wfrac", r5.blueInlierWeightFrac},
            {"red_071", evalRepCurve(r5.redCaApplied, r5.redA1, r5.redA3, r5.redA5, r5.redMaxRho, 0.70710678f)},
            {"red_100", evalRepCurve(r5.redCaApplied, r5.redA1, r5.redA3, r5.redA5, r5.redMaxRho, 1.0f)},
            {"blue_071", evalRepCurve(r5.blueCaApplied, r5.blueA1, r5.blueA3, r5.blueA5, r5.blueMaxRho, 0.70710678f)},
            {"blue_100", evalRepCurve(r5.blueCaApplied, r5.blueA1, r5.blueA3, r5.blueA5, r5.blueMaxRho, 1.0f)},
            {"red_split_071", r5.redSplitDiff071}, {"red_split_100", r5.redSplitDiff100},
            {"blue_split_071", r5.blueSplitDiff071}, {"blue_split_100", r5.blueSplitDiff100},
            {"red_rej_split", r5.redRejectedBySplit}, {"blue_rej_split", r5.blueRejectedBySplit},
            {"red_inliers", r5.redInliers}, {"blue_inliers", r5.blueInliers},
            {"red_zones_bef", r5.redZoneBefore}, {"red_zones_aft", r5.redZoneAfter}, {"red_zones_cnt", r5.redZoneCount},
            {"blue_zones_bef", r5.blueZoneBefore}, {"blue_zones_aft", r5.blueZoneAfter}, {"blue_zones_cnt", r5.blueZoneCount},
            {"mean_dr_255", (sumDr / innerPx) * 255.0}, {"mean_dg_255", (sumDg / innerPx) * 255.0},
            {"mean_db_255", (sumDb / innerPx) * 255.0}, {"mean_dy_255", (sumDy / innerPx) * 255.0},
            {"edge_chroma_old", edgeChromaOld / double(std::max<size_t>(1, edgeCount))},
            {"edge_chroma_new", edgeChromaNew / double(std::max<size_t>(1, edgeCount))},
            {"clip_fringe_old", clipFringeOld / double(std::max<size_t>(1, clipBorderCount))},
            {"clip_fringe_new", clipFringeNew / double(std::max<size_t>(1, clipBorderCount))},
            {"clip_border_px", clipBorderCount},
            {"hot_cross_old", hotCrossOld}, {"hot_cross_new", hotCrossNew},
            {"worst_tile_delta", worstTileDelta > -1e8 ? worstTileDelta : 0.0},
            {"worst_fx", (double(worstTx) + 0.5) * double(kTile) / double(w)},
            {"worst_fy", (double(worstTy) + 0.5) * double(kTile) / double(h)}
        };
        std::cout << row.dump() << std::endl;
    }
    return 0;
}

} // namespace rawlab::test::xtrans_inspect
