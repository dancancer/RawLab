#if defined(__APPLE__)

#include "gpu/hdr_gpu.h"
#include "gpu/hdr_gpu_bands.h"
#include "base/gpu_memory_budget.h"
#include "base/simulated_vram.h"
#include "gpu/metal_hdr_shader.h"
#include "gpu/metal_library_loader.h"
#include "gpu/metal_texture_limits.h"
#include "gpu/device_retry.h"
#include "domain/hdr/hdr_look.h"
#include "domain/geometry/photo_geometry.h"
#include "base/processing_cancellation.h"

#include <TargetConditionals.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#if __has_include(<IOSurface/IOSurface.h>)
#import <IOSurface/IOSurface.h>
#elif __has_include(<IOSurface/IOSurfaceRef.h>)
#import <IOSurface/IOSurfaceRef.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace sony2fuji::hdr::detail {
namespace {

struct MetalHdrContext {
    std::mutex mutex;
    DeviceRetry retry;
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> editPipe = nil;
    id<MTLComputePipelineState> geomPipe = nil;
    id<MTLComputePipelineState> resampleHPipe = nil;
    id<MTLComputePipelineState> resampleVPipe = nil;
    id<MTLComputePipelineState> detailStopsPipe = nil;
    id<MTLComputePipelineState> detailVeilPipe = nil;
    id<MTLComputePipelineState> detailApplyPipe = nil;
    id<MTLComputePipelineState> effectsPipe = nil;
    id<MTLComputePipelineState> outSharpenPipe = nil;
    id<MTLComputePipelineState> analyzePipe = nil;
    id<MTLComputePipelineState> displayPipe = nil;
    id<MTLComputePipelineState> displayTexturePipe = nil;
    bool initialized = false;
    std::string initError;
    size_t residentBudget = size_t(128u) << 20;
    std::atomic<uint64_t> bandedDispatches{0};

    bool ensureReady(std::string* outError = nullptr) {
        std::lock_guard<std::mutex> lock(mutex);
        if (initialized) return true;
        const auto now = DeviceRetry::Clock::now();
        if (!retry.ready(now)) {
            if (outError) *outError = initError.empty() ? "Metal HDR retry cooldown active" : initError;
            return false;
        }
        @autoreleasepool {
            if (!device) device = MTLCreateSystemDefaultDevice();
            if (!device) {
                initError = "MTLCreateSystemDefaultDevice returned nil";
                retry.failed(now);
                if (outError) *outError = initError;
                return false;
            }
            if (!queue) queue = [device newCommandQueue];
            if (!queue) {
                initError = "Failed to create Metal command queue";
                retry.failed(now);
                if (outError) *outError = initError;
                return false;
            }
            NSError* error = nil;
            NSString* src = [NSString stringWithUTF8String:metalHdrShaderSource().c_str()];
            MTLCompileOptions* opts = sony2fuji::createSafeMetalCompileOptions(true);
            auto loaded = sony2fuji::loadMetalLibraryForName(device, "hdr_pipeline", src, opts, &error);
            if (!loaded.library) {
                initError = error ? error.localizedDescription.UTF8String : "Failed to load Metal HDR shader library";
                retry.failed(now);
                if (outError) *outError = initError;
                return false;
            }
            auto makePipe = [&](NSString* fnName, id<MTLComputePipelineState> __strong& outPipe) -> bool {
                NSError* pErr = nil;
                outPipe = sony2fuji::makeMetalComputePipeline(device, loaded, fnName, &pErr);
                if (!outPipe) {
                    initError = pErr ? pErr.localizedDescription.UTF8String
                                     : std::string("Missing Metal kernel: ") + fnName.UTF8String;
                    return false;
                }
                return true;
            };
            const bool ok =
                makePipe(@"hdr_edit_kernel", editPipe) &&
                makePipe(@"hdr_geometry_kernel", geomPipe) &&
                makePipe(@"hdr_resample_h_kernel", resampleHPipe) &&
                makePipe(@"hdr_resample_v_kernel", resampleVPipe) &&
                makePipe(@"hdr_detail_stops_kernel", detailStopsPipe) &&
                makePipe(@"hdr_detail_veil_sample_kernel", detailVeilPipe) &&
                makePipe(@"hdr_detail_apply_kernel", detailApplyPipe) &&
                makePipe(@"hdr_effects_kernel", effectsPipe) &&
                makePipe(@"hdr_output_sharpen_kernel", outSharpenPipe) &&
                makePipe(@"hdr_analyze_luminance_kernel", analyzePipe) &&
                makePipe(@"hdr_map_display_kernel", displayPipe) &&
                makePipe(@"hdr_map_display_texture_kernel", displayTexturePipe);
            if (!ok) {
                retry.failed(now);
                if (outError) *outError = initError;
                return false;
            }
            sony2fuji::commitMetalBinaryArchive(loaded);
            const size_t maxBuf = static_cast<size_t>([device maxBufferLength]);
            size_t rec = 0u;
            if ([device respondsToSelector:@selector(recommendedMaxWorkingSetSize)]) {
                rec = static_cast<size_t>([device recommendedMaxWorkingSetSize]);
            }
#if TARGET_OS_IPHONE
            const size_t defaultBudget = rec > 0u
                ? std::clamp<size_t>(rec / 16u, size_t(16u) << 20, size_t(48u) << 20)
                : (size_t(32u) << 20);
#else
            const size_t defaultBudget = rec > 0u
                ? std::clamp<size_t>(rec / 16u, size_t(16u) << 20, size_t(256u) << 20)
                : (size_t(128u) << 20);
#endif
            residentBudget = maxBuf > 0u ? std::min<size_t>(maxBuf, defaultBudget) : defaultBudget;
            retry.succeeded();
            initialized = true;
            return true;
        }
    }
};

MetalHdrContext& sharedMetalContext() {
    // Process-lifetime GPU singleton: skip __cxa_atexit teardown racing background queues.
    static auto* const ctx = new MetalHdrContext();
    return *ctx;
}

id<MTLBuffer> allocShared(id<MTLDevice> dev, size_t bytes, const void* initial = nullptr) {
    const NSUInteger len = static_cast<NSUInteger>(std::max<size_t>(bytes, 16u));
    if (len > [dev maxBufferLength]) {
        return nil;
    }
    if (initial && bytes > 0u) {
        if (bytes >= 16u) {
            return [dev newBufferWithBytes:initial length:len options:MTLResourceStorageModeShared];
        }
        id<MTLBuffer> buf = [dev newBufferWithLength:len options:MTLResourceStorageModeShared];
        if (buf) std::memcpy(buf.contents, initial, bytes);
        return buf;
    }
    id<MTLBuffer> buf = [dev newBufferWithLength:len options:MTLResourceStorageModeShared];
    if (buf && bytes == 0u) {
        std::memset(buf.contents, 0, len);
    }
    return buf;
}

void dispatch1D(id<MTLComputeCommandEncoder> enc, id<MTLComputePipelineState> pipe, uint64_t count,
                NSUInteger threadsPerGroup = 256u) {
    if (count == 0u) return;
    const NSUInteger maxTpg = std::max<NSUInteger>(1u, pipe.maxTotalThreadsPerThreadgroup);
    const NSUInteger tpg = std::min(threadsPerGroup, maxTpg);
    const NSUInteger groups = static_cast<NSUInteger>((count + tpg - 1u) / tpg);
    [enc setComputePipelineState:pipe];
    [enc dispatchThreadgroups:MTLSizeMake(groups, 1, 1)
        threadsPerThreadgroup:MTLSizeMake(tpg, 1, 1)];
}

struct MetalBandParams {
    uint32_t dstRowOffset = 0u;
    uint32_t srcPixelOffset = 0u;
    uint32_t bandRows = 0u;
    uint32_t pad = 0u;
};

HdrBandBudget effectiveMetalHdrBudget(const MetalHdrContext& ctx, bool* outExhausted = nullptr) noexcept {
    if (outExhausted) *outExhausted = false;
    const size_t maxBuf = ctx.device ? static_cast<size_t>([ctx.device maxBufferLength]) : ctx.residentBudget;
#if TARGET_OS_IPHONE
    sony2fuji::IosMetalMemoryInput input;
    input.procAvailableBytes = sony2fuji::iosProcessAvailableMemoryBytes();
    input.physicalMemoryBytes = static_cast<uint64_t>(NSProcessInfo.processInfo.physicalMemory);
    input.isSimulator = (TARGET_OS_SIMULATOR != 0);
    if (ctx.device && [ctx.device respondsToSelector:@selector(recommendedMaxWorkingSetSize)]) {
        input.recommendedMaxWorkingSetBytes = static_cast<uint64_t>([ctx.device recommendedMaxWorkingSetSize]);
    }
    input.maxBufferLength = static_cast<uint64_t>(maxBuf);
    input.simulatedVramBytes = sony2fuji::simulatedVramBytes();
    input.defaultBandBytes = kHdrBandBytes;
    const sony2fuji::GpuMemoryBudget iosBudget = sony2fuji::iosMetalMemoryBudget(input);
    const char* envOverride = std::getenv("SONY2FUJI_METAL_HDR_BUDGET_BYTES");
    const bool hasEnvOverride = envOverride && *envOverride;
    if (!hasEnvOverride &&
        (iosBudget.residentBudgetBytes == 0u || iosBudget.bandBudgetBytes == 0u ||
         iosBudget.legacyResidentBufferBytes == 0u)) {
        if (outExhausted) *outExhausted = true;
        return HdrBandBudget{0u, 0u, 0u};
    }
    const size_t liveMaxBuf = hasEnvOverride
        ? maxBuf
        : static_cast<size_t>(std::min<uint64_t>(iosBudget.maxBufferBytes, SIZE_MAX));
    const size_t liveResident = std::min<size_t>(
        ctx.residentBudget,
        static_cast<size_t>(std::min<uint64_t>(iosBudget.legacyResidentBufferBytes, SIZE_MAX)));
    const size_t resident = parseHdrBudgetEnv("SONY2FUJI_METAL_HDR_BUDGET_BYTES", liveResident, liveMaxBuf);
    HdrBandBudget bandBudget = makeHdrBandBudget(resident, liveMaxBuf);
    if (!hasEnvOverride && iosBudget.bandBudgetBytes > 0u) {
        bandBudget.bandBytes = std::min<size_t>(
            bandBudget.bandBytes,
            static_cast<size_t>(std::min<uint64_t>(iosBudget.bandBudgetBytes, SIZE_MAX)));
    }
    return bandBudget;
#else
    const size_t resident = parseHdrBudgetEnv("SONY2FUJI_METAL_HDR_BUDGET_BYTES", ctx.residentBudget, maxBuf);
    return makeHdrBandBudget(resident, maxBuf);
#endif
}

bool ensureMetalShared(id<MTLDevice> dev, id<MTLBuffer> __strong& buf, size_t bytes) {
    const NSUInteger need = static_cast<NSUInteger>(std::max<size_t>(bytes, 16u));
    if (buf && buf.length >= need) return true;
    buf = allocShared(dev, need);
    return buf != nil;
}

bool waitCommandBuffer(id<MTLCommandBuffer> cmd, std::string& outErr) {
    [cmd commit];
    [cmd waitUntilCompleted];
    if (cmd.status == MTLCommandBufferStatusError) {
        outErr = cmd.error ? cmd.error.localizedDescription.UTF8String : "Metal command buffer failed";
        return false;
    }
    return true;
}

bool runMetalDetailBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit,
    const HdrBandBudget& budget,
    std::string& outErr,
    bool& outUnsupported) {
    if (width <= 0 || height <= 0) return true;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const HdrDetailGpuParams dp = prepareHdrDetailParams(input, width, height, detail, precomputedVeil, peakLimit);
    const HdrBandPlan plan = planHdrHaloBands(w, h, hdrDetailHaloRows(detail, width, height), budget);

    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandStops = nil;
    id<MTLBuffer> bandDst = nil;

    return runHdrBandedSpatial(
        plan, input, w, output, w,
        [&](const char* msg) {
            outUnsupported = true;
            outErr = std::string("Metal ") + msg;
        },
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            @autoreleasepool {
                if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                    !ensureMetalShared(ctx.device, bandStops, srcPixels * sizeof(float)) ||
                    !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                    outUnsupported = true;
                    outErr = "Metal HDR detail band buffer exceeds device limit";
                    return false;
                }
                std::memcpy(bandSrc.contents, srcPtr, srcPixels * sizeof(RGB));
                const MetalBandParams stopsBand{0u, 0u, slice.srcRows, 0u};
                const MetalBandParams applyBand{slice.dstY0, slice.srcPixelOffset, slice.dstRows, 0u};
                id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                [enc setBuffer:bandSrc offset:0 atIndex:0];
                [enc setBuffer:bandStops offset:0 atIndex:1];
                [enc setBytes:&dp length:sizeof(dp) atIndex:2];
                [enc setBytes:&stopsBand length:sizeof(stopsBand) atIndex:3];
                dispatch1D(enc, ctx.detailStopsPipe, srcPixels, 256u);
                ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);

                [enc setBuffer:bandSrc offset:0 atIndex:0];
                [enc setBuffer:bandDst offset:0 atIndex:1];
                [enc setBuffer:bandStops offset:0 atIndex:2];
                [enc setBytes:&dp length:sizeof(dp) atIndex:3];
                [enc setBytes:&applyBand length:sizeof(applyBand) atIndex:4];
                dispatch1D(enc, ctx.detailApplyPipe, dstPixels, 256u);
                ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
                [enc endEncoding];
                if (!waitCommandBuffer(cmd, outErr)) return false;
                std::memcpy(dstPtr, bandDst.contents, dstPixels * sizeof(RGB));
            }
            return true;
        });
}

