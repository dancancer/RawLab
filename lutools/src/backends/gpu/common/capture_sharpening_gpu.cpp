#include "backends/gpu/common/compute_denoise.h"

#include "base/gpu_memory_budget.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"
#include "base/simulated_vram.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace sony2fuji {
namespace {

constexpr float kCornerBoostThreshold = 1e-4f;
#if defined(__ANDROID__) || defined(SONY2FUJI_ENABLE_GLES)
constexpr uint64_t kMobileCaptureBandBudgetBytes = 96ull * 1024ull * 1024ull;
#else
constexpr uint64_t kDesktopCaptureBandBudgetBytes = 128ull * 1024ull * 1024ull;
#endif
constexpr uint64_t kMinCaptureBandBudgetBytes = 16ull * 1024ull * 1024ull;

uint64_t resolveComputeCaptureBandBudget() noexcept {
#if defined(__ANDROID__) || defined(SONY2FUJI_ENABLE_GLES)
    const GpuMemoryBudget mobile = resolveAndroidGlesMemoryBudget(0u, kMobileCaptureBandBudgetBytes);
    const uint64_t raw = mobile.bandBudgetBytes > 0 ? mobile.bandBudgetBytes : (32ull * 1024ull * 1024ull);
    uint64_t budget = std::clamp(raw, kMinCaptureBandBudgetBytes, kMobileCaptureBandBudgetBytes);
#else
    const GpuMemoryBudget mem = defaultD3D11MemoryBudget(kDesktopCaptureBandBudgetBytes);
    const uint64_t raw = mem.bandBudgetBytes > 0 ? mem.bandBudgetBytes : kDesktopCaptureBandBudgetBytes;
    uint64_t budget = std::clamp(raw, kMinCaptureBandBudgetBytes, kDesktopCaptureBandBudgetBytes);
#endif
    const uint64_t simVram = simulatedVramBytes();
    if (simVram > 0u) budget = std::min(budget, simVram);
    return budget;
}

bool bandHasClippedRows(const std::vector<uint8_t>& rowHasClip, int height,
                        int firstRow, int lastRow, int radius) noexcept {
    if (rowHasClip.empty()) return false;
    const int lo = std::max(0, firstRow - radius);
    const int hi = std::min(height, lastRow + radius);
    for (int y = lo; y < hi; ++y) {
        if (rowHasClip[static_cast<size_t>(y)]) return true;
    }
    return false;
}

void dispatchStage(FilterDevice& device, FilterParams& p, FilterStage stage,
                   FilterBuffer& srcA, FilterBuffer* srcB,
                   FilterBuffer& dstA, FilterBuffer* dstB = nullptr) {
    p.stage = static_cast<uint32_t>(stage);
    device.dispatch(p, srcA, srcB, dstA, dstB);
}

void loadLumaBand(const CaptureSharpeningGpuRequest& req,
                  int firstRow, int lastRow, int bandStart,
                  const std::vector<float>& savedLuma, int savedFirst, int savedRows,
                  std::vector<float>& outLuma) {
    const int width = req.width;
    const int rows = lastRow - firstRow;
    outLuma.resize(static_cast<size_t>(rows) * static_cast<size_t>(width));
    int copiedRows = 0;
    if (savedRows > 0 && firstRow >= savedFirst && firstRow < savedFirst + savedRows) {
        const int savedEnd = std::min({bandStart, lastRow, savedFirst + savedRows});
        copiedRows = std::max(0, savedEnd - firstRow);
        for (int r = 0; r < copiedRows; ++r) {
            const int y = firstRow + r;
            const float* src = savedLuma.data() + static_cast<size_t>(y - savedFirst) * static_cast<size_t>(width);
            float* dst = outLuma.data() + static_cast<size_t>(r) * static_cast<size_t>(width);
            std::copy_n(src, width, dst);
        }
    }
    if (rows > copiedRows) {
        const float w0 = req.lumaWeights[0];
        const float w1 = req.lumaWeights[1];
        const float w2 = req.lumaWeights[2];
        parallelRowRanges(rows - copiedRows, width, [&](int a, int b) {
            for (int r = a + copiedRows; r < b + copiedRows; ++r) {
                const uint16_t (*pixels)[4] =
                    req.image + static_cast<size_t>(firstRow + r) * static_cast<size_t>(width);
                float* dst = outLuma.data() + static_cast<size_t>(r) * static_cast<size_t>(width);
                for (int x = 0; x < width; ++x) {
                    dst[x] = std::max(0.0f, w0 * pixels[x][0] + w1 * pixels[x][1] + w2 * pixels[x][2]);
                }
            }
        });
    }
}

void saveLumaOverlap(const std::vector<float>& luma, int width, int firstRow, int bandEnd, int halo,
                     std::vector<float>& savedLuma, int& savedFirst, int& savedRows) {
    savedFirst = std::max(firstRow, bandEnd - halo);
    savedRows = std::max(0, bandEnd - savedFirst);
    savedLuma.resize(static_cast<size_t>(savedRows) * static_cast<size_t>(width));
    for (int y = savedFirst; y < bandEnd; ++y) {
        const float* src = luma.data() + static_cast<size_t>(y - firstRow) * static_cast<size_t>(width);
        float* dst = savedLuma.data() + static_cast<size_t>(y - savedFirst) * static_cast<size_t>(width);
        std::copy_n(src, width, dst);
    }
}

void applyGainBand(uint16_t (*image)[4], int width, int bandStart, int outRows, const float* gain) {
    parallelRowRanges(outRows, width, [&](int lo, int hi) {
        for (int by = lo; by < hi; ++by) {
            const float* gRow = gain + static_cast<size_t>(by) * static_cast<size_t>(width);
            uint16_t (*pixels)[4] = image + static_cast<size_t>(bandStart + by) * static_cast<size_t>(width);
            for (int x = 0; x < width; ++x) {
                const float g = gRow[x];
                if (g == 1.0f) continue;
                for (int c = 0; c < 3; ++c) {
                    const float value = static_cast<float>(pixels[x][c]) * g;
                    pixels[x][c] = static_cast<uint16_t>(std::clamp(std::lround(value), 0L, 65535L));
                }
            }
        }
    });
}

void runDualKernelDeconvolve(FilterDevice& device,
                             FilterParams& p,
                             int iterations,
                             float sigma,
                             uint32_t psfRadius,
                             float sigmaCorner,
                             uint32_t psfCornerRadius,
                             FilterBufferPtr& luma,
                             FilterBufferPtr& estimate,
                             FilterBufferPtr& work,
                             FilterBufferPtr& work2,
                             FilterBufferPtr& scratch) {
    for (int it = 0; it < iterations; ++it) {
        FilterBuffer& current = (it == 0) ? *luma : *estimate;
        p.sigma = sigma;
        p.radius = psfRadius;
        p.direction = 0u;
        dispatchStage(device, p, FilterStage::CaptureGaussH, current, nullptr, *scratch);
        dispatchStage(device, p, FilterStage::CaptureGaussV, *scratch, nullptr, *work);

        p.sigma = sigmaCorner;
        p.radius = psfCornerRadius;
        dispatchStage(device, p, FilterStage::CaptureGaussH, current, nullptr, *scratch);
        p.direction = 3u;
        dispatchStage(device, p, FilterStage::CaptureGaussV, *scratch, work.get(), *work2);

        p.direction = 2u;
        dispatchStage(device, p, FilterStage::CaptureMaskAndOps, *luma, work2.get(), *work, scratch.get());
        work2.swap(scratch);

        p.sigma = sigma;
        p.radius = psfRadius;
        p.direction = 0u;
        dispatchStage(device, p, FilterStage::CaptureGaussH, *work, nullptr, *scratch);
        dispatchStage(device, p, FilterStage::CaptureGaussV, *scratch, nullptr, *work);

        p.sigma = sigmaCorner;
        p.radius = psfCornerRadius;
        dispatchStage(device, p, FilterStage::CaptureGaussH, *work2, nullptr, *scratch);
        p.direction = 4u;
        dispatchStage(device, p, FilterStage::CaptureGaussV, *scratch, work.get(), *work2);

        p.direction = 3u;
        dispatchStage(device, p, FilterStage::CaptureMaskAndOps, current, work2.get(), *scratch);
        estimate.swap(scratch);
    }
}

void runSingleKernelDeconvolve(FilterDevice& device,
                               FilterParams& p,
                               int iterations,
                               float sigma,
                               uint32_t psfRadius,
                               FilterBufferPtr& luma,
                               FilterBufferPtr& estimate,
                               FilterBufferPtr& work,
                               FilterBufferPtr& scratch) {
    p.sigma = sigma;
    p.radius = psfRadius;
    for (int it = 0; it < iterations; ++it) {
        FilterBuffer& current = (it == 0) ? *luma : *estimate;
        p.direction = 0u;
        dispatchStage(device, p, FilterStage::CaptureGaussH, current, nullptr, *scratch);
        p.direction = 1u;
        dispatchStage(device, p, FilterStage::CaptureGaussV, *scratch, luma.get(), *work);

        p.direction = 0u;
        dispatchStage(device, p, FilterStage::CaptureGaussH, *work, nullptr, *scratch);
        p.direction = 2u;
        dispatchStage(device, p, FilterStage::CaptureGaussV, *scratch, &current, *work);
        estimate.swap(work);
    }
}

struct ComputeCaptureBuffers {
    FilterBufferPtr luma;
    FilterBufferPtr mask;
    FilterBufferPtr estimate;
    FilterBufferPtr work;
    FilterBufferPtr scratch;
    FilterBufferPtr work2;
    FilterBufferPtr guard;
    FilterBufferPtr rowSums;
};

struct ComputeCaptureConfig {
    int width = 0;
    int height = 0;
    int halo = 0;
    int bandRows = 0;
    bool useDualKernel = false;
    bool hasClip = false;
    float sigmaCorner = 0.0f;
    uint32_t psfRadius = 1u;
    uint32_t psfCornerRadius = 1u;
    float cx = 0.0f;
    float cy = 0.0f;
    float invRmax = 1.0f;
};

bool runComputeCaptureBand(FilterDevice& device,
                           const CaptureSharpeningGpuRequest& request,
                           const ComputeCaptureConfig& cfg,
                           const std::vector<uint8_t>& rowHasClip,
                           int first,
                           int last,
                           int bandStart,
                           int bandEnd,
                           ComputeCaptureBuffers& bufs,
                           std::vector<float>& cpuLuma,
                           std::vector<float>& savedLuma,
                           int& savedFirst,
                           int& savedRows,
                           std::vector<uint8_t>& dilatedScratch,
                           std::vector<float>& cpuGuard,
                           std::vector<float>& cpuGain,
                           std::vector<float>& cpuRowSums,
                           double& totalMaskSum) {
    const int width = cfg.width;
    const int outRows = bandEnd - bandStart;
    const int rows = last - first;
    const int outOffset = bandStart - first;
    const size_t bandPixels = static_cast<size_t>(rows) * static_cast<size_t>(width);

    loadLumaBand(request, first, last, bandStart, savedLuma, savedFirst, savedRows, cpuLuma);
    saveLumaOverlap(cpuLuma, width, first, bandEnd, cfg.halo, savedLuma, savedFirst, savedRows);
    device.write(*bufs.luma, bandPixels, cpuLuma.data());

    FilterParams p{};
    p.width = static_cast<uint32_t>(width);
    p.height = static_cast<uint32_t>(rows);
    p.channels = 1u;
    p.count = static_cast<uint32_t>(bandPixels);
    p.sourceRow = static_cast<uint32_t>(first);
    p.roiRect[0] = cfg.cx;
    p.roiRect[1] = cfg.cy;
    p.roiRect[2] = cfg.invRmax;

    p.sigma = 1.0f;
    p.radius = 3u;
    p.direction = 0u;
    dispatchStage(device, p, FilterStage::CaptureGaussH, *bufs.luma, nullptr, *bufs.scratch);
    dispatchStage(device, p, FilterStage::CaptureGaussV, *bufs.scratch, nullptr, *bufs.work);

    p.vignette[0] = request.noiseA;
    p.vignette[1] = request.noiseB;
    p.vignette[2] = request.detailNoiseResponse;
    p.grain[0] = request.maskLow;
    p.grain[1] = request.maskHigh;
    p.direction = 0u;
    dispatchStage(device, p, FilterStage::CaptureMaskAndOps, *bufs.work, bufs.luma.get(), *bufs.scratch);

    p.sigma = 1.0f;
    p.radius = 3u;
    p.direction = 0u;
    dispatchStage(device, p, FilterStage::CaptureGaussH, *bufs.scratch, nullptr, *bufs.work);
    dispatchStage(device, p, FilterStage::CaptureGaussV, *bufs.work, nullptr, *bufs.mask);

    if (cfg.hasClip && bandHasClippedRows(rowHasClip, cfg.height, first, last, request.clipGuardRadius)) {
        buildCaptureClipGuardBand(request.clipBits, request.clipRowBytes, width, cfg.height, rowHasClip,
                                  request.clipGuardRadius, first, last, dilatedScratch, cpuGuard);
        device.write(*bufs.guard, bandPixels, cpuGuard.data());
        p.sigma = 1.0f;
        p.radius = 3u;
        p.direction = 0u;
        dispatchStage(device, p, FilterStage::CaptureGaussH, *bufs.guard, nullptr, *bufs.scratch);
        p.direction = 5u;
        dispatchStage(device, p, FilterStage::CaptureGaussV, *bufs.scratch, bufs.guard.get(), *bufs.work);
        p.direction = 1u;
        dispatchStage(device, p, FilterStage::CaptureMaskAndOps, *bufs.mask, bufs.work.get(), *bufs.scratch);
        bufs.mask.swap(bufs.scratch);
    }

    if (cfg.useDualKernel) {
        runDualKernelDeconvolve(device, p, request.iterations, request.sigma, cfg.psfRadius,
                                cfg.sigmaCorner, cfg.psfCornerRadius,
                                bufs.luma, bufs.estimate, bufs.work, bufs.work2, bufs.scratch);
    } else {
        runSingleKernelDeconvolve(device, p, request.iterations, request.sigma, cfg.psfRadius,
                                  bufs.luma, bufs.estimate, bufs.work, bufs.scratch);
    }

    const size_t outPixels = static_cast<size_t>(outRows) * static_cast<size_t>(width);
    p.outputRow = static_cast<uint32_t>(outOffset);
    p.count = static_cast<uint32_t>(outPixels);
    p.direction = 4u;
    dispatchStage(device, p, FilterStage::CaptureMaskAndOps, *bufs.estimate, bufs.luma.get(), *bufs.scratch);
    p.direction = 5u;
    dispatchStage(device, p, FilterStage::CaptureMaskAndOps, *bufs.scratch, bufs.mask.get(), *bufs.work);
    p.direction = 0u;
    p.epsilon = request.rangeTolerance;
    dispatchStage(device, p, FilterStage::CaptureGainAndSum, *bufs.luma, bufs.work.get(), *bufs.scratch);

    if (request.collectStats) {
        p.direction = 1u;
        p.count = static_cast<uint32_t>(outRows);
        dispatchStage(device, p, FilterStage::CaptureGainAndSum, *bufs.mask, nullptr, *bufs.rowSums);
    }

    cpuGain.resize(outPixels);
    device.read(*bufs.scratch, outPixels, cpuGain.data());
    if (!std::all_of(cpuGain.begin(), cpuGain.end(), [](float v) { return std::isfinite(v); })) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::ProcessingError,
            GpuBackendFault::FilterError,
            "GPU capture sharpening produced non-finite gain"
        };
        return false;
    }
    if (request.collectStats) {
        cpuRowSums.resize(static_cast<size_t>(outRows));
        device.read(*bufs.rowSums, static_cast<size_t>(outRows), cpuRowSums.data());
        for (float s : cpuRowSums) {
            if (!std::isfinite(s)) {
                lastGpuFilterOutcome() = {
                    GpuFailureKind::ProcessingError,
                    GpuBackendFault::FilterError,
                    "GPU capture sharpening produced non-finite mask sum"
                };
                return false;
            }
            totalMaskSum += static_cast<double>(s);
        }
    }
    return true;
}

