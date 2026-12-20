#pragma once
#include "backends/ai/noise_profile.h"
#include "sony2fuji/raw_processor.h"
#include <array>
#include <vector>

namespace sony2fuji::ai {

int reflectPhaseIndex(int u, int dim, int period) noexcept;

inline int cfaColorAt(const RAWBayerSource& source, int y, int x) noexcept {
    if (source.isXTrans()) {
        const int py = ((y % 6) + 6) % 6;
        const int px = ((x % 6) + 6) % 6;
        return int(source.xtransPattern[py * 6 + px]);
    }
    const int py = (y & 1);
    const int px = (x & 1);
    const int ch = source.pattern[py * 2 + px];
    return ch == 3 ? 1 : ch;
}

inline int cfaRawChannelAt(const RAWBayerSource& source, int y, int x) noexcept {
    if (source.isXTrans()) {
        const int py = ((y % 6) + 6) % 6;
        const int px = ((x % 6) + 6) % 6;
        return int(source.xtransPattern[py * 6 + px]);
    }
    return source.pattern[(y & 1) * 2 + (x & 1)];
}

void gaussianSmooth5x5(const float* padded, int size, float* output) noexcept;

void binMosaicAndSigma(const float* mosaic, const float* sigma, const RAWBayerSource& source,
                       int tile, int bin, float* coarseInput) noexcept;

void computeOverlapGridAndWeights1D(int dim, int tile, int halo,
                                    std::vector<int>& starts,
                                    std::vector<float>& window1d,
                                    std::vector<float>& weightSum);

void fuseLowBandsInPlace(std::vector<float>& pred, const RAWBayerSource& source,
                         const NoiseParameters& noise, float sigmaScale = 1.0f);

}