bool runMetalOutputSharpenBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HdrDetailGpuParams& dp,
    const HdrBandBudget& budget,
    std::string& outErr,
    bool& outUnsupported) {
    if (width <= 0 || height <= 0) return true;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const HdrBandPlan plan = planHdrHaloBands(w, h, 1u, budget);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;
    id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
    if (!dummyStops) {
        outUnsupported = true;
        outErr = "Metal HDR output sharpen dummy buffer allocation failed";
        return false;
    }
    return runHdrBandedSpatial(
        plan, input, w, output, w,
        [&](const char* msg) {
            outUnsupported = true;
            outErr = std::string("Metal ") + msg;
        },
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            @autoreleasepool {
                if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                    !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                    outUnsupported = true;
                    outErr = "Metal HDR output sharpen band buffer exceeds device limit";
                    return false;
                }
                std::memcpy(bandSrc.contents, srcPtr, srcPixels * sizeof(RGB));
                const MetalBandParams band{slice.dstY0, slice.srcPixelOffset, slice.dstRows, 0u};
                id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                [enc setBuffer:bandSrc offset:0 atIndex:0];
                [enc setBuffer:bandDst offset:0 atIndex:1];
                [enc setBytes:&dp length:sizeof(dp) atIndex:2];
                [enc setBuffer:dummyStops offset:0 atIndex:3];
                [enc setBytes:&band length:sizeof(band) atIndex:4];
                dispatch1D(enc, ctx.outSharpenPipe, dstPixels, 256u);
                ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
                [enc endEncoding];
                if (!waitCommandBuffer(cmd, outErr)) return false;
                std::memcpy(dstPtr, bandDst.contents, dstPixels * sizeof(RGB));
            }
            return true;
        });
}

bool runMetalDetailPasses(
    MetalHdrContext& ctx,
    id<MTLBuffer> __strong& bufA,
    id<MTLBuffer> __strong& bufB,
    id<MTLBuffer> __strong& stopsBuf,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit,
    std::string& outErr) {
    const uint64_t count = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (count == 0u) return false;

    const size_t f1Bytes = static_cast<size_t>(count) * sizeof(float);
    if (!stopsBuf || stopsBuf.length < f1Bytes) {
        stopsBuf = allocShared(ctx.device, f1Bytes);
        if (!stopsBuf) { outErr = "Metal detail stops buffer exceeds device limit"; return false; }
    }

    float veil = precomputedVeil ? *precomputedVeil : 0.0f;
    HdrDetailGpuParams dp = buildHdrDetailGpuParams(width, height, detail, veil, peakLimit);

    if (!precomputedVeil && detail.dehaze != 0.0f) {
        const uint32_t step = std::max<uint32_t>(1u, (std::max(uint32_t(width), uint32_t(height)) + 127u) / 128u);
        const uint32_t sw = std::max<uint32_t>(1u, (uint32_t(width) + step - 1u) / step);
        const uint32_t sh = std::max<uint32_t>(1u, (uint32_t(height) + step - 1u) / step);
        const size_t gridCount = static_cast<size_t>(sw) * sh;
        id<MTLBuffer> veilBuf = allocShared(ctx.device, gridCount * sizeof(float));
        if (!veilBuf) { outErr = "Metal veil buffer allocation failed"; return false; }
        id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setBuffer:bufA offset:0 atIndex:0];
        [enc setBuffer:veilBuf offset:0 atIndex:1];
        [enc setBytes:&dp length:sizeof(dp) atIndex:2];
        [enc setBuffer:dummyStops offset:0 atIndex:3];
        dispatch1D(enc, ctx.detailVeilPipe, gridCount, 128u);
        [enc endEncoding];
        if (!waitCommandBuffer(cmd, outErr)) return false;
        veil = static_cast<float>(computeVeilFromFloats(static_cast<const float*>(veilBuf.contents), gridCount));
        dp.extra[0] = veil;
    }

    id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
    id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
    const MetalBandParams fullBand{};

    [enc setBuffer:bufA offset:0 atIndex:0];
    [enc setBuffer:stopsBuf offset:0 atIndex:1];
    [enc setBytes:&dp length:sizeof(dp) atIndex:2];
    [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:3];
    dispatch1D(enc, ctx.detailStopsPipe, count, 256u);

    [enc setBuffer:bufA offset:0 atIndex:0];
    [enc setBuffer:bufB offset:0 atIndex:1];
    [enc setBuffer:stopsBuf offset:0 atIndex:2];
    [enc setBytes:&dp length:sizeof(dp) atIndex:3];
    [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:4];
    dispatch1D(enc, ctx.detailApplyPipe, count, 256u);
    [enc endEncoding];

    if (!waitCommandBuffer(cmd, outErr)) return false;
    std::swap(bufA, bufB);
    return true;
}

