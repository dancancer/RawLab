#include "backends/gpu/common/compute_denoise.h"
#include "base/gpu_memory_budget.h"
#include "base/processing_cancellation.h"
#include "base/simulated_vram.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <vector>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <TargetConditionals.h>

namespace sony2fuji::metal_detail {

struct CaptureSharpeningPipelines {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> loadLuma = nil;
    id<MTLComputePipelineState> blurH = nil;
    id<MTLComputePipelineState> blurV = nil;
    id<MTLComputePipelineState> maskGrad = nil;
    id<MTLComputePipelineState> maskApplyGuard = nil;
    id<MTLComputePipelineState> dualRatioSplit = nil;
    id<MTLComputePipelineState> mul = nil;
    id<MTLComputePipelineState> applyGain = nil;
    id<MTLComputePipelineState> sumMaskRows = nil;
    id<MTLBuffer> (*unwrapBuffer)(FilterBuffer&) = nullptr;
};

namespace {

constexpr float kCornerBoostThreshold = 1e-4f;
#if TARGET_OS_IPHONE
constexpr uint64_t kMobileMetalCaptureBudgetBytes = 96ull * 1024ull * 1024ull;
#else
constexpr uint64_t kDesktopMetalCaptureBudgetBytes = 128ull * 1024ull * 1024ull;
#endif
constexpr uint64_t kMinMetalCaptureBudgetBytes = 16ull * 1024ull * 1024ull;

struct CaptureSharpenParams {
    uint32_t width, rows, outOffset, outRows;
    uint32_t firstRow, radius, mode, startRow;
    float sigma, lumaW0, lumaW1, lumaW2;
    float noiseA, noiseB, detailNoiseResponse, maskLow;
    float maskHigh, rangeTolerance, cx, cy;
    float invRmax, pad1;
    float weights[16];
};
static_assert(sizeof(CaptureSharpenParams) == 152 && offsetof(CaptureSharpenParams, weights) == 88,
              "Metal CaptureSharpenParams layout");

struct PrecomputedGaussian {
    uint32_t radius = 1u;
    float sigma = 1.0f;
    float weights[16]{};
};

PrecomputedGaussian makeGaussian(float sigma) noexcept {
    PrecomputedGaussian g;
    g.sigma = sigma;
    const int rad = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 15);
    g.radius = static_cast<uint32_t>(rad);
    double raw[16]{};
    double sum = 1.0;
    raw[0] = 1.0;
    const double denom = 2.0 * static_cast<double>(sigma) * static_cast<double>(sigma);
    for (int d = 1; d <= rad; ++d) {
        raw[d] = std::exp(-static_cast<double>(d * d) / denom);
        sum += 2.0 * raw[d];
    }
    for (int d = 0; d <= rad; ++d) {
        g.weights[d] = static_cast<float>(raw[d] / sum);
    }
    return g;
}

void setGaussian(CaptureSharpenParams& p, const PrecomputedGaussian& g) noexcept {
    p.sigma = g.sigma;
    p.radius = g.radius;
    std::memcpy(p.weights, g.weights, sizeof(p.weights));
}

uint64_t resolveMetalCaptureBandBudget(id<MTLDevice> device) noexcept {
    if (!device) return kMinMetalCaptureBudgetBytes;
    const uint64_t maxBuf = static_cast<uint64_t>(device.maxBufferLength);
    const uint64_t simVram = simulatedVramBytes();
#if TARGET_OS_IPHONE
    IosMetalMemoryInput input;
    input.procAvailableBytes = iosProcessAvailableMemoryBytes();
    input.physicalMemoryBytes = static_cast<uint64_t>(NSProcessInfo.processInfo.physicalMemory);
    input.isSimulator = (TARGET_OS_SIMULATOR != 0);
    if ([device respondsToSelector:@selector(recommendedMaxWorkingSetSize)]) {
        input.recommendedMaxWorkingSetBytes = static_cast<uint64_t>(device.recommendedMaxWorkingSetSize);
    }
    input.maxBufferLength = maxBuf;
    input.simulatedVramBytes = simVram;
    input.defaultBandBytes = kMobileMetalCaptureBudgetBytes;
    const GpuMemoryBudget budget = iosMetalMemoryBudget(input);
    const uint64_t raw = budget.bandBudgetBytes > 0 ? budget.bandBudgetBytes : kMinMetalCaptureBudgetBytes;
    uint64_t target = std::clamp(raw, kMinMetalCaptureBudgetBytes, kMobileMetalCaptureBudgetBytes);
    if (simVram > 0u) target = std::min<uint64_t>(target, simVram);
    return std::min<uint64_t>(target, maxBuf);
#else
    uint64_t target = kDesktopMetalCaptureBudgetBytes;
    const uint64_t rec = capVramBytes(static_cast<uint64_t>(device.recommendedMaxWorkingSetSize), simVram);
    if (rec > 0) {
        target = std::min<uint64_t>(target, std::max<uint64_t>(kMinMetalCaptureBudgetBytes, rec / 12ull));
    }
    if (simVram > 0u) target = std::min<uint64_t>(target, simVram);
    return std::min<uint64_t>(target, maxBuf);
#endif
}

bool encodeCsKernel(id<MTLComputeCommandEncoder> encoder,
                    id<MTLComputePipelineState> pipeline,
                    const CaptureSharpenParams& params,
                    size_t threads,
                    std::initializer_list<id<MTLBuffer>> buffers) {
    if (!encoder || !pipeline || threads == 0) return false;
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&params length:sizeof(params) atIndex:0];
    NSUInteger idx = 1;
    for (id<MTLBuffer> buf : buffers) {
        if (!buf) return false;
        [encoder setBuffer:buf offset:0 atIndex:idx++];
    }
    const NSUInteger tg = std::min<NSUInteger>(256, pipeline.maxTotalThreadsPerThreadgroup);
    [encoder dispatchThreads:MTLSizeMake(threads, 1, 1) threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
    return true;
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

struct MetalBandBuffers {
    id<MTLBuffer> rgb = nil;
    id<MTLBuffer> luma = nil;
    id<MTLBuffer> mask = nil;
    id<MTLBuffer> estimate = nil;
    id<MTLBuffer> work = nil;
    id<MTLBuffer> scratch = nil;
    id<MTLBuffer> work2 = nil;
    id<MTLBuffer> guard = nil;
    id<MTLBuffer> rowSums = nil;
    id<MTLBuffer> status = nil;
};

bool encodeCaptureBandPasses(const CaptureSharpeningPipelines& pipes,
                             id<MTLComputeCommandEncoder> encoder,
                             const CaptureSharpeningGpuRequest& req,
                             CaptureSharpenParams p,
                             bool useDualKernel,
                             bool bandClipped,
                             const PrecomputedGaussian& g1,
                             const PrecomputedGaussian& gPsf,
                             const PrecomputedGaussian& gCorner,
                             MetalBandBuffers& b) {
    const size_t bandPixels = static_cast<size_t>(p.width) * static_cast<size_t>(p.rows);
    const size_t loadPixels = static_cast<size_t>(p.width) * static_cast<size_t>(p.rows - p.startRow);
    if (loadPixels > 0 && !encodeCsKernel(encoder, pipes.loadLuma, p, loadPixels, {b.rgb, b.luma})) return false;

    // Detail mask: G1(luma) -> Sobel/SNR smoothstep -> G1(mask).
    setGaussian(p, g1);
    p.mode = 0u;
    if (!encodeCsKernel(encoder, pipes.blurH, p, bandPixels, {b.luma, b.scratch}) ||
        !encodeCsKernel(encoder, pipes.blurV, p, bandPixels, {b.scratch, b.luma, b.work}) ||
        !encodeCsKernel(encoder, pipes.maskGrad, p, bandPixels, {b.work, b.luma, b.scratch}) ||
        !encodeCsKernel(encoder, pipes.blurH, p, bandPixels, {b.scratch, b.work}) ||
        !encodeCsKernel(encoder, pipes.blurV, p, bandPixels, {b.work, b.luma, b.mask})) {
        return false;
    }

    if (bandClipped) {
        setGaussian(p, g1);
        p.mode = 0u;
        if (!encodeCsKernel(encoder, pipes.blurH, p, bandPixels, {b.guard, b.scratch})) return false;
        p.mode = 5u;
        if (!encodeCsKernel(encoder, pipes.blurV, p, bandPixels, {b.scratch, b.guard, b.work}) ||
            !encodeCsKernel(encoder, pipes.maskApplyGuard, p, bandPixels, {b.mask, b.work, b.scratch})) {
            return false;
        }
        std::swap(b.mask, b.scratch);
    }

    if (!useDualKernel) {
        setGaussian(p, gPsf);
        for (int it = 0; it < req.iterations; ++it) {
            id<MTLBuffer> cur = (it == 0) ? b.luma : b.estimate;
            p.mode = 0u;
            if (!encodeCsKernel(encoder, pipes.blurH, p, bandPixels, {cur, b.scratch})) return false;
            p.mode = 1u;
            if (!encodeCsKernel(encoder, pipes.blurV, p, bandPixels, {b.scratch, b.luma, b.work})) return false;
            p.mode = 0u;
            if (!encodeCsKernel(encoder, pipes.blurH, p, bandPixels, {b.work, b.scratch})) return false;
            p.mode = 2u;
            if (!encodeCsKernel(encoder, pipes.blurV, p, bandPixels, {b.scratch, cur, b.work})) return false;
            std::swap(b.estimate, b.work);
        }
    } else {
        for (int it = 0; it < req.iterations; ++it) {
            id<MTLBuffer> cur = (it == 0) ? b.luma : b.estimate;
            setGaussian(p, gPsf);
            p.mode = 0u;
            if (!encodeCsKernel(encoder, pipes.blurH, p, bandPixels, {cur, b.scratch}) ||
                !encodeCsKernel(encoder, pipes.blurV, p, bandPixels, {b.scratch, b.luma, b.work})) {
                return false;
            }
            setGaussian(p, gCorner);
            if (!encodeCsKernel(encoder, pipes.blurH, p, bandPixels, {cur, b.scratch})) return false;
            p.mode = 3u;
            if (!encodeCsKernel(encoder, pipes.blurV, p, bandPixels, {b.scratch, b.work, b.work2}) ||
                !encodeCsKernel(encoder, pipes.dualRatioSplit, p, bandPixels, {b.luma, b.work2, b.work, b.scratch})) {
                return false;
            }
            std::swap(b.work2, b.scratch);

            setGaussian(p, gPsf);
            p.mode = 0u;
            if (!encodeCsKernel(encoder, pipes.blurH, p, bandPixels, {b.work, b.scratch}) ||
                !encodeCsKernel(encoder, pipes.blurV, p, bandPixels, {b.scratch, b.luma, b.work})) {
                return false;
            }
            setGaussian(p, gCorner);
            if (!encodeCsKernel(encoder, pipes.blurH, p, bandPixels, {b.work2, b.scratch})) return false;
            p.mode = 4u;
            if (!encodeCsKernel(encoder, pipes.blurV, p, bandPixels, {b.scratch, b.work, b.work2}) ||
                !encodeCsKernel(encoder, pipes.mul, p, bandPixels, {cur, b.work2, b.scratch})) {
                return false;
            }
            std::swap(b.estimate, b.scratch);
        }
    }

    const size_t outPixels = static_cast<size_t>(p.width) * static_cast<size_t>(p.outRows);
    if (!encodeCsKernel(encoder, pipes.applyGain, p, outPixels,
                        {b.luma, b.estimate, b.mask, b.rgb, b.status})) {
        return false;
    }
    if (req.collectStats && b.rowSums) {
        if (!encodeCsKernel(encoder, pipes.sumMaskRows, p, p.outRows, {b.mask, b.rowSums})) {
            return false;
        }
    }
    return true;
}

bool executeMetalCaptureBand(const CaptureSharpeningPipelines& pipes,
                             const CaptureSharpeningGpuRequest& request,
                             const CaptureSharpenParams& baseParams,
                             const std::vector<uint8_t>& rowHasClip,
                             bool useDualKernel,
                             bool hasClip,
                             const PrecomputedGaussian& g1,
                             const PrecomputedGaussian& gPsf,
                             const PrecomputedGaussian& gCorner,
                             int halo,
                             int bandStart,
                             int bandEnd,
                             int /*bandIndex*/,
                             MetalBandBuffers& bufs,
                             std::vector<float>& savedLuma,
                             int& savedFirst,
                             int& savedRows,
                             std::vector<uint8_t>& dilatedScratch,
                             std::vector<float>& cpuGuard,
                             double& totalMaskSum,
                             uint16_t (*stagedOutput)[4],
                             CaptureSharpeningGpuResult* result,
                             std::unique_ptr<ProcessingCancellationScope>& suppress) {
    const int width = request.width;
    const int height = request.height;
    const int outRows = bandEnd - bandStart;
    const int first = std::max(0, bandStart - halo);
    const int last = std::min(height, bandEnd + halo);
    const int rows = last - first;
    const int outOffset = bandStart - first;

    int copiedRows = 0;
    if (savedRows > 0 && first >= savedFirst && first < savedFirst + savedRows) {
        const int savedEnd = std::min({bandStart, last, savedFirst + savedRows});
        copiedRows = std::max(0, savedEnd - first);
        if (copiedRows > 0) {
            std::memcpy(bufs.luma.contents,
                        savedLuma.data() + static_cast<size_t>(first - savedFirst) * static_cast<size_t>(width),
                        static_cast<size_t>(copiedRows) * static_cast<size_t>(width) * sizeof(float));
        }
    }
    const int copyRgbRows = rows - copiedRows;
    if (copyRgbRows > 0) {
        auto* rgbDst = static_cast<uint16_t (*)[4]>(bufs.rgb.contents) +
            static_cast<size_t>(copiedRows) * static_cast<size_t>(width);
        const uint16_t (*rgbSrc)[4] =
            request.image + static_cast<size_t>(first + copiedRows) * static_cast<size_t>(width);
        std::memcpy(rgbDst, rgbSrc, static_cast<size_t>(copyRgbRows) * static_cast<size_t>(width) * 4u * sizeof(uint16_t));
    }

    const bool bandClipped = hasClip && bandHasClippedRows(rowHasClip, height, first, last, request.clipGuardRadius);
    if (bandClipped) {
        buildCaptureClipGuardBand(request.clipBits, request.clipRowBytes, width, height, rowHasClip,
                                  request.clipGuardRadius, first, last, dilatedScratch, cpuGuard);
        std::memcpy(bufs.guard.contents, cpuGuard.data(), cpuGuard.size() * sizeof(float));
    }

    *static_cast<uint32_t*>(bufs.status.contents) = 0u;
    CaptureSharpenParams p = baseParams;
    p.rows = static_cast<uint32_t>(rows);
    p.outOffset = static_cast<uint32_t>(outOffset);
    p.outRows = static_cast<uint32_t>(outRows);
    p.firstRow = static_cast<uint32_t>(first);
    p.startRow = static_cast<uint32_t>(copiedRows);

    id<MTLCommandBuffer> command = [pipes.queue commandBuffer];
    id<MTLComputeCommandEncoder> encoder = command ? [command computeCommandEncoder] : nil;
    if (!encoder) return false;
    const bool encoded = encodeCaptureBandPasses(
        pipes, encoder, request, p, useDualKernel, bandClipped, g1, gPsf, gCorner, bufs);
    [encoder endEncoding];
    if (!encoded) return false;

    [command commit];
    [command waitUntilCompleted];
    if (command.status != MTLCommandBufferStatusCompleted || *static_cast<const uint32_t*>(bufs.status.contents) != 0u) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::ProcessingError,
            GpuBackendFault::FilterError,
            command.status != MTLCommandBufferStatusCompleted
                ? "Metal capture sharpening command buffer failed"
                : "Metal capture sharpening produced non-finite output"
        };
        return false;
    }
    if (request.collectStats && bufs.rowSums) {
        const auto* sums = static_cast<const float*>(bufs.rowSums.contents);
        for (int r = 0; r < outRows; ++r) {
            if (!std::isfinite(sums[r])) {
                lastGpuFilterOutcome() = {
                    GpuFailureKind::ProcessingError,
                    GpuBackendFault::FilterError,
                    "Metal capture sharpening produced non-finite mask sum"
                };
                return false;
            }
            totalMaskSum += static_cast<double>(sums[r]);
        }
    }