bool tryAllocateComputeCaptureStaging(int width, int height,
                                      std::vector<float>& stagedGains) noexcept {
    const uint64_t pixelCount = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    const uint64_t stagedBytes = pixelCount * sizeof(float);
#if defined(__ANDROID__) || defined(SONY2FUJI_ENABLE_GLES)
    uint64_t maxStagedGainBytes = 64ull * 1024ull * 1024ull;
#else
    uint64_t maxStagedGainBytes = 256ull * 1024ull * 1024ull;
#endif
    const uint64_t simVram = simulatedVramBytes();
    if (simVram > 0u) maxStagedGainBytes = std::min(maxStagedGainBytes, simVram / 2u);
    if (stagedBytes > maxStagedGainBytes) {
        return false;
    }
    try {
        stagedGains.resize(static_cast<size_t>(pixelCount));
        return true;
    } catch (const std::bad_alloc&) {
        stagedGains.clear();
        stagedGains.shrink_to_fit();
        return false;
    }
}

} // namespace

int captureSharpeningHaloRows(float sigma, float cornerBoost, int iterations, int clipGuardRadius) noexcept {
    const float maxSigma = sigma + std::max(0.0f, cornerBoost);
    const int psfRadius = std::max(1, static_cast<int>(std::ceil(3.0f * maxSigma)));
    return std::max({32, 2 * iterations * psfRadius, clipGuardRadius + 8, 7});
}

