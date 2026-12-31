#include "backends/gpu/common/eaw_gpu.h"
#include "base/cpu_executor.h"
#include "base/processing_cancellation.h"
#include "backends/gpu/common/denoise.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

namespace sony2fuji::detail {
namespace {

constexpr int kEawDepth = 6;
constexpr int kEawSupport = 126;
constexpr int kEawRestoreBorder = 12;
constexpr int kEawDefaultTileSize = 512;
constexpr uint32_t kWorkgroupSize = 128;

constexpr int supportForAnalyzeDepth(int d) noexcept {
    return 2 * ((1 << d) - 1);
}

struct RectI {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool empty() const noexcept { return width <= 0 || height <= 0; }
};

RectI expandRect(RectI rect, int border, int maxW, int maxH) noexcept {
    const int x0 = std::max(0, rect.x - border);
    const int y0 = std::max(0, rect.y - border);
    const int x1 = std::min(maxW, rect.x + rect.width + border);
    const int y1 = std::min(maxH, rect.y + rect.height + border);
    return {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
}

RectI intersectRect(RectI a, RectI b) noexcept {
    const int x0 = std::max(a.x, b.x);
    const int y0 = std::max(a.y, b.y);
    const int x1 = std::min(a.x + a.width, b.x + b.width);
    const int y1 = std::min(a.y + a.height, b.y + b.height);
    if (x1 <= x0 || y1 <= y0) return {};
    return {x0, y0, x1 - x0, y1 - y0};
}

std::vector<RectI> makeTiles(int width, int height, int tileSize) {
    std::vector<RectI> result;
    for (int y = 0; y < height; y += tileSize) {
        for (int x = 0; x < width; x += tileSize) {
            result.push_back({x, y, std::min(tileSize, width - x), std::min(tileSize, height - y)});
        }
    }
    return result;
}

int chooseTileSize(size_t maxFloats, bool preferLarge = false) {
    if (preferLarge) {
        const uint64_t dim1024 = 1024ULL + 2ULL * (kEawSupport + kEawRestoreBorder);
        if (dim1024 * dim1024 * 3ULL <= maxFloats) {
            return 1024;
        }
    }
    for (int ts : {kEawDefaultTileSize, 256, 128, 64}) {
        const uint64_t dim = static_cast<uint64_t>(ts) + 2ULL * (kEawSupport + kEawRestoreBorder);
        const uint64_t needed = dim * dim * 3ULL;
        if (needed <= maxFloats) {
            return ts;
        }
    }
    return 0;
}

void packRegion(const float* srcRgb, int srcWidth, RectI region, std::vector<float>& dst) {
    const size_t rowFloats = static_cast<size_t>(region.width) * 3u;
    dst.resize(rowFloats * static_cast<size_t>(region.height));
    for (int y = 0; y < region.height; ++y) {
        const float* row = srcRgb + (static_cast<size_t>(region.y + y) * srcWidth + region.x) * 3u;
        std::memcpy(dst.data() + static_cast<size_t>(y) * rowFloats, row, rowFloats * sizeof(float));
    }
}

void computeInverseVariances(const float guideSigma[3], float outInvVar[kEawDepth][3]) noexcept {
    const float decay = std::sqrt(70.0f) / 16.0f;
    for (int scale = 0; scale < kEawDepth; ++scale) {
        const float scalePow = std::pow(decay, static_cast<float>(scale));
        for (int c = 0; c < 3; ++c) {
            const float sigma = guideSigma[c] * scalePow;
            outInvVar[scale][c] = 1.0f / (sigma * sigma);
        }
    }
}

void computeOpponentCoeffs(float opp3[3]) noexcept {
    opp3[0] = 1.0f / std::sqrt(3.0f);
    opp3[1] = 1.0f / std::sqrt(2.0f);
    opp3[2] = 1.0f / std::sqrt(6.0f);
}

#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)

bool checkFiniteSpan(const float* data, size_t count, const char* message) {
    std::atomic<bool> ok{true};
    auto checkRange = [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            if (!std::isfinite(data[i])) {
                ok.store(false, std::memory_order_relaxed);
                return;
            }
        }
    };
    if (count >= 262144u && CpuExecutor::effectiveThreads(16) > 1 && !CpuExecutor::inWorker()) {
        CpuExecutor::parallelForRangesWithCap(count, 65536u, 16,
            [&](size_t first, size_t last) { checkRange(first, last); });
    } else {
        checkRange(0, count);
    }
    if (!ok.load(std::memory_order_relaxed)) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::ProcessingError,
            GpuBackendFault::FilterError,
            message
        };
        return false;
    }
    return true;
}

