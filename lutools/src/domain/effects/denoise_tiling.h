#pragma once

// 色度降噪与 Legacy 小波降噪的分带、分块参数。生产代码与缓冲复用回放测试共用：
// 回放测试按这些参数重放真实的 GPU 调用序列，约束缓冲池的新建次数。
namespace sony2fuji::denoise_tiling {

// chroma_denoise.cpp：模式 1/2 按行分带，带内的引导滤波再按列分块。
inline constexpr int kChromaRowsPerBand = 128;
inline constexpr int kChromaBandHalo = 64;
inline constexpr int kChromaGuidedTile = 768;
inline constexpr int kChromaGuidedHalo = 32;

// wavelet_denoise.cpp（Legacy SWT）：普通尺度 4 层、halo 96、中心块 512；
// 粗尺度 6 层、halo 256、中心块 1024。
inline constexpr int kSwtLevels = 4;
inline constexpr int kSwtHalo = 96;
inline constexpr int kSwtTile = 512;
inline constexpr int kSwtCoarseLevels = 6;
inline constexpr int kSwtCoarseHalo = 256;
inline constexpr int kSwtCoarseTile = 1024;

// waveletTilePlane 的边长：中心按对齐量向上取整后两侧各加 halo。
constexpr int waveletTileExtent(int center, int halo, int alignment) {
    return (center + alignment - 1) / alignment * alignment + 2 * halo;
}

} // namespace sony2fuji::denoise_tiling
