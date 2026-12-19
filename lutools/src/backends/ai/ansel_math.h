#pragma once
#include "backends/ai/noise_profile.h"
#include "sony2fuji/raw_processor.h"
#include <array>
#include <vector>

namespace sony2fuji::ai {

// Phase-preserving reflection: maps out-of-bounds sensor coordinate `u` into [0, dim)
// while keeping `result % period == ((u % period) + period) % period` for Bayer (2) and X-Trans (6).
int reflectPhaseIndex(int u, int dim, int period) noexcept;

// Returns normalized CFA color channel in {0=R, 1=G, 2=B} at sensor coordinate (y, x).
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

// Returns raw LibRaw channel index ({0,1,2,3} for Bayer, {0,1,2} for X-Trans) for black-level lookup.
inline int cfaRawChannelAt(const RAWBayerSource& source, int y, int x) noexcept {
    if (source.isXTrans()) {
        const int py = ((y % 6) + 6) % 6;
        const int px = ((x % 6) + 6) % 6;
        return int(source.xtransPattern[py * 6 + px]);
    }
    return source.pattern[(y & 1) * 2 + (x & 1)];
}

// Separable 5-tap Gaussian blur (sigma = 1.2) from `(size + 4) x (size + 4)` input into `size x size` output.
void gaussianSmooth5x5(const float* padded, int size, float* output) noexcept;

// Superpixel-bins a `tile x tile` mosaic and sigma plane into `[6, tile/bin, tile/bin]`
// (channels 0..2: mean mosaic per RGB; channels 3..5: sqrt(sum(sigma^2))/count per RGB).
void binMosaicAndSigma(const float* mosaic, const float* sigma, const RAWBayerSource& source,
                       int tile, int bin, float* coarseInput) noexcept;

// Computes tile start coordinates (each a multiple of `core`) covering [0, dim),
// 1D overlap ramp `window1d` (length `tile`), and exact 1D weight sum `weightSum` (length `dim`).
void computeOverlapGridAndWeights1D(int dim, int tile, int halo,
                                    std::vector<int>& starts,
                                    std::vector<float>& window1d,
                                    std::vector<float>& weightSum);

// RawLab clean-room 3-octave (16/32/64) empirical Wiener low-frequency stabilizer for
// mosaic denoising outputs, using count-weighted pyramids and bilinear upsampling (<5 MiB RAM on 33MP).
void fuseLowBandsInPlace(std::vector<float>& pred, const RAWBayerSource& source,
                         const NoiseParameters& noise, float sigmaScale = 1.0f);

} // namespace sony2fuji::ai