size_t countCaptureClipRows(const uint8_t* clipBits, size_t clipRowBytes, int width, int height,
                            std::vector<uint8_t>& outRowHasClip) {
    outRowHasClip.assign(static_cast<size_t>(std::max(0, height)), 0u);
    if (!clipBits || clipRowBytes == 0 || width <= 0 || height <= 0) return 0u;
    size_t total = 0u;
    for (int y = 0; y < height; ++y) {
        const uint8_t* bits = clipBits + static_cast<size_t>(y) * clipRowBytes;
        size_t rowCount = 0u;
        for (size_t i = 0; i < clipRowBytes; ++i) {
            uint8_t v = bits[i];
            if (i + 1u == clipRowBytes && (width & 7)) {
                v &= static_cast<uint8_t>((1u << (width & 7)) - 1u);
            }
            while (v) {
                rowCount += v & 1u;
                v >>= 1u;
            }
        }
        outRowHasClip[static_cast<size_t>(y)] = rowCount > 0u ? 1u : 0u;
        total += rowCount;
    }
    return total;
}

void buildCaptureClipGuardBand(const uint8_t* clipBits, size_t clipRowBytes, int width, int height,
                               const std::vector<uint8_t>& rowHasClip, int clipGuardRadius,
                               int firstRow, int lastRow,
                               std::vector<uint8_t>& dilatedScratch,
                               std::vector<float>& outGuard) {
    const int rows = lastRow - firstRow;
    const int radius = std::max(0, clipGuardRadius);
    outGuard.assign(static_cast<size_t>(rows) * static_cast<size_t>(width), 0.0f);
    if (!clipBits || rows <= 0 || width <= 0) return;

    std::vector<int> reach(static_cast<size_t>(2 * radius + 1));
    for (int dy = -radius; dy <= radius; ++dy) {
        reach[static_cast<size_t>(dy + radius)] =
            static_cast<int>(std::floor(std::sqrt(static_cast<double>(radius * radius - dy * dy)) + 1e-9));
    }
    const int firstSource = std::max(0, firstRow - radius);
    const int lastSource = std::min(height, lastRow + radius);
    const int reaches = radius + 1;
    dilatedScratch.assign(
        static_cast<size_t>(lastSource - firstSource) * static_cast<size_t>(reaches) * static_cast<size_t>(width), 0u);

    auto testBit = [clipBits, clipRowBytes](int x, int y) noexcept -> bool {
        return (clipBits[static_cast<size_t>(y) * clipRowBytes + static_cast<size_t>(x >> 3)] & (1u << (x & 7))) != 0u;
    };

    parallelRowRanges(lastSource - firstSource, width, [&](int a, int b) {
        std::vector<int> prefix(static_cast<size_t>(width) + 1u);
        for (int i = a; i < b; ++i) {
            const int y = firstSource + i;
            if (!rowHasClip[static_cast<size_t>(y)]) continue;
            prefix[0] = 0;
            for (int x = 0; x < width; ++x) {
                prefix[static_cast<size_t>(x) + 1u] = prefix[static_cast<size_t>(x)] + (testBit(x, y) ? 1 : 0);
            }
            for (int reachX = 0; reachX <= radius; ++reachX) {
                uint8_t* out = dilatedScratch.data() +
                    (static_cast<size_t>(i) * static_cast<size_t>(reaches) + static_cast<size_t>(reachX)) *
                    static_cast<size_t>(width);
                for (int x = 0; x < width; ++x) {
                    const int lo = std::max(0, x - reachX);
                    const int hi = std::min(width - 1, x + reachX);
                    out[x] = (prefix[static_cast<size_t>(hi) + 1u] - prefix[static_cast<size_t>(lo)]) > 0 ? 1u : 0u;
                }
            }
        }
    });

    parallelRowRanges(rows, width, [&](int a, int b) {
        for (int r = a; r < b; ++r) {
            float* out = outGuard.data() + static_cast<size_t>(r) * static_cast<size_t>(width);
            const int y = firstRow + r;
            for (int dy = -radius; dy <= radius; ++dy) {
                const int yy = y + dy;
                if (yy < 0 || yy >= height || !rowHasClip[static_cast<size_t>(yy)]) continue;
                const uint8_t* in = dilatedScratch.data() +
                    (static_cast<size_t>(yy - firstSource) * static_cast<size_t>(reaches) +
                     static_cast<size_t>(reach[static_cast<size_t>(dy + radius)])) *
                    static_cast<size_t>(width);
                for (int x = 0; x < width; ++x) {
                    if (in[x]) out[x] = 1.0f;
                }
            }
        }
    });
}

