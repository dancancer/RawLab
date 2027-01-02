#pragma once

// 富士 X-Trans 6x6 盲估径向横向色差预对齐 + 频域/局部最小二乘亮度-双色差解调去马赛克。
// 公开论文依据（无任何 GPL 代码参考）：
// - E. Dubois, "Frequency-domain methods for demosaicking of Bayer-sampled color images," IEEE SPL, 2005.
// - B. Leung, G. Jeon, E. Dubois, "Least-squares luma-chroma demultiplexing algorithm for Bayer demosaicking," IEEE TIP, 2011.
// - D. Kiku, Y. Monno, M. Tanaka, M. Okutomi, "Beyond color difference: Residual interpolation for color image demosaicking," IEEE TIP, 2016.
// - R. G. Keys, "Cubic convolution interpolation for digital image processing," IEEE Trans. ASSP, 1981.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace sony2fuji::xtrans {

// 标准富士 X-Trans 6x6 滤色片周期排列（0=R, 1=G, 2=B）。
inline constexpr std::array<std::array<uint8_t, 6>, 6> kCanonicalXTransPattern = {{
    {{1, 2, 1, 1, 0, 1}},
    {{0, 1, 0, 2, 1, 2}},
    {{1, 2, 1, 1, 0, 1}},
    {{1, 0, 1, 1, 2, 1}},
    {{2, 1, 2, 0, 1, 0}},
    {{1, 0, 1, 1, 2, 1}},
}};

// 最小有效整幅尺寸（LibRaw 原版 Markesteijn 要求 >= 512，新方法要求 >= 528 以保证分块色差盲估与周期回卷；不足时回退 Markesteijn）。
inline constexpr int kMinXTransAlignedDim = 528;
// 行带处理的单带输出行数（128 行带总辅助缓冲在 40MP 下约 13.4 MB，远低于 Markesteijn 的 8 B/px = 318 MB）。
inline constexpr int kXTransBandRows = 128;
// 径向横向色差最大允许亚像素位移幅度（像素），严格约束分带垂直光晕半径。
inline constexpr float kMaxXTransCaShiftPx = 4.5f;

bool isRecognizedCanonicalXTrans(const uint8_t xtrans[6][6]) noexcept;

// 从未修改原始传感器马赛克直接拟合的径向横向色差模型：
//   delta_c(rho) = clamp(a1 * rho + a3 * rho^3, -4.5, +4.5)，向外为正，rho = r / R_max ∈ [0, 1]。
struct XTransRadialCaModel {
    bool applied = false;
    bool redApplied = false;
    bool blueApplied = false;
    float redA1 = 0.0f;
    float redA3 = 0.0f;
    float blueA1 = 0.0f;
    float blueA3 = 0.0f;
    float noiseSigmaG = 0.0f;
    int redInliers = 0;
    int blueInliers = 0;
    float redSplitDiff071 = 0.0f;
    float redSplitDiff100 = 0.0f;
    float blueSplitDiff071 = 0.0f;
    float blueSplitDiff100 = 0.0f;
    bool redRejectedBySplit = false;
    bool blueRejectedBySplit = false;

    float evalRed(float rho) const noexcept {
        if (!redApplied) return 0.0f;
        return std::clamp(redA1 * rho + redA3 * rho * rho * rho, -kMaxXTransCaShiftPx, kMaxXTransCaShiftPx);
    }
    float evalBlue(float rho) const noexcept {
        if (!blueApplied) return 0.0f;
        return std::clamp(blueA1 * rho + blueA3 * rho * rho * rho, -kMaxXTransCaShiftPx, kMaxXTransCaShiftPx);
    }
};

// 直接绑定已解包但未经任何编辑/AI覆盖/白平衡调节的原始 uint16 传感器采样视图，零整幅拷贝。
struct XTransRawMosaicView {
    const uint16_t* rawImage = nullptr;
    size_t rawPitch = 0;
    int leftMargin = 0;
    int topMargin = 0;
    int width = 0;
    int height = 0;
    uint8_t xtrans[6][6]{};
    int blackBase = 0;
    int cblack[4]{};
    unsigned cblackRows = 0;
    unsigned cblackCols = 0;
    const unsigned* cblackGrid = nullptr;
    int whiteMax = 65535;
    // 固定按文件固有相机白平衡归一化的通道比例（max == 1.0），也是该空间下各通道的饱和上限。
    float fixedScale[3]{1.0f, 1.0f, 1.0f};

    float sample(int row, int col) const noexcept {
        const uint8_t ch = xtrans[row % 6][col % 6] < 3 ? xtrans[row % 6][col % 6] : 1;
        int black = blackBase + cblack[ch];
        if (cblackRows && cblackCols && cblackGrid) {
            black += static_cast<int>(cblackGrid[(unsigned(row) % cblackRows) * cblackCols + (unsigned(col) % cblackCols)]);
        }
        const float denom = std::max(1.0f, float(whiteMax - black));
        const uint16_t raw = rawImage[(size_t(row) + size_t(topMargin)) * rawPitch + size_t(col) + size_t(leftMargin)];
        const float norm = std::clamp((float(int(raw) - black)) / denom, 0.0f, 1.0f);
        return norm * fixedScale[ch];
    }
};

// 从原始采样视图盲估径向色差，含不相交棋盘格分半交叉验证（在 rho=0.71 与 1.0 处差 > 0.35 px 则判证据不足归零）。
XTransRadialCaModel estimateXTransRadialCaFromRaw(const XTransRawMosaicView& view);

// 计算行带去马赛克所需的精确峰值辅助工作内存字节数（与线程数无关的共享单带三缓冲）。
uint64_t estimateXTransAlignedDemosaicWorkBytes(int width, int height) noexcept;

using XTransProgressFn = std::function<void(int step, int steps)>;

// 仅用于故障注入测试：在指定行带号（>=0）抛出 std::bad_alloc，验证中途失败时的精确还原与回退。
void setXTransFailBandForTesting(int bandIndex) noexcept;

// 在 LibRaw imgdata.image (uint16_t[4]) 上按 128 行带执行单遍红蓝对齐 + 精修候选一去马赛克并原位写回；
// 若中途因取消或异常退出，函数内部无条件将 image 精确还原为进入时的单通道马赛克状态。
void demosaicXTransAlignedIntoImage(
    uint16_t (*image)[4],
    int width,
    int height,
    const uint8_t xtrans[6][6],
    const XTransRadialCaModel& caModel,
    const float channelSat[3],
    const XTransProgressFn& onProgress);

} // namespace sony2fuji::xtrans