    savedFirst = std::max(first, bandEnd - halo);
    savedRows = std::max(0, bandEnd - savedFirst);
    if (savedRows > 0) {
        savedLuma.resize(static_cast<size_t>(savedRows) * static_cast<size_t>(width));
        const auto* lumaSrc = static_cast<const float*>(bufs.luma.contents) +
            static_cast<size_t>(savedFirst - first) * static_cast<size_t>(width);
        std::memcpy(savedLuma.data(), lumaSrc, savedLuma.size() * sizeof(float));
    }

    if (!suppress) {
        checkProcessingCancellation();
    }
    const auto* rgbOutSrc = static_cast<const uint16_t (*)[4]>(bufs.rgb.contents) +
        static_cast<size_t>(outOffset) * static_cast<size_t>(width);
    if (stagedOutput) {
        uint16_t (*rgbOutDst)[4] = stagedOutput + static_cast<size_t>(bandStart) * static_cast<size_t>(width);
        std::memcpy(rgbOutDst, rgbOutSrc, static_cast<size_t>(outRows) * static_cast<size_t>(width) * 4u * sizeof(uint16_t));
    } else {
        if (!suppress) {
            suppress = std::make_unique<ProcessingCancellationScope>(ProcessingCancellation{});
        }
        if (result) result->partialMutation = true;
        uint16_t (*rgbOutDst)[4] = request.image + static_cast<size_t>(bandStart) * static_cast<size_t>(width);
        std::memcpy(rgbOutDst, rgbOutSrc, static_cast<size_t>(outRows) * static_cast<size_t>(width) * 4u * sizeof(uint16_t));
    }
    return true;
}

