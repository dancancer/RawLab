#pragma once

namespace sony2fuji::denoise_tiling {
inline constexpr int kChromaRowsPerBand = 128;
inline constexpr int kChromaBandHalo = 64;
inline constexpr int kChromaGuidedTile = 768;
inline constexpr int kChromaGuidedHalo = 32;

inline constexpr int kSwtLevels = 4;
inline constexpr int kSwtHalo = 96;
inline constexpr int kSwtTile = 512;
inline constexpr int kSwtCoarseLevels = 6;
inline constexpr int kSwtCoarseHalo = 256;
inline constexpr int kSwtCoarseTile = 1024;

constexpr int waveletTileExtent(int center, int halo, int alignment) {
    return (center + alignment - 1) / alignment * alignment + 2 * halo;
}

}