bool runMetalEditBanded(
    MetalHdrContext& ctx,
    const ImageData& srcPlane,
    const HdrGpuRenderPlan& plan,
    id<MTLBuffer> lutBuf,
    RGB* dstPixels,
    float* outPeak,
    const HdrBandBudget& budget,
    std::string& outErr,
    int& outFailureKind,
    bool& outUnsupported) {
    if (plan.editWidth <= 0 || plan.editHeight <= 0) return true;
    const NSUInteger tpg = clampMetalPow2Threads(ctx.editPipe, 256u);
    if (tpg == 0u) {
        outUnsupported = true;
        outErr = "Metal HDR edit pipeline reported zero threadgroup capacity";
        return false;
    }
    id<MTLBuffer> errBuf = allocShared(ctx.device, 16u);
    if (!errBuf) {
        outUnsupported = true;
        outErr = "Metal HDR error buffer allocation failed";
        return false;
    }
    std::memset(errBuf.contents, 0, 16u);
    if (!lutBuf) lutBuf = allocShared(ctx.device, 16u);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;
    id<MTLBuffer> peakBuf = nil;

    return runHdrBandedEdit(
        srcPlane, plan, budget, dstPixels, outPeak,
        [&](const char* msg) {
            outUnsupported = true;
            outErr = std::string("Metal ") + msg;
        },
        [&](const HdrBandSlice& slice, const HdrEditGpuParams& ep, const RGB* srcPtr,
            RGB* dstPtr, size_t bandPixels, float* bandPeakOut) {
            const NSUInteger bandGroups = std::max<NSUInteger>(
                1u, static_cast<NSUInteger>((bandPixels + tpg - 1u) / tpg));
            @autoreleasepool {
                if (!ensureMetalShared(ctx.device, bandSrc, bandPixels * sizeof(RGB)) ||
                    !ensureMetalShared(ctx.device, bandDst, bandPixels * sizeof(RGB)) ||
                    !ensureMetalShared(ctx.device, peakBuf, static_cast<size_t>(bandGroups) * sizeof(float))) {
                    outUnsupported = true;
                    outErr = "Metal HDR edit band buffer exceeds device limit";
                    return false;
                }
                std::memcpy(bandSrc.contents, srcPtr, bandPixels * sizeof(RGB));
                const MetalBandParams band{slice.dstY0, 0u, slice.dstRows, 0u};
                id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                [enc setBuffer:bandSrc offset:0 atIndex:0];
                [enc setBuffer:bandDst offset:0 atIndex:1];
                [enc setBuffer:lutBuf offset:0 atIndex:2];
                [enc setBytes:&ep length:sizeof(ep) atIndex:3];
                [enc setBytes:&plan.curveParams length:sizeof(plan.curveParams) atIndex:4];
                [enc setBuffer:errBuf offset:0 atIndex:5];
                [enc setBuffer:peakBuf offset:0 atIndex:6];
                [enc setBytes:&band length:sizeof(band) atIndex:7];
                [enc setComputePipelineState:ctx.editPipe];
                [enc dispatchThreadgroups:MTLSizeMake(bandGroups, 1, 1) threadsPerThreadgroup:MTLSizeMake(tpg, 1, 1)];
                ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
                [enc endEncoding];
                if (!waitCommandBuffer(cmd, outErr)) return false;

                const auto* flags = static_cast<const uint32_t*>(errBuf.contents);
                if (flags[0] != 0u) {
                    outFailureKind = 1;
                    outErr = "Nonfinite HDR input";
                    return false;
                }
                if (flags[1] != 0u) {
                    outFailureKind = 2;
                    outErr = "HDR processing produced nonfinite output";
                    return false;
                }
                std::memcpy(dstPtr, bandDst.contents, bandPixels * sizeof(RGB));
                if (bandPeakOut) {
                    float localPeak = 1.0f;
                    const auto* peaks = static_cast<const float*>(peakBuf.contents);
                    for (NSUInteger i = 0; i < bandGroups; ++i) {
                        if (std::isfinite(peaks[i])) localPeak = std::max(localPeak, peaks[i]);
                    }
                    *bandPeakOut = localPeak;
                }
            }
            return true;
        });
}

bool runMetalGeomBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrGeomGpuParams& gp,
    const HdrBandBudget& budget,
    std::string& outErr,
    bool& outUnsupported) {
    const uint32_t srcW = gp.dims[0], srcH = gp.dims[1], dstW = gp.dims[2], dstH = gp.dims[3];
    if (srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u) return true;
    const HdrBandPlan plan = planHdrGeomBands(gp, budget);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;
    id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
    if (!dummyStops) { outUnsupported = true; outErr = "Metal HDR geom dummy allocation failed"; return false; }

    return runHdrBandedSpatial(
        plan, input, srcW, output, dstW,
        [&](const char* msg) {
            outUnsupported = true;
            outErr = std::string("Metal ") + msg;
        },
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            @autoreleasepool {
                if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                    !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                    outUnsupported = true;
                    outErr = "Metal HDR geometry band buffer exceeds device limit";
                    return false;
                }
                std::memcpy(bandSrc.contents, srcPtr, srcPixels * sizeof(RGB));
                const MetalBandParams band{slice.dstY0, slice.srcPixelOffset, slice.dstRows, 0u};
                id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                [enc setBuffer:bandSrc offset:0 atIndex:0];
                [enc setBuffer:bandDst offset:0 atIndex:1];
                [enc setBytes:&gp length:sizeof(gp) atIndex:2];
                [enc setBuffer:dummyStops offset:0 atIndex:3];
                [enc setBytes:&band length:sizeof(band) atIndex:4];
                dispatch1D(enc, ctx.geomPipe, dstPixels, 256u);
                ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
                [enc endEncoding];
                if (!waitCommandBuffer(cmd, outErr)) return false;
                std::memcpy(dstPtr, bandDst.contents, dstPixels * sizeof(RGB));
            }
            return true;
        });
}

bool runMetalResampleHBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    const HdrBandBudget& budget,
    std::string& outErr,
    bool& outUnsupported) {
    const uint32_t srcW = rp.dims[0], srcH = rp.dims[1], dstW = rp.dims[2];
    if (srcW == 0u || srcH == 0u || dstW == 0u) return true;
    const HdrBandPlan plan = planHdrLinearBands(srcW, dstW, srcH, budget);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;
    id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
    if (!dummyStops) { outUnsupported = true; outErr = "Metal HDR resampleH dummy allocation failed"; return false; }

    return runHdrBandedSpatial(
        plan, input, srcW, output, dstW,
        [&](const char* msg) {
            outUnsupported = true;
            outErr = std::string("Metal ") + msg;
        },
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            @autoreleasepool {
                if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                    !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                    outUnsupported = true;
                    outErr = "Metal HDR resampleH band buffer exceeds device limit";
                    return false;
                }
                std::memcpy(bandSrc.contents, srcPtr, srcPixels * sizeof(RGB));
                const MetalBandParams band{0u, 0u, slice.dstRows, 0u};
                id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                [enc setBuffer:bandSrc offset:0 atIndex:0];
                [enc setBuffer:bandDst offset:0 atIndex:1];
                [enc setBytes:&rp length:sizeof(rp) atIndex:2];
                [enc setBuffer:dummyStops offset:0 atIndex:3];
                [enc setBytes:&band length:sizeof(band) atIndex:4];
                dispatch1D(enc, ctx.resampleHPipe, dstPixels, 256u);
                ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
                [enc endEncoding];
                if (!waitCommandBuffer(cmd, outErr)) return false;
                std::memcpy(dstPtr, bandDst.contents, dstPixels * sizeof(RGB));
            }
            return true;
        });
}

bool runMetalResampleVBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    const HdrBandBudget& budget,
    std::string& outErr,
    bool& outUnsupported) {
    const uint32_t dstW = rp.dims[2], srcH = rp.dims[1], dstH = rp.dims[3];
    if (dstW == 0u || srcH == 0u || dstH == 0u) return true;
    const HdrBandPlan plan = planHdrResampleVBands(dstW, srcH, dstH, budget);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;
    id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
    if (!dummyStops) { outUnsupported = true; outErr = "Metal HDR resampleV dummy allocation failed"; return false; }

    return runHdrBandedSpatial(
        plan, input, dstW, output, dstW,
        [&](const char* msg) {
            outUnsupported = true;
            outErr = std::string("Metal ") + msg;
        },
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            @autoreleasepool {
                if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                    !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                    outUnsupported = true;
                    outErr = "Metal HDR resampleV band buffer exceeds device limit";
                    return false;
                }
                std::memcpy(bandSrc.contents, srcPtr, srcPixels * sizeof(RGB));
                const MetalBandParams band{slice.dstY0, slice.srcPixelOffset, slice.dstRows, 0u};
                id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                [enc setBuffer:bandSrc offset:0 atIndex:0];
                [enc setBuffer:bandDst offset:0 atIndex:1];
                [enc setBytes:&rp length:sizeof(rp) atIndex:2];
                [enc setBuffer:dummyStops offset:0 atIndex:3];
                [enc setBytes:&band length:sizeof(band) atIndex:4];
                dispatch1D(enc, ctx.resampleVPipe, dstPixels, 256u);
                ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
                [enc endEncoding];
                if (!waitCommandBuffer(cmd, outErr)) return false;
                std::memcpy(dstPtr, bandDst.contents, dstPixels * sizeof(RGB));
            }
            return true;
        });
}

