#pragma once

#include <array>
#include <cstdint>

namespace sony2fuji::xtrans {

inline constexpr int kGreenRadius = 3;
inline constexpr int kGreenWin = 7;
inline constexpr int kGreenDirs = 9;       // 8 个方向（每 22.5°）+ 1 个全向
inline constexpr int kGreenSimdDirs = 16;  // 补齐到 16 通道，供 AVX2 (2x8) 与 NEON/SSE (4x4) 零尾块并行计算
inline constexpr int kMaxGreenTaps = 28;   // 7x7 窗口内 X-Trans 绿采样点最多 28 个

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

// 单个 6x6 相位上的纯绿多方向局部二次最小二乘预计算核（所有 9 个方向共享同一组绿采样点坐标）。
struct alignas(32) XTransGreenPhaseKernel {
    int tapCount = 0;
    int8_t dy[kMaxGreenTaps]{};
    int8_t dx[kMaxGreenTaps]{};
    alignas(32) float weight[kMaxGreenTaps][kGreenSimdDirs]{};
    alignas(32) float dw0[kMaxGreenTaps][kGreenSimdDirs]{};
    alignas(32) float dw1[kMaxGreenTaps][kGreenSimdDirs]{};
    alignas(32) float dw2[kMaxGreenTaps][kGreenSimdDirs]{};
    alignas(32) float dw3[kMaxGreenTaps][kGreenSimdDirs]{};
    alignas(32) float invGram[4][4][kGreenSimdDirs]{};
    alignas(32) float invWeightSum[kGreenSimdDirs]{};
    alignas(32) float slopePenalty[kGreenSimdDirs]{};
};

struct XTransGreenOnlyTables {
    std::array<XTransGreenPhaseKernel, 36> phases{};
};

void buildXTransGreenOnlyTables(
    const uint8_t xtrans[6][6],
    bool leaveCenterOut,
    XTransGreenOnlyTables& tables) noexcept;

// 标量版单像素纯绿重建（用于稀疏 24x24 盲估候选小块；整幅行带重建在 xtrans_demosaic_strip.cpp 中走 Highway SIMD）。
float evalXTransGreenAtPixelScalar(
    const float* const rowPtrs[kGreenWin],
    int xCenter,
    const XTransGreenPhaseKernel& pk) noexcept;

} // namespace sony2fuji::xtrans