bool checkFiniteHost(const std::vector<float>& data, const char* message) {
    return checkFiniteSpan(data.data(), data.size(), message);
}

struct EawAnalyzeBuffers {
    FilterBufferPtr fullSrcBuf;
    FilterBufferPtr tileSrcBuf;
    FilterBufferPtr coarseBuf;
    FilterBufferPtr nextBuf;
    FilterBufferPtr detailBuf;
    FilterBufferPtr partialBuf;
    FilterBufferPtr tileEnergyBuf;
    FilterBufferPtr patchBuf;
};

void encodeEawAnalyzeTile(
    EawDevice& dev,
    EawAnalyzeBuffers& bufs,
    bool uploadFullOnce,
    int width,
    int height,
    int analyzeDepth,
    const EawGpuModel& model,
    const EawGpuPatch* patches,
    int patchCount,
    const float opp3[3],
    const float invVar[kEawDepth][3],
    const float zeroThresh[3],
    size_t tileIdx,
    RectI center) {
    const int activeSupport = supportForAnalyzeDepth(analyzeDepth);
    RectI region = expandRect(center, activeSupport, width, height);
    if (uploadFullOnce) {
        dev.dispatchNormalizeOpponent(
            *bufs.fullSrcBuf, *bufs.coarseBuf,
            width, region.x, region.y, region.width, region.height,
            model, opp3);
    } else {
        dev.dispatchNormalizeOpponent(
            *bufs.tileSrcBuf, *bufs.coarseBuf,
            region.width, 0, 0, region.width, region.height,
            model, opp3);
    }

    int remaining = activeSupport;
    for (int scale = 0; scale < analyzeDepth; ++scale) {
        const int step = 1 << scale;
        remaining -= 2 * step;
        const RectI nextRegion = expandRect(center, remaining, width, height);
        const int offsetX = nextRegion.x - region.x;
        const int offsetY = nextRegion.y - region.y;

        dev.dispatchFilterScale(
            *bufs.coarseBuf, *bufs.nextBuf, bufs.detailBuf.get(), nullptr,
            region.width, region.height, nextRegion.width, nextRegion.height,
            offsetX, offsetY, step, invVar[scale],
            0, 0, 0, 0, zeroThresh, 1u);

        const int centerOffX = center.x - nextRegion.x;
        const int centerOffY = center.y - nextRegion.y;
        const size_t energyOutOff = (tileIdx * static_cast<size_t>(analyzeDepth) + static_cast<size_t>(scale)) * 6u;
        dev.dispatchEnergyReduce(
            *bufs.detailBuf, *bufs.partialBuf, *bufs.tileEnergyBuf,
            nextRegion.width, nextRegion.height,
            centerOffX, centerOffY, center.width, center.height,
            energyOutOff);

        for (int pi = 0; pi < patchCount; ++pi) {
            const RectI patchRect{patches[pi].x, patches[pi].y, 64, 64};
            const RectI inter = intersectRect(center, patchRect);
            if (!inter.empty()) {
                const size_t patchBaseFloats =
                    (static_cast<size_t>(scale) * static_cast<size_t>(patchCount) + static_cast<size_t>(pi)) *
                    4096u * 3u;
                dev.dispatchExtractPatch(
                    *bufs.detailBuf, *bufs.patchBuf,
                    nextRegion.width,
                    inter.x - nextRegion.x, inter.y - nextRegion.y,
                    inter.x - patchRect.x, inter.y - patchRect.y,
                    inter.width, inter.height,
                    patchBaseFloats);
            }
        }

        std::swap(bufs.coarseBuf, bufs.nextBuf);
        region = nextRegion;
    }
}

