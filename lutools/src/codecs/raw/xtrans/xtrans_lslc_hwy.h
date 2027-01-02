#pragma once

#include "codecs/raw/xtrans/xtrans_green_only.h"

#include <array>
#include <cstdint>

namespace sony2fuji::xtrans {

inline constexpr int kLslcRadius = 3;
inline constexpr int kLslcWin = 7;
inline constexpr int kLslcTaps = kLslcWin * kLslcWin; // 49
inline constexpr int kLslcOctDirs = 8;                // 8 个各向异性方向（每 22.5°）
inline constexpr int kLslcTotalDirs = 9;              // 8 个方向 + 1 个全向 (d = 8)

// 单个 R/B 相位（16/36 相位）的 8 方向 SIMD + 1 全向预计算最小二乘解调表。
struct alignas(32) XTransLslcPhaseKernel {
    bool isGreen = true;
    // 8 个各向异性方向按 8 路对齐排布，供 AVX2 (1x8) 或 NEON/SSE (2x4) 零溢出寄存器累加。
    alignas(32) float weight[kLslcTaps][kLslcOctDirs]{};
    alignas(32) float dw[6][kLslcTaps][kLslcOctDirs]{};
    alignas(32) float invGram[6][6][kLslcOctDirs]{};
    alignas(32) float invWeightSum[kLslcOctDirs]{};
    alignas(32) float slopePenalty[kLslcOctDirs]{};
    alignas(32) float priorScale[kLslcOctDirs]{};

    // 第 9 个全向（isotropic）核
    float isoWeight[kLslcTaps]{};
    float isoDw[6][kLslcTaps]{};
    float isoInvGram[6][6]{};
    float isoInvWeightSum = 1.0f;
    float isoPriorScale = 1.12f;
};

struct ChromaPhaseTap {
    int8_t dy = 0;
    int8_t dx = 0;
    float spatialW = 0.0f;
};

struct ChromaTapList {
    int redCount = 0;
    int blueCount = 0;
    std::array<ChromaPhaseTap, 12> redTaps{};
    std::array<ChromaPhaseTap, 12> blueTaps{};
};

struct XTransRefinedLslcTables {
    float alpha1[3]{0.5f, 0.0f, -0.5f};
    float alpha2[3]{-5.0f / 9.0f, 4.0f / 9.0f, -5.0f / 9.0f};
    float gFromC2 = 4.0f / 9.0f;
    std::array<XTransLslcPhaseKernel, 36> phases{};
    std::array<ChromaTapList, 36> pass1Taps{};
    std::array<ChromaTapList, 36> pass2Taps{};
};

void buildXTransRefinedLslcTables(
    const uint8_t xtrans[6][6],
    XTransRefinedLslcTables& tables) noexcept;

// Highway SIMD 加速的单行纯绿 G0 重建（仅计算 R/B 采样点，绿采样点原样直通）。
void evalXTransGreenOnlyRow(
    const float* const rawRows[kGreenWin],
    int width,
    int py,
    const uint8_t xtrans[6][6],
    const XTransGreenOnlyTables& tables,
    float* outGreenRow) noexcept;

// Highway SIMD 加速的单行阶段 1（8 方向 + 全向 6 参数亮度-双色差解调重建 G0）。
void evalXTransStage1LslcRow(
    const float* const alignedRows[kLslcWin],
    int width,
    int py,
    const uint8_t xtrans[6][6],
    const XTransRefinedLslcTables& tables,
    float* outG0Row) noexcept;

} // namespace sony2fuji::xtrans