bool runMetalEffectsBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrEffectsGpuParams& fx,
    const HdrBandBudget& budget,
    std::string& outErr,
    bool& outUnsupported) {
    const uint32_t w = fx.dims[0], h = fx.dims[1];
    if (w == 0u || h == 0u) return true;
    const HdrBandPlan plan = planHdrLinearBands(w, w, h, budget);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;

    return runHdrBandedSpatial(
        plan, input, w, output, w,
        [&](const char* msg) {
            outUnsupported = true;
            outErr = std::string("Metal ") + msg;
        },
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            @autoreleasepool {
                if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                    !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                    outUnsupported = true;
                    outErr = "Metal HDR effects band buffer exceeds device limit";
                    return false;
                }
                std::memcpy(bandSrc.contents, srcPtr, srcPixels * sizeof(RGB));
                const MetalBandParams band{slice.dstY0, 0u, slice.dstRows, 0u};
                id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                [enc setBuffer:bandSrc offset:0 atIndex:0];
                [enc setBuffer:bandDst offset:0 atIndex:1];
                [enc setBytes:&fx length:sizeof(fx) atIndex:2];
                [enc setBytes:&band length:sizeof(band) atIndex:3];
                dispatch1D(enc, ctx.effectsPipe, dstPixels, 256u);
                ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
                [enc endEncoding];
                if (!waitCommandBuffer(cmd, outErr)) return false;
                std::memcpy(dstPtr, bandDst.contents, dstPixels * sizeof(RGB));
            }
            return true;
        });
}

bool runMetalPlanePipeline(
    MetalHdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    id<MTLBuffer> lutBuf,
    float* outEditedHeadroom,
    ImageData& outPlane,
    std::string& outErr,
    int& outFailureKind,
    bool& outUnsupported) {
    const uint64_t srcCount = static_cast<uint64_t>(srcPlane.width) * srcPlane.height;
    const uint64_t editCount = static_cast<uint64_t>(plan.editWidth) * plan.editHeight;
    const uint64_t geomCount = static_cast<uint64_t>(plan.geomWidth) * plan.geomHeight;
    const uint64_t resampHCount = static_cast<uint64_t>(plan.outWidth) * plan.geomHeight;
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * plan.outHeight;
    const uint64_t maxPixels = std::max({srcCount, editCount, geomCount, resampHCount, outCount, uint64_t(1)});
    const size_t workBytes = static_cast<size_t>(maxPixels) * sizeof(RGB);
    const NSUInteger editTpg = clampMetalPow2Threads(ctx.editPipe, 256u);
    if (editTpg == 0u) {
        outUnsupported = true;
        outErr = "Metal HDR edit pipeline reported zero threadgroup capacity";
        return false;
    }
    bool budgetExhausted = false;
    const HdrBandBudget budget = effectiveMetalHdrBudget(ctx, &budgetExhausted);
    if (budgetExhausted) {
        outUnsupported = true;
        outErr = "iOS Metal HDR memory budget exhausted";
        return false;
    }

    if (hdrShouldBandPlanePipeline(plan, static_cast<size_t>(editTpg), budget)) {
        struct MetalBandedOps {
            MetalHdrContext& ctx_;
            id<MTLBuffer> lutBuf_;
            std::string& outErr_;
            int& outFailureKind_;
            bool& outUnsupported_;
            bool edit(const ImageData& src, const HdrGpuRenderPlan& p, RGB* dst, float* peak, const HdrBandBudget& b) {
                return runMetalEditBanded(ctx_, src, p, lutBuf_, dst, peak, b, outErr_, outFailureKind_, outUnsupported_);
            }
            bool geom(const RGB* src, RGB* dst, const HdrGeomGpuParams& gp, const HdrBandBudget& b) {
                return runMetalGeomBanded(ctx_, src, dst, gp, b, outErr_, outUnsupported_);
            }
            bool resampleH(const RGB* src, RGB* dst, const HdrResampleGpuParams& rp, const HdrBandBudget& b) {
                return runMetalResampleHBanded(ctx_, src, dst, rp, b, outErr_, outUnsupported_);
            }
            bool resampleV(const RGB* src, RGB* dst, const HdrResampleGpuParams& rp, const HdrBandBudget& b) {
                return runMetalResampleVBanded(ctx_, src, dst, rp, b, outErr_, outUnsupported_);
            }
            bool detail(const RGB* src, RGB* dst, int w, int h, const HDRDetailOptions& d,
                        const float* veil, float peakLimit, const HdrBandBudget& b) {
                return runMetalDetailBanded(ctx_, src, dst, w, h, d, veil, peakLimit, b, outErr_, outUnsupported_);
            }
            bool effects(const RGB* src, RGB* dst, const HdrEffectsGpuParams& fx, const HdrBandBudget& b) {
                return runMetalEffectsBanded(ctx_, src, dst, fx, b, outErr_, outUnsupported_);
            }
            bool outputSharpen(const RGB* src, RGB* dst, int w, int h, const HdrDetailGpuParams& dp, const HdrBandBudget& b) {
                return runMetalOutputSharpenBanded(ctx_, src, dst, w, h, dp, b, outErr_, outUnsupported_);
            }
        } ops{ctx, lutBuf, outErr, outFailureKind, outUnsupported};
        return runHdrBandedPlanePipeline(
            srcPlane, reusableDstPlane, options, plan, budget, outEditedHeadroom, outPlane, ops);
    }

    id<MTLBuffer> bufA = allocShared(ctx.device, static_cast<size_t>(srcCount) * sizeof(RGB), srcPlane.pixels.data());
    id<MTLBuffer> bufB = allocShared(ctx.device, workBytes);
    id<MTLBuffer> bufC = (plan.hasNonIntegerGeometry || plan.needsResize || plan.hasDetail ||
                          plan.hasEffects || plan.hasOutputSharpening)
        ? allocShared(ctx.device, workBytes)
        : nil;
    if (!bufA || !bufB ||
        ((plan.hasNonIntegerGeometry || plan.needsResize || plan.hasDetail || plan.hasEffects || plan.hasOutputSharpening) && !bufC)) {
        outUnsupported = true;
        outErr = "Metal HDR pixel buffer exceeds device limit";
        return false;
    }

    id<MTLBuffer> errBuf = allocShared(ctx.device, 16u);
    std::memset(errBuf.contents, 0, 16u);

    const NSUInteger editGroups = std::max<NSUInteger>(1u, static_cast<NSUInteger>((editCount + editTpg - 1u) / editTpg));
    id<MTLBuffer> peakBuf = allocShared(ctx.device, static_cast<size_t>(editGroups) * sizeof(float));
    if (!peakBuf) {
        outUnsupported = true;
        outErr = "Metal HDR peak reduction buffer allocation failed";
        return false;
    }

    if (!lutBuf) {
        lutBuf = allocShared(ctx.device, 16u);
    }
    id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);

    {
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        const MetalBandParams fullBand{};

        [enc setBuffer:bufA offset:0 atIndex:0];
        [enc setBuffer:bufB offset:0 atIndex:1];
        [enc setBuffer:lutBuf offset:0 atIndex:2];
        [enc setBytes:&plan.editParams length:sizeof(plan.editParams) atIndex:3];
        [enc setBytes:&plan.curveParams length:sizeof(plan.curveParams) atIndex:4];
        [enc setBuffer:errBuf offset:0 atIndex:5];
        [enc setBuffer:peakBuf offset:0 atIndex:6];
        [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:7];
        [enc setComputePipelineState:ctx.editPipe];
        [enc dispatchThreadgroups:MTLSizeMake(editGroups, 1, 1) threadsPerThreadgroup:MTLSizeMake(editTpg, 1, 1)];

        std::swap(bufA, bufB);
        if (bufB.length < workBytes) {
            bufB = bufC;
        }

        if (plan.hasNonIntegerGeometry) {
            id<MTLBuffer> dstBuf = (bufA == bufC) ? bufB : bufC;
            [enc setBuffer:bufA offset:0 atIndex:0];
            [enc setBuffer:dstBuf offset:0 atIndex:1];
            [enc setBytes:&plan.geomParams length:sizeof(plan.geomParams) atIndex:2];
            [enc setBuffer:dummyStops offset:0 atIndex:3];
            [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:4];
            dispatch1D(enc, ctx.geomPipe, geomCount, 256u);
            bufA = dstBuf;
        }

        if (plan.needsResize) {
            if (plan.outWidth != plan.geomWidth) {
                id<MTLBuffer> dstBuf = (bufA == bufC) ? bufB : bufC;
                [enc setBuffer:bufA offset:0 atIndex:0];
                [enc setBuffer:dstBuf offset:0 atIndex:1];
                [enc setBytes:&plan.resampleParams length:sizeof(plan.resampleParams) atIndex:2];
                [enc setBuffer:dummyStops offset:0 atIndex:3];
                [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:4];
                dispatch1D(enc, ctx.resampleHPipe, resampHCount, 256u);
                bufA = dstBuf;
            }
            if (plan.outHeight != plan.geomHeight) {
                id<MTLBuffer> dstBuf = (bufA == bufC) ? bufB : bufC;
                [enc setBuffer:bufA offset:0 atIndex:0];
                [enc setBuffer:dstBuf offset:0 atIndex:1];
                [enc setBytes:&plan.resampleParams length:sizeof(plan.resampleParams) atIndex:2];
                [enc setBuffer:dummyStops offset:0 atIndex:3];
                [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:4];
                dispatch1D(enc, ctx.resampleVPipe, outCount, 256u);
                bufA = dstBuf;
            }
        }

        [enc endEncoding];
        if (!waitCommandBuffer(cmd, outErr)) return false;

        const auto* flags = static_cast<const uint32_t*>(errBuf.contents);
        if (flags[0] != 0u) {
            outFailureKind = 1;
            outErr = "Nonfinite HDR input";
            return false;
        }
        if (flags[1] != 0u) {
            outFailureKind = 2;
            outErr = "HDR processing produced nonfinite output";
            return false;
        }
    }

    if (plan.hasDetail) {
        id<MTLBuffer> dstBuf = (bufA == bufC) ? bufB : bufC;
        id<MTLBuffer> stopsBuf = nil;
        if (!runMetalDetailPasses(
                ctx, bufA, dstBuf, stopsBuf,
                plan.outWidth, plan.outHeight, options.detail, nullptr, plan.peakLimit, outErr)) {
            return false;
        }
    }

    if (plan.hasEffects || plan.hasOutputSharpening) {
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        const MetalBandParams fullBand{};
        if (plan.hasEffects) {
            id<MTLBuffer> dstBuf = (bufA == bufC) ? bufB : bufC;
            [enc setBuffer:bufA offset:0 atIndex:0];
            [enc setBuffer:dstBuf offset:0 atIndex:1];
            [enc setBytes:&plan.effectsParams length:sizeof(plan.effectsParams) atIndex:2];
            [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:3];
            dispatch1D(enc, ctx.effectsPipe, outCount, 256u);
            bufA = dstBuf;
        }
        if (plan.hasOutputSharpening) {
            id<MTLBuffer> dstBuf = (bufA == bufC) ? bufB : bufC;
            [enc setBuffer:bufA offset:0 atIndex:0];
            [enc setBuffer:dstBuf offset:0 atIndex:1];
            [enc setBytes:&plan.outputSharpenParams length:sizeof(plan.outputSharpenParams) atIndex:2];
            [enc setBuffer:dummyStops offset:0 atIndex:3];
            [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:4];
            dispatch1D(enc, ctx.outSharpenPipe, outCount, 256u);
            bufA = dstBuf;
        }
        [enc endEncoding];
        if (!waitCommandBuffer(cmd, outErr)) return false;
    }

    if (outEditedHeadroom) {
        float peak = 1.0f;
        const auto* dstPixels = static_cast<const RGB*>(bufA.contents);
        if (!plan.hasDetail && !plan.hasEffects && !plan.hasOutputSharpening &&
            !plan.hasNonIntegerGeometry && !plan.needsResize) {
            const auto* peaks = static_cast<const float*>(peakBuf.contents);
            for (NSUInteger i = 0; i < editGroups; ++i) {
                if (std::isfinite(peaks[i])) peak = std::max(peak, peaks[i]);
            }
        } else {
            for (uint64_t i = 0; i < outCount; ++i) {
                const float lum = 0.2126f * dstPixels[i].r + 0.7152f * dstPixels[i].g + 0.0722f * dstPixels[i].b;
                if (!std::isfinite(lum)) {
                    outFailureKind = 2;
                    outErr = "HDR processing produced nonfinite output";
                    return false;
                }
                peak = std::max(peak, lum);
            }
        }
        *outEditedHeadroom = peak;
    }

    if (reusableDstPlane && reusableDstPlane->pixels.size() == outCount) {
        reusableDstPlane->width = plan.outWidth;
        reusableDstPlane->height = plan.outHeight;
        std::memcpy(reusableDstPlane->pixels.data(), bufA.contents, static_cast<size_t>(outCount) * sizeof(RGB));
        outPlane = std::move(*reusableDstPlane);
    } else {
        outPlane = ImageData(plan.outWidth, plan.outHeight);
        std::memcpy(outPlane.pixels.data(), bufA.contents, static_cast<size_t>(outCount) * sizeof(RGB));
    }
    return true;
}

} // namespace