bool finalizeEawAnalysis(
    EawDevice& dev,
    EawAnalyzeBuffers& bufs,
    size_t tileCount,
    int analyzeDepth,
    size_t tileEnergyTotalFloats,
    size_t patchTotalFloats,
    int width,
    int height,
    int patchCount,
    const float guideSigma[3],
    EawPatchSigmaFn patchSigmaFn,
    EawGpuAnalysis& analysis) {
    std::vector<float> energyHost(tileEnergyTotalFloats);
    dev.read(*bufs.tileEnergyBuf, tileEnergyTotalFloats, energyHost.data());
    if (!checkFiniteHost(energyHost, "GPU C5 analysis produced non-finite energy")) {
        return false;
    }

    std::vector<float> patchHost(std::max<size_t>(1, patchTotalFloats));
    if (patchTotalFloats > 0) {
        dev.read(*bufs.patchBuf, patchTotalFloats, patchHost.data());
        if (!checkFiniteHost(patchHost, "GPU C5 analysis produced non-finite patch details")) {
            return false;
        }
    }

    EawGpuAnalysis computed{};
    for (int c = 0; c < 3; ++c) computed.guideSigma[c] = guideSigma[c];
    const double totalPixels = static_cast<double>(width) * static_cast<double>(height);
    for (int scale = 0; scale < analyzeDepth; ++scale) {
        double sum[3]{0.0, 0.0, 0.0};
        for (size_t tileIdx = 0; tileIdx < tileCount; ++tileIdx) {
            const size_t base = (tileIdx * static_cast<size_t>(analyzeDepth) + static_cast<size_t>(scale)) * 6u;
            for (int c = 0; c < 3; ++c) {
                const double hi = static_cast<double>(energyHost[base + static_cast<size_t>(c) * 2u]);
                const double lo = static_cast<double>(energyHost[base + static_cast<size_t>(c) * 2u + 1u]);
                sum[c] += hi + lo;
            }
        }
        for (int c = 0; c < 3; ++c) {
            computed.energy[scale][c] = sum[c] / totalPixels;
        }
        const float* scalePatches = patchHost.data() +
            static_cast<size_t>(scale) * static_cast<size_t>(patchCount) * 4096u * 3u;
        patchSigmaFn(scalePatches, patchCount, computed.sigma[scale]);
    }

    analysis = computed;
    return true;
}

struct EawFilterBuffers {
    FilterBufferPtr fullSrcBuf;
    FilterBufferPtr fullOutBuf;
    FilterBufferPtr tileSrcBuf;
    FilterBufferPtr tileOutBuf;
    FilterBufferPtr coarseBuf;
    FilterBufferPtr nextBuf;
    FilterBufferPtr filteredBuf;
    FilterBufferPtr normBuf;
    FilterBufferPtr diffBuf;
    FilterBufferPtr tmpBuf;
    FilterBufferPtr varBuf;
};