CaptureSharpenParams buildMetalCaptureBaseParams(const CaptureSharpeningGpuRequest& request) noexcept {
    CaptureSharpenParams p{};
    p.width = static_cast<uint32_t>(request.width);
    p.lumaW0 = request.lumaWeights[0];
    p.lumaW1 = request.lumaWeights[1];
    p.lumaW2 = request.lumaWeights[2];
    p.noiseA = request.noiseA;
    p.noiseB = request.noiseB;
    p.detailNoiseResponse = request.detailNoiseResponse;
    p.maskLow = request.maskLow;
    p.maskHigh = request.maskHigh;
    p.rangeTolerance = request.rangeTolerance;
    p.cx = 0.5f * static_cast<float>(request.width - 1);
    p.cy = 0.5f * static_cast<float>(request.height - 1);
    p.invRmax = 1.0f / std::max(1e-6f, std::hypot(p.cx, p.cy));
    return p;
}

bool tryAllocateMetalCaptureStaging(int width, int height,
                                    std::vector<std::array<uint16_t, 4>>& stagedRgb) noexcept {
    const uint64_t pixelCount = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    const uint64_t stagedBytes = pixelCount * 8u;
#if TARGET_OS_IPHONE
    uint64_t maxStagedBytes = 64ull * 1024ull * 1024ull;
    const uint64_t avail = iosProcessAvailableMemoryBytes();
    if (avail > 0u) maxStagedBytes = std::min(maxStagedBytes, avail / 4u);
#else
    uint64_t maxStagedBytes = 256ull * 1024ull * 1024ull;
#endif
    const uint64_t simVram = simulatedVramBytes();
    if (simVram > 0u) maxStagedBytes = std::min(maxStagedBytes, simVram / 2u);
    if (stagedBytes > maxStagedBytes) {
        return false;
    }
    try {
        stagedRgb.resize(static_cast<size_t>(pixelCount));
        return true;
    } catch (const std::bad_alloc&) {
        stagedRgb.clear();
        stagedRgb.shrink_to_fit();
        return false;
    }
}

} // namespace