bool metalHdrAvailable() noexcept {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        return dev != nil;
    }
}

bool metalHdrRenderPair(
    const HDRImagePair& source, HDRImagePair* reusableSource,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& hdrPlan, const HdrGpuRenderPlan& sdrPlan,
    HDRImagePair& outPair, HdrGpuOutcome& outcome) {
    auto& ctx = sharedMetalContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Metal, err};
        return false;
    }

    @autoreleasepool {
        id<MTLBuffer> lutBuf = nil;
        if (options.processingVersion >= kHdrProcessingLookVersion && options.look && options.lookStrength > 0.0f) {
            const auto lutTable = extractHdrLookTable(*options.look);
            lutBuf = allocShared(ctx.device, lutTable.size() * sizeof(RGB), lutTable.data());
            if (!lutBuf) {
                outcome = {false, false, HdrGpuBackend::Metal, "Metal HDR look LUT buffer allocation failed"};
                return false;
            }
        }

        float editedHeadroom = 1.0f;
        float editedSdrMax = 0.0f;
        int failureKind = 0;
        bool unsupported = false;
        ImageData outHdr;
        ImageData outSdr;

        ImageData* reuseHdr = reusableSource ? &reusableSource->hdr : nullptr;
        ImageData* reuseSdr = reusableSource ? &reusableSource->sdr : nullptr;

        if (!runMetalPlanePipeline(
                ctx, source.hdr, reuseHdr, options, hdrPlan, lutBuf, &editedHeadroom,
                outHdr, err, failureKind, unsupported)) {
            if (failureKind == 1) throw std::invalid_argument(err);
            if (failureKind == 2) throw std::overflow_error(err);
            outcome = {false, !unsupported, HdrGpuBackend::Metal, err};
            return false;
        }
        checkProcessingCancellation();
        ImageData derivedSdr;
        const ImageData* sdrSrc = &source.sdr;
        if (!reusableSource && source.sdr.pixels.empty() && source.derivedSdr) {
            derivedSdr = materializeCameraSdr(source.hdr);
            sdrSrc = &derivedSdr;
            reuseSdr = &derivedSdr;
        }
        if (!runMetalPlanePipeline(
                ctx, *sdrSrc, reuseSdr, options, sdrPlan, lutBuf, &editedSdrMax,
                outSdr, err, failureKind, unsupported)) {
            if (failureKind == 1) throw std::invalid_argument(err);
            if (failureKind == 2) throw std::overflow_error(err);
            outcome = {false, !unsupported, HdrGpuBackend::Metal, err};
            return false;
        }

        const bool inertLater = !options.geometry.active() && !options.hasDetail() &&
            !options.hasPhotoEffects() && options.outputSharpening == OutputSharpening::Off &&
            (options.longEdge == 0 || options.longEdge >= uint32_t(std::max(source.hdr.width, source.hdr.height)));

        outPair = reusableSource ? std::move(*reusableSource) : HDRImagePair{};
        outPair.hdr = std::move(outHdr);
        outPair.sdr = std::move(outSdr);
        outPair.derivedSdr = false;
        outPair.nativeWidth = source.nativeWidth;
        outPair.nativeHeight = source.nativeHeight;
        const auto nativeOut = geometryOutputSize(
            static_cast<int>(source.nativeWidth), static_cast<int>(source.nativeHeight), options.geometry);
        outPair.outputNativeWidth = static_cast<uint32_t>(nativeOut.first);
        outPair.outputNativeHeight = static_cast<uint32_t>(nativeOut.second);
        outPair.sourceHeadroom = source.sourceHeadroom;
        outPair.editedHeadroom = editedHeadroom;
        outPair.editedSdrHeadroom = (inertLater && sdrPlan.hasEdit) ? std::max(1.0f, editedSdrMax) : 0.0f;
        outPair.decodeRevision = source.decodeRevision;
        outPair.sourceQuality = source.sourceQuality;
        outPair.renderQuality = options.intent;
        outPair.isProxy = source.isProxy || options.intent == HDRQuality::Preview;
        outcome = {true, true, HdrGpuBackend::Metal, {}};
        return true;
    }
}