void encodeEawFilterTile(
    EawDevice& dev,
    EawFilterBuffers& bufs,
    bool singleFullBuffers,
    int width,
    int height,
    const EawGpuModel& model,
    const float opp3[3],
    const float invVar[kEawDepth][3],
    const float thresholds[6][3],
    RectI center) {
    const RectI restoredRegion = expandRect(center, kEawRestoreBorder, width, height);
    RectI region = expandRect(restoredRegion, kEawSupport, width, height);
    const RectI initialRegion = region;

    if (singleFullBuffers) {
        dev.dispatchNormalizeOpponent(
            *bufs.fullSrcBuf, *bufs.coarseBuf,
            width, region.x, region.y, region.width, region.height,
            model, opp3);
    } else {
        dev.dispatchNormalizeOpponent(
            *bufs.tileSrcBuf, *bufs.coarseBuf,
            region.width, 0, 0, region.width, region.height,
            model, opp3);
    }

    int remaining = kEawSupport;
    for (int scale = 0; scale < kEawDepth; ++scale) {
        const int step = 1 << scale;
        remaining -= 2 * step;
        const RectI nextRegion = expandRect(restoredRegion, remaining, width, height);
        const int offsetX = nextRegion.x - region.x;
        const int offsetY = nextRegion.y - region.y;
        const int restoredOffX = restoredRegion.x - nextRegion.x;
        const int restoredOffY = restoredRegion.y - nextRegion.y;
        uint32_t flags = 2u;
        if (scale == 0) flags |= 4u;
        if (scale == kEawDepth - 1) flags |= 8u;

        dev.dispatchFilterScale(
            *bufs.coarseBuf, *bufs.nextBuf, nullptr, bufs.filteredBuf.get(),
            region.width, region.height, nextRegion.width, nextRegion.height,
            offsetX, offsetY, step, invVar[scale],
            restoredOffX, restoredOffY, restoredRegion.width, restoredRegion.height,
            thresholds[scale], flags);

        std::swap(bufs.coarseBuf, bufs.nextBuf);
        region = nextRegion;
    }

    if (singleFullBuffers) {
        dev.dispatchInvOpponentAndDiff(
            *bufs.filteredBuf, *bufs.fullSrcBuf, *bufs.normBuf, *bufs.diffBuf,
            width, restoredRegion.x, restoredRegion.y,
            restoredRegion.width, restoredRegion.height,
            model, opp3);
    } else {
        dev.dispatchInvOpponentAndDiff(
            *bufs.filteredBuf, *bufs.tileSrcBuf, *bufs.normBuf, *bufs.diffBuf,
            initialRegion.width,
            restoredRegion.x - initialRegion.x, restoredRegion.y - initialRegion.y,
            restoredRegion.width, restoredRegion.height,
            model, opp3);
    }

    dev.dispatchGaussianBlurH(*bufs.diffBuf, *bufs.tmpBuf, restoredRegion.width, restoredRegion.height);
    dev.dispatchGaussianBlurV(*bufs.tmpBuf, *bufs.varBuf, restoredRegion.width, restoredRegion.height);

    const int centerOffX = center.x - restoredRegion.x;
    const int centerOffY = center.y - restoredRegion.y;
    if (singleFullBuffers) {
        dev.dispatchRestoreCenter(
            *bufs.normBuf, *bufs.varBuf, *bufs.fullOutBuf,
            restoredRegion.width, centerOffX, centerOffY, center.width, center.height,
            model, width, center.x, center.y);
    } else {
        dev.dispatchRestoreCenter(
            *bufs.normBuf, *bufs.varBuf, *bufs.tileOutBuf,
            restoredRegion.width, centerOffX, centerOffY, center.width, center.height,
            model, center.width, 0, 0);
    }
}

#endif

}

#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)

