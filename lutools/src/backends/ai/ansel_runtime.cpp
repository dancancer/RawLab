#include "backends/ai/ansel_runtime.h"
#include "sony2fuji/pixel_limits.h"
#include "backends/ai/ansel_math.h"
#include "base/parallel_pixels.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace sony2fuji::ai {
namespace {
using Clock = std::chrono::steady_clock;

void validateAnselInputs(const RAWBayerSource& source, const ModelPackage& package, const NoiseParameters& noise) {
    if (!package.hasAnsel())
        throw std::invalid_argument("Ansel MSUNet model is not installed in this package");
    if (!std::isfinite(noise.k) || noise.k <= 0.0f || !std::isfinite(noise.b) || noise.b < 0.0f)
        throw std::invalid_argument("Invalid Ansel noise parameters");
    const int minDim = source.isXTrans() ? 6 : 2;
    if (source.width < minDim || source.height < minDim ||
        uint64_t(source.width) * uint64_t(source.height) > kMaxSourcePixels ||
        source.pixels.size() != size_t(source.width) * size_t(source.height) ||
        !std::isfinite(source.white) || source.white > 65535.0f)
        throw std::invalid_argument("Invalid CFA source for Ansel denoising");
    const int blackCount = source.isXTrans() ? 3 : 4;
    for (int c = 0; c < blackCount; ++c) {
        if (!std::isfinite(source.black[c]) || source.black[c] < 0.0f || source.white <= source.black[c])
            throw std::invalid_argument("Invalid CFA black/white level for Ansel denoising");
    }
}
} // namespace