bool metalHdrRenderPlane(
    const ImageData& sourcePlane, ImageData* reusablePlane,
    const HDRRenderOptions& options, const HdrGpuRenderPlan& plan,
    ImageData& outPlane, float* outContentMax, HdrGpuOutcome& outcome) {
    auto& ctx = sharedMetalContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Metal, err};
        return false;
    }
    @autoreleasepool {
        id<MTLBuffer> lutBuf = nil;
        if (options.processingVersion >= kHdrProcessingLookVersion && options.look && options.lookStrength > 0.0f) {
            const auto lutTable = extractHdrLookTable(*options.look);
            lutBuf = allocShared(ctx.device, lutTable.size() * sizeof(RGB), lutTable.data());
            if (!lutBuf) {
                outcome = {false, false, HdrGpuBackend::Metal, "Metal HDR look LUT buffer allocation failed"};
                return false;
            }
        }
        int failureKind = 0;
        bool unsupported = false;
        if (!runMetalPlanePipeline(
                ctx, sourcePlane, reusablePlane, options, plan, lutBuf, outContentMax,
                outPlane, err, failureKind, unsupported)) {
            if (failureKind == 1) throw std::invalid_argument(err);
            if (failureKind == 2) throw std::overflow_error(err);
            outcome = {false, !unsupported, HdrGpuBackend::Metal, err};
            return false;
        }
        outcome = {true, true, HdrGpuBackend::Metal, {}};
        return true;
    }
}

bool metalHdrRenderDetail(
    const HDRDetailPlan& plan, const RGB* input, RGB* output, HdrGpuOutcome& outcome) {
    auto& ctx = sharedMetalContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Metal, err};
        return false;
    }
    @autoreleasepool {
        const size_t count = static_cast<size_t>(plan.width) * plan.height;
        const size_t bytes = count * sizeof(RGB);
        bool budgetExhausted = false;
        const HdrBandBudget budget = effectiveMetalHdrBudget(ctx, &budgetExhausted);
        if (budgetExhausted) {
            outcome = {false, false, HdrGpuBackend::Metal, "iOS Metal HDR memory budget exhausted"};
            return false;
        }
        const float veil = static_cast<float>(plan.veil);
        if (hdrShouldBandDetail(static_cast<uint32_t>(plan.width), static_cast<uint32_t>(plan.height), budget)) {
            bool unsupported = false;
            if (!runMetalDetailBanded(ctx, input, output, plan.width, plan.height, plan.settings,
                    &veil, static_cast<float>(plan.peak), budget, err, unsupported)) {
                outcome = {false, !unsupported, HdrGpuBackend::Metal, err};
                return false;
            }
            outcome = {true, true, HdrGpuBackend::Metal, {}};
            return true;
        }
        id<MTLBuffer> bufA = allocShared(ctx.device, bytes, input);
        id<MTLBuffer> bufB = allocShared(ctx.device, bytes);
        if (!bufA || !bufB) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal detail buffer exceeds device limit"};
            return false;
        }
        id<MTLBuffer> stopsBuf = nil;
        if (!runMetalDetailPasses(
                ctx, bufA, bufB, stopsBuf,
                plan.width, plan.height, plan.settings, &veil, static_cast<float>(plan.peak), err)) {
            outcome = {false, true, HdrGpuBackend::Metal, err};
            return false;
        }
        std::memcpy(output, bufA.contents, bytes);
        outcome = {true, true, HdrGpuBackend::Metal, {}};
        return true;
    }
}

bool metalHdrRenderOutputSharpening(
    OutputSharpening level, int width, int height, double peak,
    const RGB* input, RGB* output, HdrGpuOutcome& outcome) {
    auto& ctx = sharedMetalContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Metal, err};
        return false;
    }
    @autoreleasepool {
        const size_t count = static_cast<size_t>(width) * height;
        const size_t bytes = count * sizeof(RGB);
        const HdrDetailGpuParams dp = buildHdrOutputSharpenGpuParams(width, height, level, static_cast<float>(peak));
        bool budgetExhausted = false;
        const HdrBandBudget budget = effectiveMetalHdrBudget(ctx, &budgetExhausted);
        if (budgetExhausted) {
            outcome = {false, false, HdrGpuBackend::Metal, "iOS Metal HDR memory budget exhausted"};
            return false;
        }
        if (hdrShouldBandOutputSharpen(static_cast<uint32_t>(width), static_cast<uint32_t>(height), budget)) {
            bool unsupported = false;
            if (!runMetalOutputSharpenBanded(ctx, input, output, width, height, dp, budget, err, unsupported)) {
                outcome = {false, !unsupported, HdrGpuBackend::Metal, err};
                return false;
            }
            outcome = {true, true, HdrGpuBackend::Metal, {}};
            return true;
        }
        id<MTLBuffer> bufA = allocShared(ctx.device, bytes, input);
        id<MTLBuffer> bufB = allocShared(ctx.device, bytes);
        id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
        if (!bufA || !bufB || !dummyStops) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal output sharpen buffer exceeds device limit"};
            return false;
        }
        const MetalBandParams fullBand{};
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setBuffer:bufA offset:0 atIndex:0];
        [enc setBuffer:bufB offset:0 atIndex:1];
        [enc setBytes:&dp length:sizeof(dp) atIndex:2];
        [enc setBuffer:dummyStops offset:0 atIndex:3];
        [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:4];
        dispatch1D(enc, ctx.outSharpenPipe, count, 256u);
        [enc endEncoding];
        if (!waitCommandBuffer(cmd, err)) {
            outcome = {false, true, HdrGpuBackend::Metal, err};
            return false;
        }
        std::memcpy(output, bufB.contents, bytes);
        outcome = {true, true, HdrGpuBackend::Metal, {}};
        return true;
    }
}

bool metalHdrAnalyzeLuminance(
    const float* packedRgb, uint32_t width, uint32_t height,
    LuminanceStatistics& outStats, HdrGpuOutcome& outcome) {
    auto& ctx = sharedMetalContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Metal, err};
        return false;
    }
    @autoreleasepool {
        const size_t count = static_cast<size_t>(width) * height;
        bool budgetExhausted = false;
        const HdrBandBudget budget = effectiveMetalHdrBudget(ctx, &budgetExhausted);
        if (budgetExhausted) {
            outcome = {false, false, HdrGpuBackend::Metal, "iOS Metal HDR memory budget exhausted"};
            return false;
        }
        const NSUInteger tpg = clampMetalPow2Threads(ctx.analyzePipe, 256u);
        if (tpg == 0u) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal HDR analyze pipeline reported zero threadgroup capacity"};
            return false;
        }
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height), 1.0f, 1.0f, 0u, 0u);
        if (hdrShouldBandAnalyze(width, height, static_cast<size_t>(tpg), budget)) {
            id<MTLBuffer> binsBuf = allocShared(ctx.device, 258u * sizeof(uint32_t));
            if (!binsBuf) {
                outcome = {false, false, HdrGpuBackend::Metal, "Metal analyze bins allocation failed"};
                return false;
            }
            std::memset(binsBuf.contents, 0, 258u * sizeof(uint32_t));
            id<MTLBuffer> bandSrc = nil;
            id<MTLBuffer> peakBuf = nil;
            float peak = 1.0f;
            bool ok = runHdrBandedAnalyze(
                packedRgb, width, height, budget, peak,
                [&](const char* msg) { outcome = {false, false, HdrGpuBackend::Metal, std::string("Metal ") + msg}; },
                [&](const HdrBandSlice& slice, const float* bandRgb, size_t bandPixels, float& bandPeak) {
                    const NSUInteger groups = std::max<NSUInteger>(
                        1u, static_cast<NSUInteger>((bandPixels + tpg - 1u) / tpg));
                    @autoreleasepool {
                        if (!ensureMetalShared(ctx.device, bandSrc, bandPixels * sizeof(RGB)) ||
                            !ensureMetalShared(ctx.device, peakBuf, static_cast<size_t>(groups) * sizeof(float))) {
                            outcome = {false, false, HdrGpuBackend::Metal, "Metal analyze band buffer exceeds device limit"};
                            return false;
                        }
                        std::memcpy(bandSrc.contents, bandRgb, bandPixels * sizeof(RGB));
                        const MetalBandParams band{slice.dstY0, 0u, slice.dstRows, 0u};
                        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                        [enc setBuffer:bandSrc offset:0 atIndex:0];
                        [enc setBuffer:binsBuf offset:0 atIndex:1];
                        [enc setBuffer:peakBuf offset:0 atIndex:2];
                        [enc setBytes:&dp length:sizeof(dp) atIndex:3];
                        [enc setBytes:&band length:sizeof(band) atIndex:4];
                        [enc setComputePipelineState:ctx.analyzePipe];
                        [enc dispatchThreadgroups:MTLSizeMake(groups, 1, 1) threadsPerThreadgroup:MTLSizeMake(tpg, 1, 1)];
                        ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
                        [enc endEncoding];
                        if (!waitCommandBuffer(cmd, err)) {
                            outcome = {false, true, HdrGpuBackend::Metal, err};
                            return false;
                        }
                        const auto* groupPeaks = static_cast<const float*>(peakBuf.contents);
                        for (NSUInteger i = 0; i < groups; ++i) bandPeak = std::max(bandPeak, groupPeaks[i]);
                    }
                    return true;
                });
            if (!ok) return false;
            const auto* bins = static_cast<const uint32_t*>(binsBuf.contents);
            if (bins[257] != 0u) {
                outcome = {true, true, HdrGpuBackend::Metal, "Nonfinite HDR pixel"};
                return false;
            }
            LuminanceStatistics result;
            for (size_t i = 0; i < kLuminanceBins; ++i) result.bins[i] = bins[i];
            result.aboveWhite = bins[256];
            result.peak = peak;
            outStats = result;
            outcome = {true, true, HdrGpuBackend::Metal, {}};
            return true;
        }
        id<MTLBuffer> srcBuf = allocShared(ctx.device, count * sizeof(RGB), packedRgb);
        id<MTLBuffer> binsBuf = allocShared(ctx.device, 258u * sizeof(uint32_t));
        const NSUInteger groups = std::max<NSUInteger>(1u, static_cast<NSUInteger>((count + tpg - 1u) / tpg));
        id<MTLBuffer> peakBuf = allocShared(ctx.device, static_cast<size_t>(groups) * sizeof(float));
        if (!srcBuf || !binsBuf || !peakBuf) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal analyze buffer exceeds device limit"};
            return false;
        }
        std::memset(binsBuf.contents, 0, 258u * sizeof(uint32_t));
        const MetalBandParams fullBand{};
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setBuffer:srcBuf offset:0 atIndex:0];
        [enc setBuffer:binsBuf offset:0 atIndex:1];
        [enc setBuffer:peakBuf offset:0 atIndex:2];
        [enc setBytes:&dp length:sizeof(dp) atIndex:3];
        [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:4];
        [enc setComputePipelineState:ctx.analyzePipe];
        [enc dispatchThreadgroups:MTLSizeMake(groups, 1, 1) threadsPerThreadgroup:MTLSizeMake(tpg, 1, 1)];
        [enc endEncoding];
        if (!waitCommandBuffer(cmd, err)) {
            outcome = {false, true, HdrGpuBackend::Metal, err};
            return false;
        }
        const auto* bins = static_cast<const uint32_t*>(binsBuf.contents);
        if (bins[257] != 0u) {
            outcome = {true, true, HdrGpuBackend::Metal, "Nonfinite HDR pixel"};
            return false;
        }
        LuminanceStatistics result;
        for (size_t i = 0; i < kLuminanceBins; ++i) result.bins[i] = bins[i];
        result.aboveWhite = bins[256];
        float peak = 1.0f;
        const auto* groupPeaks = static_cast<const float*>(peakBuf.contents);
        for (NSUInteger i = 0; i < groups; ++i) {
            peak = std::max(peak, groupPeaks[i]);
        }
        result.peak = peak;
        outStats = result;
        outcome = {true, true, HdrGpuBackend::Metal, {}};
        return true;
    }
}