bool runEawAnalyzeDevice(
    EawDevice& dev,
    const float* rgb, int width, int height,
    const EawGpuModel& model,
    const EawGpuPatch* patches, int patchCount,
    const float guideSigma[3],
    EawPatchSigmaFn patchSigmaFn,
    EawGpuAnalysis& analysis,
    int analyzeDepth)
{
    analyzeDepth = std::clamp(analyzeDepth, 1, kEawDepth);
    const int activeSupport = supportForAnalyzeDepth(analyzeDepth);
    const size_t maxFloats = dev.maxBufferFloats();
    const int tileSize = chooseTileSize(maxFloats, false);
    if (tileSize <= 0) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Device buffer limit too small for C5 EAW tiles"
        };
        return false;
    }

    const size_t fullImageFloats = static_cast<size_t>(width) * static_cast<size_t>(height) * 3u;
    const bool uploadFullOnce = fullImageFloats <= maxFloats &&
        fullImageFloats * sizeof(float) <= dev.maxSingleUploadBytes();

    const auto tiles = makeTiles(width, height, tileSize);
    const size_t maxTilePixels = static_cast<size_t>(tileSize) * static_cast<size_t>(tileSize);
    const size_t maxWorkgroups = (maxTilePixels + kWorkgroupSize - 1u) / kWorkgroupSize;
    const uint64_t maxRegionDim = static_cast<uint64_t>(tileSize) + 2ULL * static_cast<uint64_t>(activeSupport);
    const size_t maxRegionFloats = static_cast<size_t>(maxRegionDim * maxRegionDim * 3ULL);
    const size_t maxRegionCap = std::min(fullImageFloats + 3u, maxRegionFloats);
    const size_t patchTotalFloats = static_cast<size_t>(analyzeDepth) * static_cast<size_t>(patchCount) * 4096u * 3u;
    const size_t tileEnergyTotalFloats = tiles.size() * static_cast<size_t>(analyzeDepth) * 6u;

    if (patchTotalFloats > maxFloats || tileEnergyTotalFloats > maxFloats) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Device buffer limit too small for C5 EAW analysis buffers"
        };
        return false;
    }

    EawAnalyzeBuffers bufs;
    bufs.fullSrcBuf = uploadFullOnce ? dev.allocate(fullImageFloats, rgb) : nullptr;
    bufs.tileSrcBuf = uploadFullOnce ? nullptr : dev.allocate(maxRegionCap);
    bufs.coarseBuf = dev.allocate(maxRegionCap);
    bufs.nextBuf = dev.allocate(maxRegionCap);
    bufs.detailBuf = dev.allocate(maxRegionCap);
    bufs.partialBuf = dev.allocate(maxWorkgroups * 6u);
    bufs.tileEnergyBuf = dev.allocate(tileEnergyTotalFloats);
    bufs.patchBuf = dev.allocate(std::max<size_t>(1, patchTotalFloats));

    float opp3[3]{};
    computeOpponentCoeffs(opp3);
    float invVar[kEawDepth][3]{};
    computeInverseVariances(guideSigma, invVar);
    const float zeroThresh[3]{0.0f, 0.0f, 0.0f};
    std::vector<float> regionScratch;

    constexpr size_t kAnalyzeTilesPerBatch = 16u;
    for (size_t tileIdx = 0; tileIdx < tiles.size();) {
        checkProcessingCancellation();
        if (!uploadFullOnce) {
            const RectI region = expandRect(tiles[tileIdx], activeSupport, width, height);
            packRegion(rgb, width, region, regionScratch);
            dev.write(*bufs.tileSrcBuf, regionScratch.size(), regionScratch.data());
            dev.beginBatch();
            encodeEawAnalyzeTile(dev, bufs, false, width, height, analyzeDepth, model, patches, patchCount,
                opp3, invVar, zeroThresh, tileIdx, tiles[tileIdx]);
            if (!dev.endBatch()) return false;
            ++tileIdx;
        } else {
            const size_t batchEnd = std::min(tiles.size(), tileIdx + kAnalyzeTilesPerBatch);
            dev.beginBatch();
            for (; tileIdx < batchEnd; ++tileIdx) {
                encodeEawAnalyzeTile(dev, bufs, true, width, height, analyzeDepth, model, patches, patchCount,
                    opp3, invVar, zeroThresh, tileIdx, tiles[tileIdx]);
            }
            if (!dev.endBatch()) return false;
        }
    }

    return finalizeEawAnalysis(
        dev, bufs, tiles.size(), analyzeDepth, tileEnergyTotalFloats, patchTotalFloats,
        width, height, patchCount, guideSigma, patchSigmaFn, analysis);
}