bool validateCaptureSharpeningGpuRequest(const CaptureSharpeningGpuRequest& req) noexcept {
    if (!req.image || req.width <= 0 || req.height <= 0) return false;
    if (!std::isfinite(req.sigma) || req.sigma <= 0.0f || req.sigma > 4.0f) return false;
    if (req.iterations < 0 || req.iterations > 10) return false;
    if (!std::isfinite(req.maskLow) || !std::isfinite(req.maskHigh) || !(req.maskHigh > req.maskLow)) return false;
    if (req.clipGuardRadius < 0 || req.clipGuardRadius > 16) return false;
    if (!std::isfinite(req.rangeTolerance) || req.bandRows < 0) return false;
    if (!std::isfinite(req.cornerBoost) || req.cornerBoost < 0.0f || req.cornerBoost > 0.50f) return false;
    if (!std::isfinite(req.noiseA) || !std::isfinite(req.noiseB)) return false;
    if (!std::isfinite(req.detailNoiseResponse) || req.detailNoiseResponse <= 0.0f) return false;
    for (int c = 0; c < 3; ++c) {
        if (!std::isfinite(req.lumaWeights[c])) return false;
    }
    if (req.clipBits && req.clipRowBytes != (static_cast<size_t>(req.width) + 7u) / 8u) return false;
    return true;
}