bool metalHdrMapDisplay(
    const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    uint8_t* dst, size_t dstStride, float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, HdrGpuOutcome& outcome) {
    outResult = DisplayResult::Ok;
    auto& ctx = sharedMetalContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Metal, err};
        return false;
    }
    @autoreleasepool {
        const size_t count = static_cast<size_t>(width) * height;
        const size_t pixelRowBytes = static_cast<size_t>(width) * ((flags & kDisplayBgra8Srgb) ? 4u : 8u);
        const size_t outputBytes = static_cast<size_t>(height - 1u) * dstStride + pixelRowBytes;
        bool budgetExhausted = false;
        const HdrBandBudget budget = effectiveMetalHdrBudget(ctx, &budgetExhausted);
        if (budgetExhausted) {
            outcome = {false, false, HdrGpuBackend::Metal, "iOS Metal HDR memory budget exhausted"};
            return false;
        }
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(dstStride));

        if (hdrShouldBandDisplay(width, height, dstStride, pixelRowBytes, budget)) {
            id<MTLBuffer> hdrBuf = nil;
            id<MTLBuffer> sdrBuf = nil;
            id<MTLBuffer> outBuf = nil;
            id<MTLBuffer> errBuf = allocShared(ctx.device, 16u);
            if (!errBuf) {
                outcome = {false, false, HdrGpuBackend::Metal, "Metal display error buffer allocation failed"};
                return false;
            }
            const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
            bool hitError = false;
            bool ok = runHdrBandedDisplay(
                packedHdr, packedSdr, width, height, dst, dstStride, pixelRowBytes, budget,
                [&](const char* msg) { outcome = {false, false, HdrGpuBackend::Metal, std::string("Metal ") + msg}; },
                [&](const HdrBandSlice& slice, const RGB* hdrPtr, const RGB* sdrPtr,
                    size_t bandPixels, size_t bandOutBytes, std::vector<uint8_t>&,
                    const uint8_t*& bandOutPtr, bool& earlyStop) {
                    @autoreleasepool {
                        if (!ensureMetalShared(ctx.device, hdrBuf, bandPixels * sizeof(RGB)) ||
                            !ensureMetalShared(ctx.device, sdrBuf, bandPixels * sizeof(RGB)) ||
                            !ensureMetalShared(ctx.device, outBuf, bandOutBytes)) {
                            outcome = {false, false, HdrGpuBackend::Metal, "Metal display band buffer exceeds device limit"};
                            return false;
                        }
                        std::memcpy(hdrBuf.contents, hdrPtr, bandPixels * sizeof(RGB));
                        std::memcpy(sdrBuf.contents, sdrPtr, bandPixels * sizeof(RGB));
                        std::memcpy(errBuf.contents, initFlags, sizeof(initFlags));
                        const MetalBandParams band{slice.dstY0, 0u, slice.dstRows, 0u};
                        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                        [enc setBuffer:hdrBuf offset:0 atIndex:0];
                        [enc setBuffer:sdrBuf offset:0 atIndex:1];
                        [enc setBuffer:outBuf offset:0 atIndex:2];
                        [enc setBuffer:errBuf offset:0 atIndex:3];
                        [enc setBytes:&dp length:sizeof(dp) atIndex:4];
                        [enc setBytes:&band length:sizeof(band) atIndex:5];
                        dispatch1D(enc, ctx.displayPipe, bandPixels, 256u);
                        ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
                        [enc endEncoding];
                        if (!waitCommandBuffer(cmd, err)) {
                            outcome = {false, true, HdrGpuBackend::Metal, err};
                            return false;
                        }
                        const auto* e = static_cast<const uint32_t*>(errBuf.contents);
                        if (e[0] != 0xFFFFFFFFu || e[1] != 0xFFFFFFFFu) {
                            if (e[1] < e[0]) {
                                outResult = DisplayResult::Unrepresentable;
                                outcome = {true, true, HdrGpuBackend::Metal, "Half-float overflow"};
                            } else {
                                outResult = DisplayResult::NonFinite;
                                outcome = {true, true, HdrGpuBackend::Metal, "Nonfinite HDR display input"};
                            }
                            hitError = true;
                            earlyStop = true;
                            return true;
                        }
                        bandOutPtr = static_cast<const uint8_t*>(outBuf.contents);
                    }
                    return true;
                });
            if (!ok) return false;
            if (!hitError) {
                outcome = {true, true, HdrGpuBackend::Metal, {}};
            }
            return true;
        }
        id<MTLBuffer> hdrBuf = allocShared(ctx.device, count * sizeof(RGB), packedHdr);
        id<MTLBuffer> sdrBuf = allocShared(ctx.device, count * sizeof(RGB), packedSdr);
        id<MTLBuffer> outBuf = allocShared(ctx.device, outputBytes);
        id<MTLBuffer> errBuf = allocShared(ctx.device, 16u);
        if (!hdrBuf || !sdrBuf || !outBuf || !errBuf) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal display buffer exceeds device limit"};
            return false;
        }
        const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
        std::memcpy(errBuf.contents, initFlags, sizeof(initFlags));
        const MetalBandParams fullBand{};
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setBuffer:hdrBuf offset:0 atIndex:0];
        [enc setBuffer:sdrBuf offset:0 atIndex:1];
        [enc setBuffer:outBuf offset:0 atIndex:2];
        [enc setBuffer:errBuf offset:0 atIndex:3];
        [enc setBytes:&dp length:sizeof(dp) atIndex:4];
        [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:5];
        dispatch1D(enc, ctx.displayPipe, count, 256u);
        [enc endEncoding];
        if (!waitCommandBuffer(cmd, err)) {
            outcome = {false, true, HdrGpuBackend::Metal, err};
            return false;
        }
        const auto* e = static_cast<const uint32_t*>(errBuf.contents);
        if (e[0] != 0xFFFFFFFFu || e[1] != 0xFFFFFFFFu) {
            if (e[1] < e[0]) {
                outResult = DisplayResult::Unrepresentable;
                outcome = {true, true, HdrGpuBackend::Metal, "Half-float overflow"};
            } else {
                outResult = DisplayResult::NonFinite;
                outcome = {true, true, HdrGpuBackend::Metal, "Nonfinite HDR display input"};
            }
            return true;
        }
        const auto* srcBytes = static_cast<const uint8_t*>(outBuf.contents);
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * dstStride,
                        srcBytes + static_cast<size_t>(y) * dstStride,
                        pixelRowBytes);
        }
        outcome = {true, true, HdrGpuBackend::Metal, {}};
        return true;
    }
}