bool runMetalCaptureSharpeningBands(
    const CaptureSharpeningPipelines& pipes,
    FilterDevice& allocator,
    const CaptureSharpeningGpuRequest& request,
    CaptureSharpeningGpuResult* result) {
    if (result) {
        *result = {};
        result->errorCode = ErrorCode::Success;
    }
    if (!validateCaptureSharpeningGpuRequest(request)) {
        if (result) result->errorCode = ErrorCode::InvalidFormat;
        return false;
    }
    if (!pipes.device || !pipes.queue || !pipes.unwrapBuffer) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::NoAdapter,
            "Metal capture sharpening device is unavailable"
        };
        if (result) result->errorCode = ErrorCode::Unsupported;
        return false;
    }
    if (request.iterations == 0) {
        if (result) {
            result->applied = false;
            result->errorCode = ErrorCode::Success;
        }
        return true;
    }

    const int width = request.width;
    const int height = request.height;
    const bool useDualKernel = request.cornerBoost > kCornerBoostThreshold;
    const PrecomputedGaussian g1 = makeGaussian(1.0f);
    const PrecomputedGaussian gPsf = makeGaussian(request.sigma);
    const PrecomputedGaussian gCorner = useDualKernel ? makeGaussian(request.sigma + request.cornerBoost) : gPsf;
    const int halo = captureSharpeningHaloRows(request.sigma, request.cornerBoost,
                                               request.iterations, request.clipGuardRadius);

    std::vector<uint8_t> rowHasClip;
    const size_t clippedPixels = countCaptureClipRows(
        request.clipBits, request.clipRowBytes, width, height, rowHasClip);
    const bool hasClip = clippedPixels > 0u;

    // 8 bytes/px for ushort4 RGB + 4 bytes/px per float plane.
    const uint64_t bytesPerBandPixel = 8u + (5u + (useDualKernel ? 1u : 0u) + (hasClip ? 1u : 0u)) * 4u;
    const uint64_t budgetBytes = resolveMetalCaptureBandBudget(pipes.device);
    const uint64_t maxSingleBufBytes = static_cast<uint64_t>(pipes.device.maxBufferLength);
    const uint64_t maxTotalRowsByBudget = budgetBytes / (static_cast<uint64_t>(width) * bytesPerBandPixel);
    const uint64_t maxTotalRowsByBuf = maxSingleBufBytes / (static_cast<uint64_t>(width) * 8u);
    const uint64_t maxTotalRowsByIdx = (UINT32_MAX / 4u) / static_cast<uint64_t>(width);
    const uint64_t maxTotalRowsAllowed = std::min({maxTotalRowsByBudget, maxTotalRowsByBuf, maxTotalRowsByIdx});
    if (maxTotalRowsAllowed <= static_cast<uint64_t>(2 * halo) + 15u &&
        maxTotalRowsAllowed < static_cast<uint64_t>(height)) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::OutOfMemory,
            GpuBackendFault::VramBudget,
            "Metal capture sharpening band exceeds GPU memory budget"
        };
        if (result) result->errorCode = ErrorCode::OutOfMemory;
        return false;
    }

    int maxFittingBandRows = static_cast<int>(std::min<uint64_t>(
        static_cast<uint64_t>(height),
        maxTotalRowsAllowed >= static_cast<uint64_t>(height)
            ? static_cast<uint64_t>(height)
            : (maxTotalRowsAllowed - static_cast<uint64_t>(2 * halo))));
    maxFittingBandRows = std::max(1, maxFittingBandRows);
    const int bandRows = request.bandRows > 0
        ? std::clamp(request.bandRows, 1, maxFittingBandRows)
        : std::min(height, std::clamp(maxFittingBandRows, 16, 256));
    const int maxTotalRows = std::min(height, bandRows + 2 * halo);
    const size_t maxBandPixels = static_cast<size_t>(maxTotalRows) * static_cast<size_t>(width);

    auto rgbPtr = allocator.allocate(maxBandPixels * 2u);
    auto lumaPtr = allocator.allocate(maxBandPixels);
    auto maskPtr = allocator.allocate(maxBandPixels);
    auto estimatePtr = allocator.allocate(maxBandPixels);
    auto workPtr = allocator.allocate(maxBandPixels);
    auto scratchPtr = allocator.allocate(maxBandPixels);
    FilterBufferPtr work2Ptr = useDualKernel ? allocator.allocate(maxBandPixels) : nullptr;
    FilterBufferPtr guardPtr = hasClip ? allocator.allocate(maxBandPixels) : nullptr;
    FilterBufferPtr rowSumsPtr = request.collectStats ? allocator.allocate(static_cast<size_t>(bandRows)) : nullptr;
    auto statusPtr = allocator.allocate(1u);

    MetalBandBuffers bufs;
    bufs.rgb = pipes.unwrapBuffer(*rgbPtr);
    bufs.luma = pipes.unwrapBuffer(*lumaPtr);
    bufs.mask = pipes.unwrapBuffer(*maskPtr);
    bufs.estimate = pipes.unwrapBuffer(*estimatePtr);
    bufs.work = pipes.unwrapBuffer(*workPtr);
    bufs.scratch = pipes.unwrapBuffer(*scratchPtr);
    bufs.work2 = work2Ptr ? pipes.unwrapBuffer(*work2Ptr) : nil;
    bufs.guard = guardPtr ? pipes.unwrapBuffer(*guardPtr) : nil;
    bufs.rowSums = rowSumsPtr ? pipes.unwrapBuffer(*rowSumsPtr) : nil;
    bufs.status = pipes.unwrapBuffer(*statusPtr);

    const CaptureSharpenParams baseParams = buildMetalCaptureBaseParams(request);
    std::vector<float> savedLuma, cpuGuard;
    std::vector<uint8_t> dilatedScratch;
    const bool multiBand = bandRows < height;
    std::vector<std::array<uint16_t, 4>> stagedRgb;
    uint16_t (*stagedOutPtr)[4] = nullptr;
    if (multiBand && tryAllocateMetalCaptureStaging(width, height, stagedRgb)) {
        stagedOutPtr = reinterpret_cast<uint16_t (*)[4]>(stagedRgb.data());
    }
    int savedFirst = 0, savedRows = 0;
    double totalMaskSum = 0.0;
    int bands = 0;
    const ProcessingCancellation outer = processingCancellation;
    std::unique_ptr<ProcessingCancellationScope> suppress;

    try {
        for (int bandStart = 0; bandStart < height; bandStart += bandRows, ++bands) {
            const int bandEnd = std::min(height, bandStart + bandRows);
            if (!executeMetalCaptureBand(
                    pipes, request, baseParams, rowHasClip, useDualKernel, hasClip,
                    g1, gPsf, gCorner, halo, bandStart, bandEnd, bands,
                    bufs, savedLuma, savedFirst, savedRows, dilatedScratch, cpuGuard, totalMaskSum,
                    stagedOutPtr, result, suppress)) {
                return false;
            }
        }
    } catch (const std::bad_alloc&) {
        lastGpuFilterOutcome() = {GpuFailureKind::OutOfMemory, GpuBackendFault::VramBudget,
                                  "Out of host memory during Metal capture sharpening"};
        if (result) result->errorCode = ErrorCode::OutOfMemory;
        return false;
    }

    if (stagedOutPtr) {
        suppress = std::make_unique<ProcessingCancellationScope>(ProcessingCancellation{});
        std::memcpy(request.image, stagedOutPtr, stagedRgb.size() * 4u * sizeof(uint16_t));
    }
    suppress.reset();
    if (result) {
        result->applied = true;
        result->partialMutation = false;
        result->bands = bands;
        result->clippedPixels = clippedPixels;
        result->meanMask = totalMaskSum / (static_cast<double>(width) * static_cast<double>(height));
        result->errorCode = ErrorCode::Success;
    }
    outer.check();
    return true;
}

} // namespace sony2fuji::metal_detail