bool computeCaptureSharpening(FilterDevice& device, const CaptureSharpeningGpuRequest& request,
                              CaptureSharpeningGpuResult* result) {
    if (result) {
        *result = {};
        result->errorCode = ErrorCode::Success;
    }
    if (!validateCaptureSharpeningGpuRequest(request)) {
        if (result) result->errorCode = ErrorCode::InvalidFormat;
        return false;
    }
    if (request.iterations == 0) {
        if (result) {
            result->applied = false;
            result->errorCode = ErrorCode::Success;
        }
        return true;
    }

    ComputeCaptureConfig cfg;
    cfg.width = request.width;
    cfg.height = request.height;
    cfg.useDualKernel = request.cornerBoost > kCornerBoostThreshold;
    cfg.sigmaCorner = request.sigma + request.cornerBoost;
    cfg.psfRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::ceil(3.0f * request.sigma))));
    cfg.psfCornerRadius = cfg.useDualKernel
        ? static_cast<uint32_t>(std::max(1, static_cast<int>(std::ceil(3.0f * cfg.sigmaCorner))))
        : 1u;
    cfg.halo = captureSharpeningHaloRows(request.sigma, request.cornerBoost,
                                         request.iterations, request.clipGuardRadius);

    std::vector<uint8_t> rowHasClip;
    const size_t clippedPixels = countCaptureClipRows(
        request.clipBits, request.clipRowBytes, cfg.width, cfg.height, rowHasClip);
    cfg.hasClip = clippedPixels > 0u;

    const uint64_t planeCount = 5u + (cfg.useDualKernel ? 1u : 0u) + (cfg.hasClip ? 1u : 0u);
    const uint64_t budgetBytes = resolveComputeCaptureBandBudget();
    const uint64_t rowBytes = static_cast<uint64_t>(cfg.width) * planeCount * sizeof(float);
    const uint64_t maxTotalRowsByBudget = rowBytes > 0 ? (budgetBytes / rowBytes) : 0u;
    const uint64_t maxTotalRowsByIndex = (UINT32_MAX / 4u) / static_cast<uint64_t>(cfg.width);
    const uint64_t maxTotalRowsAllowed = std::min(maxTotalRowsByBudget, maxTotalRowsByIndex);
    if (maxTotalRowsAllowed <= static_cast<uint64_t>(2 * cfg.halo) + 15u &&
        maxTotalRowsAllowed < static_cast<uint64_t>(cfg.height)) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::OutOfMemory,
            GpuBackendFault::VramBudget,
            "Capture sharpening band exceeds GPU memory budget"
        };
        if (result) result->errorCode = ErrorCode::OutOfMemory;
        return false;
    }

    int maxFittingBandRows = static_cast<int>(std::min<uint64_t>(
        static_cast<uint64_t>(cfg.height),
        maxTotalRowsAllowed >= static_cast<uint64_t>(cfg.height)
            ? static_cast<uint64_t>(cfg.height)
            : (maxTotalRowsAllowed - static_cast<uint64_t>(2 * cfg.halo))));
    maxFittingBandRows = std::max(1, maxFittingBandRows);
    cfg.bandRows = request.bandRows > 0
        ? std::clamp(request.bandRows, 1, maxFittingBandRows)
        : std::min(cfg.height, std::clamp(maxFittingBandRows, 16, 256));
    const int maxTotalRows = std::min(cfg.height, cfg.bandRows + 2 * cfg.halo);
    const size_t maxBandPixels = static_cast<size_t>(maxTotalRows) * static_cast<size_t>(cfg.width);

    ComputeCaptureBuffers bufs;
    bufs.luma = device.allocate(maxBandPixels);
    bufs.mask = device.allocate(maxBandPixels);
    bufs.estimate = device.allocate(maxBandPixels);
    bufs.work = device.allocate(maxBandPixels);
    bufs.scratch = device.allocate(maxBandPixels);
    if (cfg.useDualKernel) bufs.work2 = device.allocate(maxBandPixels);
    if (cfg.hasClip) bufs.guard = device.allocate(maxBandPixels);
    if (request.collectStats) bufs.rowSums = device.allocate(static_cast<size_t>(cfg.bandRows));

    cfg.cx = 0.5f * static_cast<float>(cfg.width - 1);
    cfg.cy = 0.5f * static_cast<float>(cfg.height - 1);
    cfg.invRmax = 1.0f / std::max(1e-6f, std::hypot(cfg.cx, cfg.cy));

    std::vector<float> cpuLuma, savedLuma, cpuGuard, cpuGain, cpuRowSums;
    std::vector<uint8_t> dilatedScratch;
    const bool multiBand = cfg.bandRows < cfg.height;
    std::vector<float> stagedGains;
    const bool useStaging = multiBand && tryAllocateComputeCaptureStaging(cfg.width, cfg.height, stagedGains);
    int savedFirst = 0, savedRows = 0;
    double totalMaskSum = 0.0;
    int bands = 0;
    const ProcessingCancellation outer = processingCancellation;
    std::unique_ptr<ProcessingCancellationScope> suppress;

    try {
        for (int bandStart = 0; bandStart < cfg.height; bandStart += cfg.bandRows, ++bands) {
            const int bandEnd = std::min(cfg.height, bandStart + cfg.bandRows);
            const int first = std::max(0, bandStart - cfg.halo);
            const int last = std::min(cfg.height, bandEnd + cfg.halo);
            if (!runComputeCaptureBand(device, request, cfg, rowHasClip, first, last, bandStart, bandEnd,
                                       bufs, cpuLuma, savedLuma, savedFirst, savedRows,
                                       dilatedScratch, cpuGuard, cpuGain, cpuRowSums, totalMaskSum)) {
                return false;
            }
            if (!suppress) {
                checkProcessingCancellation();
            }
            if (useStaging) {
                float* dst = stagedGains.data() + static_cast<size_t>(bandStart) * static_cast<size_t>(cfg.width);
                std::copy(cpuGain.begin(), cpuGain.end(), dst);
            } else {
                if (!suppress) {
                    suppress = std::make_unique<ProcessingCancellationScope>(ProcessingCancellation{});
                }
                if (result) result->partialMutation = true;
                applyGainBand(request.image, cfg.width, bandStart, bandEnd - bandStart, cpuGain.data());
            }
        }
    } catch (const std::bad_alloc&) {
        lastGpuFilterOutcome() = {GpuFailureKind::OutOfMemory, GpuBackendFault::VramBudget,
                                  "Out of host memory during compute capture sharpening"};
        if (result) result->errorCode = ErrorCode::OutOfMemory;
        return false;
    }

    if (useStaging) {
        suppress = std::make_unique<ProcessingCancellationScope>(ProcessingCancellation{});
        applyGainBand(request.image, cfg.width, 0, cfg.height, stagedGains.data());
    }
    suppress.reset();
    if (result) {
        result->applied = true;
        result->partialMutation = false;
        result->bands = bands;
        result->clippedPixels = clippedPixels;
        result->meanMask = totalMaskSum / (static_cast<double>(cfg.width) * static_cast<double>(cfg.height));
        result->errorCode = ErrorCode::Success;
    }
    outer.check();
    return true;
}

} // namespace sony2fuji