bool metalHdrMapDisplaySurface(
    const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    float displayHeadroom, float contentHeadroom, uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface, DisplayResult& outResult, HdrGpuOutcome& outcome) {
    outResult = DisplayResult::Ok;
    if (surface.kind != sony2fuji::GpuSurfaceKind::MetalIOSurface || !surface.nativeHandle ||
        surface.width != width || surface.height != height) {
        outcome = {false, false, HdrGpuBackend::Metal, "Unsupported target surface for Metal HDR display"};
        return false;
    }
    const bool bgra8 = (flags & kDisplayBgra8Srgb) != 0u;
    MTLPixelFormat mtlFormat = MTLPixelFormatInvalid;
    size_t expectedBpe = 0;
    if (bgra8) {
        if (surface.pixelFormat == 3u) {
            mtlFormat = MTLPixelFormatBGRA8Unorm;
            expectedBpe = 4u;
        } else if (surface.pixelFormat == 1u) {
            mtlFormat = MTLPixelFormatRGBA8Unorm;
            expectedBpe = 4u;
        } else {
            outcome = {false, false, HdrGpuBackend::Metal, "Unsupported 8-bit HDR display surface pixel format"};
            return false;
        }
    } else {
        if (surface.pixelFormat == 2u) {
            mtlFormat = MTLPixelFormatRGBA16Float;
            expectedBpe = 8u;
        } else {
            outcome = {false, false, HdrGpuBackend::Metal, "Unsupported float16 HDR display surface pixel format"};
            return false;
        }
    }
    auto& ctx = sharedMetalContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Metal, err};
        return false;
    }
    @autoreleasepool {
        IOSurfaceRef ioSurface = static_cast<IOSurfaceRef>(surface.nativeHandle);
        const size_t surfW = IOSurfaceGetWidth(ioSurface);
        const size_t surfH = IOSurfaceGetHeight(ioSurface);
        const size_t surfBpe = IOSurfaceGetBytesPerElement(ioSurface);
        const size_t surfRow = IOSurfaceGetBytesPerRow(ioSurface);
        if (surfW < width || surfH < height || surfBpe != expectedBpe ||
            surfRow < static_cast<size_t>(width) * expectedBpe) {
            outcome = {false, false, HdrGpuBackend::Metal, "IOSurface layout does not match HDR display format"};
            return false;
        }
        // 超限描述符会让 Metal 断言终止进程；报告不支持后调用方显示 SDR。
        if (!sony2fuji::gpu::metalTex2DFits(ctx.device, width, height)) {
            outcome = {false, false, HdrGpuBackend::Metal, "HDR display surface exceeds the Metal 2D texture size limit"};
            return false;
        }
        MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:mtlFormat
                                                                                      width:width
                                                                                     height:height
                                                                                  mipmapped:NO];
        desc.usage = MTLTextureUsageShaderWrite;
        id<MTLTexture> outTex = [ctx.device newTextureWithDescriptor:desc iosurface:ioSurface plane:0];
        if (!outTex) {
            outcome = {false, true, HdrGpuBackend::Metal, "Failed to wrap IOSurface as Metal texture"};
            return false;
        }
        const size_t count = static_cast<size_t>(width) * height;
        bool budgetExhausted = false;
        const HdrBandBudget budget = effectiveMetalHdrBudget(ctx, &budgetExhausted);
        if (budgetExhausted) {
            outcome = {false, false, HdrGpuBackend::Metal, "iOS Metal HDR memory budget exhausted"};
            return false;
        }
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(surfRow));
        const NSUInteger maxT = std::max<NSUInteger>(1u, ctx.displayTexturePipe.maxTotalThreadsPerThreadgroup);
        const NSUInteger tx = std::min<NSUInteger>(16u, maxT);
        const NSUInteger ty = std::max<NSUInteger>(1u, std::min<NSUInteger>(16u, maxT / tx));

        if (hdrShouldBandDisplaySurface(width, height, budget)) {
            id<MTLBuffer> hdrBuf = nil;
            id<MTLBuffer> sdrBuf = nil;
            id<MTLBuffer> errBuf = allocShared(ctx.device, 16u);
            if (!errBuf) {
                outcome = {false, false, HdrGpuBackend::Metal, "Metal display surface error buffer allocation failed"};
                return false;
            }
            const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
            bool hitError = false;
            bool ok = runHdrBandedDisplaySurface(
                packedHdr, packedSdr, width, height, budget,
                [&](const char* msg) { outcome = {false, false, HdrGpuBackend::Metal, std::string("Metal ") + msg}; },
                [&](const HdrBandSlice& slice, const RGB* hdrPtr, const RGB* sdrPtr,
                    size_t bandPixels, bool& earlyStop) {
                    @autoreleasepool {
                        if (!ensureMetalShared(ctx.device, hdrBuf, bandPixels * sizeof(RGB)) ||
                            !ensureMetalShared(ctx.device, sdrBuf, bandPixels * sizeof(RGB))) {
                            outcome = {false, false, HdrGpuBackend::Metal, "Metal display surface band buffer exceeds device limit"};
                            return false;
                        }
                        std::memcpy(hdrBuf.contents, hdrPtr, bandPixels * sizeof(RGB));
                        std::memcpy(sdrBuf.contents, sdrPtr, bandPixels * sizeof(RGB));
                        std::memcpy(errBuf.contents, initFlags, sizeof(initFlags));
                        const MetalBandParams band{slice.dstY0, 0u, slice.dstRows, 0u};
                        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                        [enc setComputePipelineState:ctx.displayTexturePipe];
                        [enc setBuffer:hdrBuf offset:0 atIndex:0];
                        [enc setBuffer:sdrBuf offset:0 atIndex:1];
                        [enc setTexture:outTex atIndex:0];
                        [enc setBuffer:errBuf offset:0 atIndex:2];
                        [enc setBytes:&dp length:sizeof(dp) atIndex:3];
                        [enc setBytes:&band length:sizeof(band) atIndex:4];
                        [enc dispatchThreadgroups:MTLSizeMake((width + tx - 1u) / tx, (slice.dstRows + ty - 1u) / ty, 1u)
                            threadsPerThreadgroup:MTLSizeMake(tx, ty, 1u)];
                        ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
                        [enc endEncoding];
                        if (!waitCommandBuffer(cmd, err)) {
                            outcome = {false, true, HdrGpuBackend::Metal, err};
                            return false;
                        }
                        const auto* e = static_cast<const uint32_t*>(errBuf.contents);
                        if (e[0] != 0xFFFFFFFFu || e[1] != 0xFFFFFFFFu) {
                            if (e[1] < e[0]) {
                                outResult = DisplayResult::Unrepresentable;
                                outcome = {true, true, HdrGpuBackend::Metal, "Half-float overflow"};
                            } else {
                                outResult = DisplayResult::NonFinite;
                                outcome = {true, true, HdrGpuBackend::Metal, "Nonfinite HDR display input"};
                            }
                            hitError = true;
                            earlyStop = true;
                            return true;
                        }
                    }
                    return true;
                });
            if (!ok) return false;
            if (!hitError) {
                outcome = {true, true, HdrGpuBackend::Metal, {}};
            }
            return true;
        }
        id<MTLBuffer> hdrBuf = allocShared(ctx.device, count * sizeof(RGB), packedHdr);
        id<MTLBuffer> sdrBuf = allocShared(ctx.device, count * sizeof(RGB), packedSdr);
        id<MTLBuffer> errBuf = allocShared(ctx.device, 16u);
        if (!hdrBuf || !sdrBuf || !errBuf) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal display buffer exceeds device limit"};
            return false;
        }
        const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
        std::memcpy(errBuf.contents, initFlags, sizeof(initFlags));
        const MetalBandParams fullBand{};
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setComputePipelineState:ctx.displayTexturePipe];
        [enc setBuffer:hdrBuf offset:0 atIndex:0];
        [enc setBuffer:sdrBuf offset:0 atIndex:1];
        [enc setTexture:outTex atIndex:0];
        [enc setBuffer:errBuf offset:0 atIndex:2];
        [enc setBytes:&dp length:sizeof(dp) atIndex:3];
        [enc setBytes:&fullBand length:sizeof(fullBand) atIndex:4];
        [enc dispatchThreadgroups:MTLSizeMake((width + tx - 1u) / tx, (height + ty - 1u) / ty, 1u)
            threadsPerThreadgroup:MTLSizeMake(tx, ty, 1u)];
        [enc endEncoding];
        if (!waitCommandBuffer(cmd, err)) {
            outcome = {false, true, HdrGpuBackend::Metal, err};
            return false;
        }
        const auto* e = static_cast<const uint32_t*>(errBuf.contents);
        if (e[0] != 0xFFFFFFFFu || e[1] != 0xFFFFFFFFu) {
            if (e[1] < e[0]) {
                outResult = DisplayResult::Unrepresentable;
                outcome = {true, true, HdrGpuBackend::Metal, "Half-float overflow"};
            } else {
                outResult = DisplayResult::NonFinite;
                outcome = {true, true, HdrGpuBackend::Metal, "Nonfinite HDR display input"};
            }
            return true;
        }
        outcome = {true, true, HdrGpuBackend::Metal, {}};
        return true;
    }
}

uint64_t metalHdrBandedDispatchCount() noexcept {
    return sharedMetalContext().bandedDispatches.load(std::memory_order_relaxed);
}

} // namespace sony2fuji::hdr::detail

#endif // __APPLE__