RAWBayerOverride denoiseAnsel(const RAWBayerSource& source, const ModelPackage& package,
                              const NoiseParameters& noise, Backend backend, RuntimeReport& report,
                              const Progress& progress, AIExecution execution) {
    validateAnselInputs(source, package, noise);
    report = {};
    const auto start = Clock::now();

    const int W = source.width;
    const int H = source.height;
    const bool xtrans = source.isXTrans();
    const int period = xtrans ? 6 : 2;
    const int bin = xtrans ? package.anselXTransBin : package.anselBayerBin;
    const int tile = package.anselTileSize;
    const int halo = package.anselHalo;
    const int coarseSize = tile / bin;
    const float sigmaScale = package.anselSigmaScale;

    if (tile <= 0 || halo <= 0 || tile - 2 * halo <= 0 || (tile % bin) != 0 ||
        (halo % period) != 0 || ((tile - 2 * halo) % period) != 0) {
        throw std::invalid_argument("Invalid Ansel tile geometry");
    }

    const GraphKind coarseKind = xtrans ? GraphKind::AnselCoarseXTrans : GraphKind::AnselCoarseBayer;
    NetworkGraph coarseGraph(package, coarseKind, backend, execution);
    NetworkGraph fineGraph(package, GraphKind::AnselFine, backend, execution);
    report.backend = fineGraph.backend();
    report.fallbackReason = fineGraph.fallbackReason().empty() ? coarseGraph.fallbackReason() : fineGraph.fallbackReason();

    std::vector<int> startsY, startsX;
    std::vector<float> winY, winX, wSumY, wSumX;
    computeOverlapGridAndWeights1D(H, tile, halo, startsY, winY, wSumY);
    computeOverlapGridAndWeights1D(W, tile, halo, startsX, winX, wSumX);
    const size_t total = startsY.size() * startsX.size();
    if (progress && !progress(0, total)) throw Cancelled();

    std::vector<float> out(size_t(W) * size_t(H), 0.0f);
    const int padStride = tile + 4;
    const size_t tilePixels = size_t(tile) * size_t(tile);
    const size_t coarsePlane = size_t(coarseSize) * size_t(coarseSize);
    std::vector<float> paddedTile(size_t(padStride) * size_t(padStride));
    std::vector<float> mosaicTile(tilePixels);
    std::vector<float> smoothTile(tilePixels);
    std::vector<float> sigmaTile(tilePixels);

    // Precompute one-hot RGB planes for a CFA-aligned tile (origin is always a multiple of `period`).
    std::vector<float> oneHot(3 * tilePixels, 0.0f);
    for (int ty = 0; ty < tile; ++ty) {
        for (int tx = 0; tx < tile; ++tx) {
            const int c = cfaColorAt(source, ty, tx);
            oneHot[size_t(c) * tilePixels + size_t(ty) * tile + size_t(tx)] = 1.0f;
        }
    }

    std::array<float, 4> invRange{};
    for (int c = 0; c < 4; ++c) {
        invRange[c] = (source.white > source.black[c]) ? (1.0f / (source.white - source.black[c])) : 0.0f;
    }

    size_t done = 0;
    for (int posY : startsY) {
        const int originY = posY - halo;
        for (int posX : startsX) {
            const int originX = posX - halo;

            // 1. Extract (tile+4)x(tile+4) phase-preserving reflected normalized mosaic
            for (int py = 0; py < padStride; ++py) {
                const int sy = reflectPhaseIndex(originY + py - 2, H, period);
                const size_t srcRow = size_t(sy) * size_t(W);
                float* dstRow = paddedTile.data() + size_t(py) * padStride;
                for (int px = 0; px < padStride; ++px) {
                    const int sx = reflectPhaseIndex(originX + px - 2, W, period);
                    const int rawCh = cfaRawChannelAt(source, sy, sx);
                    dstRow[px] = (float(source.pixels[srcRow + size_t(sx)]) - source.black[rawCh]) * invRange[rawCh];
                }
            }
            for (int ty = 0; ty < tile; ++ty) {
                std::memcpy(mosaicTile.data() + size_t(ty) * tile,
                            paddedTile.data() + size_t(ty + 2) * padStride + 2,
                            size_t(tile) * sizeof(float));
            }

            // 2. Separable 5x5 Gaussian (sigma=1.2) -> physical mosaic sigma plane
            gaussianSmooth5x5(paddedTile.data(), tile, smoothTile.data());
            for (size_t i = 0; i < tilePixels; ++i) {
                const float s = std::max(smoothTile[i], 0.0f);
                sigmaTile[i] = std::sqrt(std::max(noise.k * s + noise.b, 1e-10f)) * sigmaScale;
            }

            // 3. Superpixel bin -> Coarse MSUNet on GPU
            float* coarseIn = coarseGraph.inputSlotData(0, 0);
            binMosaicAndSigma(mosaicTile.data(), sigmaTile.data(), source, tile, bin, coarseIn);
            const float* coarseOut = coarseGraph.runSlot(0);

            // 4. Assemble 8-channel fine input: [mosaic(1), one_hot_RGB(3), sigma(1), upsampled_coarse_RGB(3)]
            float* fineIn = fineGraph.inputSlotData(0, 0);
            std::memcpy(fineIn, mosaicTile.data(), tilePixels * sizeof(float));
            std::memcpy(fineIn + tilePixels, oneHot.data(), 3 * tilePixels * sizeof(float));
            std::memcpy(fineIn + 4 * tilePixels, sigmaTile.data(), tilePixels * sizeof(float));
            for (int c = 0; c < 3; ++c) {
                const float* cPlane = coarseOut + size_t(c) * coarsePlane;
                float* gPlane = fineIn + size_t(5 + c) * tilePixels;
                for (int ty = 0; ty < tile; ++ty) {
                    const float* cRow = cPlane + size_t(ty / bin) * size_t(coarseSize);
                    float* gRow = gPlane + size_t(ty) * size_t(tile);
                    for (int tx = 0; tx < tile; ++tx) {
                        gRow[tx] = cRow[tx / bin];
                    }
                }
            }

            // 5. Fine MSUNet on GPU + analytical 1D overlap accumulation
            const float* fineOut = fineGraph.runSlot(0);
            const int tyStart = std::max(0, -originY);
            const int tyEnd = std::min(tile, H - originY);
            const int txStart = std::max(0, -originX);
            const int txEnd = std::min(tile, W - originX);
            for (int ty = tyStart; ty < tyEnd; ++ty) {
                const float wy = winY[size_t(ty)];
                const float* srcRow = fineOut + size_t(ty) * size_t(tile);
                float* dstRow = out.data() + size_t(originY + ty) * size_t(W) + size_t(originX);
                for (int tx = txStart; tx < txEnd; ++tx) {
                    dstRow[tx] += srcRow[tx] * (wy * winX[size_t(tx)]);
                }
            }

            if (progress && !progress(++done, total)) throw Cancelled();
        }
    }

    // Normalize overlap weights in-place
    parallelRowRanges(H, W, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const float invWy = 1.0f / wSumY[size_t(y)];
            float* row = out.data() + size_t(y) * size_t(W);
            for (int x = 0; x < W; ++x) {
                row[x] *= invWy / wSumX[size_t(x)];
            }
        }
    });

    // Hybrid low-band fusion (scales 16, 32, 64)
    fuseLowBandsInPlace(out, source, noise, sigmaScale);

    // Clamp output mosaic to [0, 1]
    parallelPixelRanges(out.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            out[i] = std::clamp(out[i], 0.0f, 1.0f);
        }
    });

    report.seconds = std::chrono::duration<double>(Clock::now() - start).count();
    return RAWBayerOverride{W, H, std::move(out), {}, /*protectSensorHighlights=*/true, 1.0f};
}

} // namespace sony2fuji::ai