bool runEawFilterDevice(
    EawDevice& dev,
    const float* rgb, int width, int height,
    const EawGpuModel& model,
    const float guideSigma[3],
    const float thresholds[6][3],
    float* outputRgb)
{
    const size_t maxFloats = dev.maxBufferFloats();
    const size_t fullImageFloats = static_cast<size_t>(width) * static_cast<size_t>(height) * 3u;
    const bool singleFullBuffers = fullImageFloats <= maxFloats &&
        fullImageFloats * sizeof(float) <= dev.maxSingleUploadBytes();
    const bool preferLargeTile = singleFullBuffers &&
        static_cast<uint64_t>(width) * static_cast<uint64_t>(height) >= 2000000ULL;
    const int tileSize = chooseTileSize(maxFloats, preferLargeTile);
    if (tileSize <= 0) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Device buffer limit too small for C5 EAW filter tiles"
        };
        return false;
    }

    const auto tiles = makeTiles(width, height, tileSize);
    const uint64_t maxRegionDim = static_cast<uint64_t>(tileSize) + 2ULL * (kEawSupport + kEawRestoreBorder);
    const uint64_t maxRestoredDim = static_cast<uint64_t>(tileSize) + 2ULL * kEawRestoreBorder;
    const size_t maxRegionCap = std::min(fullImageFloats + 3u, static_cast<size_t>(maxRegionDim * maxRegionDim * 3ULL));
    const size_t maxRestoredCap = std::min(fullImageFloats + 3u, static_cast<size_t>(maxRestoredDim * maxRestoredDim * 3ULL));
    const size_t maxCenterCap = std::min(fullImageFloats, static_cast<size_t>(tileSize) * static_cast<size_t>(tileSize) * 3u);

    EawFilterBuffers bufs;
    bufs.fullSrcBuf = singleFullBuffers ? dev.allocate(fullImageFloats, rgb) : nullptr;
    bufs.fullOutBuf = singleFullBuffers ? dev.allocate(fullImageFloats) : nullptr;
    bufs.tileSrcBuf = singleFullBuffers ? nullptr : dev.allocate(maxRegionCap);
    bufs.tileOutBuf = singleFullBuffers ? nullptr : dev.allocate(maxCenterCap);
    bufs.coarseBuf = dev.allocate(maxRegionCap);
    bufs.nextBuf = dev.allocate(maxRegionCap);
    bufs.filteredBuf = dev.allocate(maxRestoredCap);
    bufs.normBuf = dev.allocate(maxRestoredCap);
    bufs.diffBuf = dev.allocate(maxRestoredCap);
    bufs.tmpBuf = dev.allocate(maxRestoredCap);
    bufs.varBuf = dev.allocate(maxRestoredCap);

    float opp3[3]{};
    computeOpponentCoeffs(opp3);
    float invVar[kEawDepth][3]{};
    computeInverseVariances(guideSigma, invVar);

    std::vector<float> stagedHostOutput;
    if (!singleFullBuffers) {
        stagedHostOutput.resize(fullImageFloats);
    }
    std::vector<float> regionScratch;
    std::vector<float> tileOutScratch;

    constexpr size_t kFilterTilesPerBatch = 8u;
    for (size_t tileIdx = 0; tileIdx < tiles.size();) {
        checkProcessingCancellation();
        if (!singleFullBuffers) {
            const RectI center = tiles[tileIdx];
            const RectI restoredRegion = expandRect(center, kEawRestoreBorder, width, height);
            const RectI region = expandRect(restoredRegion, kEawSupport, width, height);
            packRegion(rgb, width, region, regionScratch);
            dev.write(*bufs.tileSrcBuf, regionScratch.size(), regionScratch.data());
            dev.beginBatch();
            encodeEawFilterTile(dev, bufs, false, width, height, model, opp3, invVar, thresholds, center);
            if (!dev.endBatch()) return false;
            const size_t centerFloats = static_cast<size_t>(center.width) * static_cast<size_t>(center.height) * 3u;
            tileOutScratch.resize(centerFloats);
            dev.read(*bufs.tileOutBuf, centerFloats, tileOutScratch.data());
            if (!checkFiniteHost(tileOutScratch, "GPU C5 wavelet produced non-finite output")) {
                return false;
            }
            const size_t rowFloats = static_cast<size_t>(center.width) * 3u;
            for (int y = 0; y < center.height; ++y) {
                float* dstRow = stagedHostOutput.data() + (static_cast<size_t>(center.y + y) * width + center.x) * 3u;
                std::memcpy(dstRow, tileOutScratch.data() + static_cast<size_t>(y) * rowFloats, rowFloats * sizeof(float));
            }
            ++tileIdx;
        } else {
            const size_t batchEnd = std::min(tiles.size(), tileIdx + kFilterTilesPerBatch);
            dev.beginBatch();
            for (; tileIdx < batchEnd; ++tileIdx) {
                encodeEawFilterTile(dev, bufs, true, width, height, model, opp3, invVar, thresholds, tiles[tileIdx]);
            }
            if (!dev.endBatch()) return false;
        }
    }

    if (singleFullBuffers) {
        bool finite = false;
        if (dev.checkFiniteBuffer(*bufs.fullOutBuf, fullImageFloats, finite)) {
            if (!finite) {
                lastGpuFilterOutcome() = {
                    GpuFailureKind::ProcessingError,
                    GpuBackendFault::FilterError,
                    "GPU C5 wavelet produced non-finite output"
                };
                return false;
            }
            dev.read(*bufs.fullOutBuf, fullImageFloats, outputRgb);
        } else {
            std::vector<float> fullCheck(fullImageFloats);
            dev.read(*bufs.fullOutBuf, fullImageFloats, fullCheck.data());
            if (!checkFiniteHost(fullCheck, "GPU C5 wavelet produced non-finite output")) {
                return false;
            }
            std::memcpy(outputRgb, fullCheck.data(), fullImageFloats * sizeof(float));
        }
    } else {
        std::memcpy(outputRgb, stagedHostOutput.data(), fullImageFloats * sizeof(float));
    }
    return true;
}

#endif

}
