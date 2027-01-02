#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace rawlab {

struct SolidHistogramCurves {
    std::array<std::array<double, 256>, 3> heights{};
    double peak = 0.0;
    bool hasData = false;
};

// 将 3x256 直方图计数整理为实心绘制用的归一化高度曲线（0..1）：
// 1. 每个通道第 2..253 级单独做 [1,2,3,2,1]/9 平滑，越界用第 2/253 级补齐，第 0、1、254、255 级不动；
// 2. 以平滑后三通道第 2..253 级的最大值为基准；若全为 0，则退回全部 256 级的最大值；仍为 0 则不绘制；
// 3. 高度 = 值 / (基准 * 1.04)，钳制到 [0, 1]。
inline SolidHistogramCurves computeSolidHistogramCurves(const std::array<uint32_t, 768>& rgbBins) {
    SolidHistogramCurves result{};
    std::array<std::array<double, 256>, 3> smoothed{};

    double peakInterior = 0.0;
    double peakAny = 0.0;
    for (size_t ch = 0; ch < 3; ++ch) {
        const size_t offset = ch * 256u;
        const auto rawAt = [&](int idx) -> double {
            return static_cast<double>(rgbBins[offset + static_cast<size_t>(idx)]);
        };
        smoothed[ch][0] = rawAt(0);
        smoothed[ch][1] = rawAt(1);
        smoothed[ch][254] = rawAt(254);
        smoothed[ch][255] = rawAt(255);

        for (int bin = 2; bin <= 253; ++bin) {
            const auto clamped = [&](int idx) -> double {
                return rawAt(std::clamp(idx, 2, 253));
            };
            const double val = (clamped(bin - 2) + 2.0 * clamped(bin - 1) + 3.0 * clamped(bin) +
                                2.0 * clamped(bin + 1) + clamped(bin + 2)) /
                               9.0;
            smoothed[ch][static_cast<size_t>(bin)] = val;
            peakInterior = std::max(peakInterior, val);
        }
        for (size_t bin = 0; bin < 256; ++bin) {
            peakAny = std::max(peakAny, smoothed[ch][bin]);
        }
    }

    const double peak = peakInterior > 0.0 ? peakInterior : peakAny;
    if (peak <= 0.0) {
        return result;
    }

    const double invScale = 1.0 / (peak * 1.04);
    for (size_t ch = 0; ch < 3; ++ch) {
        for (size_t bin = 0; bin < 256; ++bin) {
            result.heights[ch][bin] = std::clamp(smoothed[ch][bin] * invScale, 0.0, 1.0);
        }
    }
    result.peak = peak;
    result.hasData = true;
    return result;
}

}  // namespace rawlab
