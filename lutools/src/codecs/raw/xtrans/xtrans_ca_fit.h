#pragma once

// 富士 X-Trans 盲估奇次五阶 (rho, rho^3, rho^5) 径向色差曲线拟合与分段/分方位/权重占比/分半五重校验。

#include <array>
#include <vector>

namespace sony2fuji::xtrans {

struct MeasuredShiftSample {
    float rho = 0.0f;
    float shift = 0.0f;
    float weight = 0.0f;
    float ex = 0.0f;
    float ey = 0.0f;
    int quadrant = 0;
    int halfId = 0;
};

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
    std::array<int, 8>& outZoneCount);

} // namespace sony2fuji::xtrans
