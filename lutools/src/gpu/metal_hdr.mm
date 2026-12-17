#if defined(__APPLE__)

#include "gpu/hdr_gpu.h"
#include "gpu/hdr_gpu_bands.h"
#include "gpu/metal_hdr_shader.h"
#include "gpu/metal_library_loader.h"
#include "gpu/metal_texture_limits.h"
#include "gpu/device_retry.h"
#include "core/hdr_look.h"
#include "core/photo_geometry.h"
#include "core/processing_cancellation.h"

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

size_t effectiveMetalHdrBudget(const MetalHdrContext& ctx) noexcept {
    const size_t maxBuf = ctx.device ? static_cast<size_t>([ctx.device maxBufferLength]) : ctx.residentBudget;
    return parseHdrBudgetEnv("SONY2FUJI_METAL_HDR_BUDGET_BYTES", ctx.residentBudget, maxBuf);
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
    size_t bandBytes,
    std::string& outErr,
    bool& outUnsupported) {
    if (width <= 0 || height <= 0) return true;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const float veil = precomputedVeil
        ? *precomputedVeil
        : (detail.dehaze != 0.0f ? computeVeilHost(input, width, height) : 0.0f);
    const HdrDetailGpuParams dp = buildHdrDetailGpuParams(width, height, detail, veil, peakLimit);
    const uint32_t halo = static_cast<uint32_t>(std::max(1, detail.halo(width, height)));
    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(w) * sizeof(RGB), bandBytes, h);

    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandStops = nil;
    id<MTLBuffer> bandDst = nil;

    for (uint32_t y0 = 0u; y0 < h; ) {
        checkProcessingCancellation();
        uint32_t rows = std::min(maxBandRows, h - y0);
        uint32_t srcFirst = y0 > halo ? (y0 - halo) : 0u;
        uint32_t srcLast = std::min(h - 1u, y0 + rows - 1u + halo);
        while (rows > 1u && static_cast<size_t>(srcLast - srcFirst + 1u) * w * sizeof(RGB) > bandBytes) {
            rows = std::max<uint32_t>(1u, rows / 2u);
            srcFirst = y0 > halo ? (y0 - halo) : 0u;
            srcLast = std::min(h - 1u, y0 + rows - 1u + halo);
        }
        const uint32_t srcRows = srcLast - srcFirst + 1u;
        const size_t srcPixels = static_cast<size_t>(srcRows) * w;
        const size_t dstPixels = static_cast<size_t>(rows) * w;
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * w;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            outUnsupported = true;
            outErr = "Metal HDR detail band offset overflow";
            return false;
        }
        @autoreleasepool {
            if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                !ensureMetalShared(ctx.device, bandStops, srcPixels * sizeof(float)) ||
                !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                outUnsupported = true;
                outErr = "Metal HDR detail band buffer exceeds device limit";
                return false;
            }
            std::memcpy(bandSrc.contents, input + static_cast<size_t>(srcFirst) * w, srcPixels * sizeof(RGB));
            const MetalBandParams stopsBand{0u, 0u, srcRows, 0u};
            const MetalBandParams applyBand{y0, static_cast<uint32_t>(srcPixelOffset64), rows, 0u};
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
            std::memcpy(output + static_cast<size_t>(y0) * w, bandDst.contents, dstPixels * sizeof(RGB));
        }
        y0 += rows;
    }
    return true;
}

bool runMetalOutputSharpenBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HdrDetailGpuParams& dp,
    size_t bandBytes,
    std::string& outErr,
    bool& outUnsupported) {
    if (width <= 0 || height <= 0) return true;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(w) * sizeof(RGB), bandBytes, h);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;
    id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
    if (!dummyStops) {
        outUnsupported = true;
        outErr = "Metal HDR output sharpen dummy buffer allocation failed";
        return false;
    }
    for (uint32_t y0 = 0u; y0 < h; ) {
        checkProcessingCancellation();
        uint32_t rows = std::min(maxBandRows, h - y0);
        uint32_t srcFirst = y0 > 0u ? (y0 - 1u) : 0u;
        uint32_t srcLast = std::min(h - 1u, y0 + rows);
        while (rows > 1u && static_cast<size_t>(srcLast - srcFirst + 1u) * w * sizeof(RGB) > bandBytes) {
            rows = std::max<uint32_t>(1u, rows / 2u);
            srcFirst = y0 > 0u ? (y0 - 1u) : 0u;
            srcLast = std::min(h - 1u, y0 + rows);
        }
        const uint32_t srcRows = srcLast - srcFirst + 1u;
        const size_t srcPixels = static_cast<size_t>(srcRows) * w;
        const size_t dstPixels = static_cast<size_t>(rows) * w;
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * w;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            outUnsupported = true;
            outErr = "Metal HDR output sharpen band offset overflow";
            return false;
        }
        @autoreleasepool {
            if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                outUnsupported = true;
                outErr = "Metal HDR output sharpen band buffer exceeds device limit";
                return false;
            }
            std::memcpy(bandSrc.contents, input + static_cast<size_t>(srcFirst) * w, srcPixels * sizeof(RGB));
            const MetalBandParams band{y0, static_cast<uint32_t>(srcPixelOffset64), rows, 0u};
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
            std::memcpy(output + static_cast<size_t>(y0) * w, bandDst.contents, dstPixels * sizeof(RGB));
        }
        y0 += rows;
    }
    return true;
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
    size_t bandBytes,
    std::string& outErr,
    int& outFailureKind,
    bool& outUnsupported) {
    const uint32_t editW = static_cast<uint32_t>(plan.editWidth);
    const uint32_t editH = static_cast<uint32_t>(plan.editHeight);
    if (editW == 0u || editH == 0u) return true;
    const bool hasIntGeom = plan.editParams.meta[2] != 0u;
    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(editW) * sizeof(RGB), bandBytes, editH);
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
    std::vector<RGB> gatherBuf;
    float maxPeak = 1.0f;

    for (uint32_t y0 = 0u; y0 < editH; ) {
        checkProcessingCancellation();
        const uint32_t rows = std::min(maxBandRows, editH - y0);
        const size_t bandPixels = static_cast<size_t>(rows) * editW;
        const NSUInteger bandGroups = std::max<NSUInteger>(1u, static_cast<NSUInteger>((bandPixels + tpg - 1u) / tpg));
        @autoreleasepool {
            if (!ensureMetalShared(ctx.device, bandSrc, bandPixels * sizeof(RGB)) ||
                !ensureMetalShared(ctx.device, bandDst, bandPixels * sizeof(RGB)) ||
                !ensureMetalShared(ctx.device, peakBuf, static_cast<size_t>(bandGroups) * sizeof(float))) {
                outUnsupported = true;
                outErr = "Metal HDR edit band buffer exceeds device limit";
                return false;
            }
            if (hasIntGeom) {
                hdrGatherIntGeomBand(srcPlane, plan.editParams, y0, rows, gatherBuf);
                std::memcpy(bandSrc.contents, gatherBuf.data(), bandPixels * sizeof(RGB));
            } else {
                std::memcpy(bandSrc.contents, srcPlane.pixels.data() + static_cast<size_t>(y0) * editW, bandPixels * sizeof(RGB));
            }
            HdrEditGpuParams ep = plan.editParams;
            ep.dims[0] = editW;
            ep.dims[1] = rows;
            ep.dims[2] = editW;
            ep.dims[3] = rows;
            ep.meta[2] = 0u;
            const MetalBandParams band{y0, 0u, rows, 0u};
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
            std::memcpy(dstPixels + static_cast<size_t>(y0) * editW, bandDst.contents, bandPixels * sizeof(RGB));
            if (outPeak) {
                const auto* peaks = static_cast<const float*>(peakBuf.contents);
                for (NSUInteger i = 0; i < bandGroups; ++i) {
                    if (std::isfinite(peaks[i])) maxPeak = std::max(maxPeak, peaks[i]);
                }
            }
        }
        y0 += rows;
    }
    if (outPeak) *outPeak = maxPeak;
    return true;
}

bool runMetalGeomBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrGeomGpuParams& gp,
    size_t bandBytes,
    std::string& outErr,
    bool& outUnsupported) {
    const uint32_t srcW = gp.dims[0], srcH = gp.dims[1], dstW = gp.dims[2], dstH = gp.dims[3];
    if (srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u) return true;
    const size_t srcRowBytes = static_cast<size_t>(srcW) * sizeof(RGB);
    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(dstW) * sizeof(RGB), bandBytes, dstH);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;
    id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
    if (!dummyStops) { outUnsupported = true; outErr = "Metal HDR geom dummy allocation failed"; return false; }

    for (uint32_t y0 = 0u; y0 < dstH; ) {
        checkProcessingCancellation();
        uint32_t rows = std::min(maxBandRows, dstH - y0);
        uint32_t srcFirst = 0u, srcLast = srcH - 1u;
        hdrGeomBandSourceRange(gp, y0, rows, srcFirst, srcLast);
        while (rows > 1u && static_cast<size_t>(srcLast - srcFirst + 1u) * srcRowBytes > bandBytes) {
            rows = std::max<uint32_t>(1u, rows / 2u);
            hdrGeomBandSourceRange(gp, y0, rows, srcFirst, srcLast);
        }
        const uint32_t srcRows = srcLast - srcFirst + 1u;
        const size_t srcPixels = static_cast<size_t>(srcRows) * srcW;
        const size_t dstPixels = static_cast<size_t>(rows) * dstW;
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * srcW;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            outUnsupported = true;
            outErr = "Metal HDR geometry band offset overflow";
            return false;
        }
        @autoreleasepool {
            if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                outUnsupported = true;
                outErr = "Metal HDR geometry band buffer exceeds device limit";
                return false;
            }
            std::memcpy(bandSrc.contents, input + static_cast<size_t>(srcFirst) * srcW, srcPixels * sizeof(RGB));
            const MetalBandParams band{y0, static_cast<uint32_t>(srcPixelOffset64), rows, 0u};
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
            std::memcpy(output + static_cast<size_t>(y0) * dstW, bandDst.contents, dstPixels * sizeof(RGB));
        }
        y0 += rows;
    }
    return true;
}

bool runMetalResampleHBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    size_t bandBytes,
    std::string& outErr,
    bool& outUnsupported) {
    const uint32_t srcW = rp.dims[0], srcH = rp.dims[1], dstW = rp.dims[2];
    if (srcW == 0u || srcH == 0u || dstW == 0u) return true;
    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(std::max(srcW, dstW)) * sizeof(RGB), bandBytes, srcH);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;
    id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
    if (!dummyStops) { outUnsupported = true; outErr = "Metal HDR resampleH dummy allocation failed"; return false; }

    for (uint32_t y0 = 0u; y0 < srcH; ) {
        checkProcessingCancellation();
        const uint32_t rows = std::min(maxBandRows, srcH - y0);
        const size_t srcPixels = static_cast<size_t>(rows) * srcW;
        const size_t dstPixels = static_cast<size_t>(rows) * dstW;
        @autoreleasepool {
            if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                outUnsupported = true;
                outErr = "Metal HDR resampleH band buffer exceeds device limit";
                return false;
            }
            std::memcpy(bandSrc.contents, input + static_cast<size_t>(y0) * srcW, srcPixels * sizeof(RGB));
            const MetalBandParams band{0u, 0u, rows, 0u};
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
            std::memcpy(output + static_cast<size_t>(y0) * dstW, bandDst.contents, dstPixels * sizeof(RGB));
        }
        y0 += rows;
    }
    return true;
}

bool runMetalResampleVBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    size_t bandBytes,
    std::string& outErr,
    bool& outUnsupported) {
    const uint32_t dstW = rp.dims[2], srcH = rp.dims[1], dstH = rp.dims[3];
    if (dstW == 0u || srcH == 0u || dstH == 0u) return true;
    const size_t rowBytes = static_cast<size_t>(dstW) * sizeof(RGB);
    const uint32_t maxBandRows = bandRowsForBudget(rowBytes, bandBytes, dstH);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;
    id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
    if (!dummyStops) { outUnsupported = true; outErr = "Metal HDR resampleV dummy allocation failed"; return false; }

    for (uint32_t y0 = 0u; y0 < dstH; ) {
        checkProcessingCancellation();
        uint32_t rows = std::min(maxBandRows, dstH - y0);
        uint32_t srcFirst = 0u, srcLast = srcH - 1u;
        hdrResampleVBandSourceRange(srcH, dstH, y0, rows, srcFirst, srcLast);
        while (rows > 1u && static_cast<size_t>(srcLast - srcFirst + 1u) * rowBytes > bandBytes) {
            rows = std::max<uint32_t>(1u, rows / 2u);
            hdrResampleVBandSourceRange(srcH, dstH, y0, rows, srcFirst, srcLast);
        }
        const uint32_t srcRows = srcLast - srcFirst + 1u;
        const size_t srcPixels = static_cast<size_t>(srcRows) * dstW;
        const size_t dstPixels = static_cast<size_t>(rows) * dstW;
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * dstW;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            outUnsupported = true;
            outErr = "Metal HDR resampleV band offset overflow";
            return false;
        }
        @autoreleasepool {
            if (!ensureMetalShared(ctx.device, bandSrc, srcPixels * sizeof(RGB)) ||
                !ensureMetalShared(ctx.device, bandDst, dstPixels * sizeof(RGB))) {
                outUnsupported = true;
                outErr = "Metal HDR resampleV band buffer exceeds device limit";
                return false;
            }
            std::memcpy(bandSrc.contents, input + static_cast<size_t>(srcFirst) * dstW, srcPixels * sizeof(RGB));
            const MetalBandParams band{y0, static_cast<uint32_t>(srcPixelOffset64), rows, 0u};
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
            std::memcpy(output + static_cast<size_t>(y0) * dstW, bandDst.contents, dstPixels * sizeof(RGB));
        }
        y0 += rows;
    }
    return true;
}

bool runMetalEffectsBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrEffectsGpuParams& fx,
    size_t bandBytes,
    std::string& outErr,
    bool& outUnsupported) {
    const uint32_t w = fx.dims[0], h = fx.dims[1];
    if (w == 0u || h == 0u) return true;
    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(w) * sizeof(RGB), bandBytes, h);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;

    for (uint32_t y0 = 0u; y0 < h; ) {
        checkProcessingCancellation();
        const uint32_t rows = std::min(maxBandRows, h - y0);
        const size_t pixels = static_cast<size_t>(rows) * w;
        @autoreleasepool {
            if (!ensureMetalShared(ctx.device, bandSrc, pixels * sizeof(RGB)) ||
                !ensureMetalShared(ctx.device, bandDst, pixels * sizeof(RGB))) {
                outUnsupported = true;
                outErr = "Metal HDR effects band buffer exceeds device limit";
                return false;
            }
            std::memcpy(bandSrc.contents, input + static_cast<size_t>(y0) * w, pixels * sizeof(RGB));
            const MetalBandParams band{y0, 0u, rows, 0u};
            id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            [enc setBuffer:bandSrc offset:0 atIndex:0];
            [enc setBuffer:bandDst offset:0 atIndex:1];
            [enc setBytes:&fx length:sizeof(fx) atIndex:2];
            [enc setBytes:&band length:sizeof(band) atIndex:3];
            dispatch1D(enc, ctx.effectsPipe, pixels, 256u);
            ctx.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
            [enc endEncoding];
            if (!waitCommandBuffer(cmd, outErr)) return false;
            std::memcpy(output + static_cast<size_t>(y0) * w, bandDst.contents, pixels * sizeof(RGB));
        }
        y0 += rows;
    }
    return true;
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
    const bool needsLaterStages = plan.hasNonIntegerGeometry || plan.needsResize || plan.hasDetail ||
        plan.hasEffects || plan.hasOutputSharpening;
    const size_t budget = effectiveMetalHdrBudget(ctx);
    const size_t maxBufLen = static_cast<size_t>([ctx.device maxBufferLength]);
    const size_t estBytes = static_cast<size_t>(srcCount) * sizeof(RGB) +
        workBytes * (needsLaterStages ? 2u : 1u) +
        (plan.hasDetail ? static_cast<size_t>(outCount) * sizeof(float) : 0u);

    if (estBytes > budget || workBytes > maxBufLen || static_cast<size_t>(srcCount) * sizeof(RGB) > maxBufLen) {
        const size_t bandBytes = std::min<size_t>(kHdrBandBytes, budget);
        const bool canReuseDst = reusableDstPlane && reusableDstPlane->pixels.size() == outCount;
        const bool editOnly = !needsLaterStages;

        ImageData curHost;
        float editPeak = 1.0f;
        if (editOnly && canReuseDst && plan.editParams.meta[2] == 0u) {
            reusableDstPlane->width = plan.editWidth;
            reusableDstPlane->height = plan.editHeight;
            if (!runMetalEditBanded(ctx, srcPlane, plan, lutBuf, reusableDstPlane->pixels.data(),
                    outEditedHeadroom ? &editPeak : nullptr, bandBytes, outErr, outFailureKind, outUnsupported)) {
                return false;
            }
            outPlane = std::move(*reusableDstPlane);
        } else {
            curHost = ImageData(plan.editWidth, plan.editHeight);
            if (!runMetalEditBanded(ctx, srcPlane, plan, lutBuf, curHost.pixels.data(),
                    (outEditedHeadroom && editOnly) ? &editPeak : nullptr, bandBytes, outErr, outFailureKind, outUnsupported)) {
                return false;
            }
            if (editOnly) {
                if (canReuseDst) {
                    reusableDstPlane->width = plan.outWidth;
                    reusableDstPlane->height = plan.outHeight;
                    std::memcpy(reusableDstPlane->pixels.data(), curHost.pixels.data(), static_cast<size_t>(outCount) * sizeof(RGB));
                    outPlane = std::move(*reusableDstPlane);
                } else {
                    outPlane = std::move(curHost);
                }
            }
        }

        if (!editOnly) {
            if (plan.hasNonIntegerGeometry) {
                ImageData nextHost(plan.geomWidth, plan.geomHeight);
                if (!runMetalGeomBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(),
                        plan.geomParams, bandBytes, outErr, outUnsupported)) {
                    return false;
                }
                curHost = std::move(nextHost);
            }
            if (plan.needsResize) {
                if (plan.outWidth != plan.geomWidth) {
                    ImageData nextHost(plan.outWidth, plan.geomHeight);
                    if (!runMetalResampleHBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(),
                            plan.resampleParams, bandBytes, outErr, outUnsupported)) {
                        return false;
                    }
                    curHost = std::move(nextHost);
                }
                if (plan.outHeight != plan.geomHeight) {
                    ImageData nextHost(plan.outWidth, plan.outHeight);
                    if (!runMetalResampleVBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(),
                            plan.resampleParams, bandBytes, outErr, outUnsupported)) {
                        return false;
                    }
                    curHost = std::move(nextHost);
                }
            }
            if (plan.hasDetail) {
                ImageData nextHost(plan.outWidth, plan.outHeight);
                if (!runMetalDetailBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(),
                        plan.outWidth, plan.outHeight, options.detail, nullptr, plan.peakLimit, bandBytes,
                        outErr, outUnsupported)) {
                    return false;
                }
                curHost = std::move(nextHost);
            }
            if (plan.hasEffects) {
                ImageData nextHost(plan.outWidth, plan.outHeight);
                if (!runMetalEffectsBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(),
                        plan.effectsParams, bandBytes, outErr, outUnsupported)) {
                    return false;
                }
                curHost = std::move(nextHost);
            }
            if (plan.hasOutputSharpening) {
                ImageData nextHost(plan.outWidth, plan.outHeight);
                if (!runMetalOutputSharpenBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(),
                        plan.outWidth, plan.outHeight, plan.outputSharpenParams, bandBytes, outErr, outUnsupported)) {
                    return false;
                }
                curHost = std::move(nextHost);
            }
            if (canReuseDst) {
                reusableDstPlane->width = plan.outWidth;
                reusableDstPlane->height = plan.outHeight;
                std::memcpy(reusableDstPlane->pixels.data(), curHost.pixels.data(), static_cast<size_t>(outCount) * sizeof(RGB));
                outPlane = std::move(*reusableDstPlane);
            } else {
                outPlane = std::move(curHost);
            }
        }

        if (outEditedHeadroom) {
            if (editOnly) {
                *outEditedHeadroom = editPeak;
            } else {
                float peak = 1.0f;
                for (const auto& p : outPlane.pixels) {
                    const float lum = 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
                    if (!std::isfinite(lum)) {
                        outFailureKind = 2;
                        outErr = "HDR processing produced nonfinite output";
                        return false;
                    }
                    peak = std::max(peak, lum);
                }
                *outEditedHeadroom = peak;
            }
        }
        return true;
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

    const NSUInteger tpg = clampMetalPow2Threads(ctx.editPipe, 256u);
    if (tpg == 0u) {
        outUnsupported = true;
        outErr = "Metal HDR edit pipeline reported zero threadgroup capacity";
        return false;
    }
    const NSUInteger editGroups = std::max<NSUInteger>(1u, static_cast<NSUInteger>((editCount + tpg - 1u) / tpg));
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
        [enc dispatchThreadgroups:MTLSizeMake(editGroups, 1, 1) threadsPerThreadgroup:MTLSizeMake(tpg, 1, 1)];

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
        if (!runMetalPlanePipeline(
                ctx, source.sdr, reuseSdr, options, sdrPlan, lutBuf, &editedSdrMax,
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
        const size_t budget = effectiveMetalHdrBudget(ctx);
        const size_t maxBufLen = static_cast<size_t>([ctx.device maxBufferLength]);
        const float veil = static_cast<float>(plan.veil);
        if (bytes * 2u + count * sizeof(float) > budget || bytes > maxBufLen) {
            bool unsupported = false;
            if (!runMetalDetailBanded(ctx, input, output, plan.width, plan.height, plan.settings,
                    &veil, static_cast<float>(plan.peak), std::min<size_t>(kHdrBandBytes, budget), err, unsupported)) {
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
        const size_t budget = effectiveMetalHdrBudget(ctx);
        const size_t maxBufLen = static_cast<size_t>([ctx.device maxBufferLength]);
        if (bytes * 2u > budget || bytes > maxBufLen) {
            bool unsupported = false;
            if (!runMetalOutputSharpenBanded(ctx, input, output, width, height, dp,
                    std::min<size_t>(kHdrBandBytes, budget), err, unsupported)) {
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
        const size_t budget = effectiveMetalHdrBudget(ctx);
        const size_t maxBufLen = static_cast<size_t>([ctx.device maxBufferLength]);
        const NSUInteger tpg = clampMetalPow2Threads(ctx.analyzePipe, 256u);
        if (tpg == 0u) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal HDR analyze pipeline reported zero threadgroup capacity"};
            return false;
        }
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height), 1.0f, 1.0f, 0u, 0u);
        if (count * sizeof(RGB) > budget || count * sizeof(RGB) > maxBufLen) {
            const size_t bandBytes = std::min<size_t>(kHdrBandBytes, budget);
            const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(width) * sizeof(RGB), bandBytes, height);
            id<MTLBuffer> binsBuf = allocShared(ctx.device, 258u * sizeof(uint32_t));
            if (!binsBuf) {
                outcome = {false, false, HdrGpuBackend::Metal, "Metal analyze bins allocation failed"};
                return false;
            }
            std::memset(binsBuf.contents, 0, 258u * sizeof(uint32_t));
            id<MTLBuffer> bandSrc = nil;
            id<MTLBuffer> peakBuf = nil;
            float peak = 1.0f;
            for (uint32_t y0 = 0u; y0 < height; ) {
                checkProcessingCancellation();
                const uint32_t rows = std::min(maxBandRows, height - y0);
                const size_t bandPixels = static_cast<size_t>(rows) * width;
                const NSUInteger groups = std::max<NSUInteger>(1u, static_cast<NSUInteger>((bandPixels + tpg - 1u) / tpg));
                @autoreleasepool {
                    if (!ensureMetalShared(ctx.device, bandSrc, bandPixels * sizeof(RGB)) ||
                        !ensureMetalShared(ctx.device, peakBuf, static_cast<size_t>(groups) * sizeof(float))) {
                        outcome = {false, false, HdrGpuBackend::Metal, "Metal analyze band buffer exceeds device limit"};
                        return false;
                    }
                    std::memcpy(bandSrc.contents, packedRgb + static_cast<size_t>(y0) * width * 3u, bandPixels * sizeof(RGB));
                    const MetalBandParams band{y0, 0u, rows, 0u};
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
                    for (NSUInteger i = 0; i < groups; ++i) peak = std::max(peak, groupPeaks[i]);
                }
                y0 += rows;
            }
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
        const size_t budget = effectiveMetalHdrBudget(ctx);
        const size_t maxBufLen = static_cast<size_t>([ctx.device maxBufferLength]);
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(dstStride));

        if (count * sizeof(RGB) * 2u + outputBytes > budget ||
            count * sizeof(RGB) > maxBufLen || outputBytes > maxBufLen) {
            const size_t bandBytes = std::min<size_t>(kHdrBandBytes, budget);
            const size_t rowCost = std::max(static_cast<size_t>(width) * sizeof(RGB), dstStride);
            const uint32_t maxBandRows = bandRowsForBudget(rowCost, bandBytes, height);
            id<MTLBuffer> hdrBuf = nil;
            id<MTLBuffer> sdrBuf = nil;
            id<MTLBuffer> outBuf = nil;
            id<MTLBuffer> errBuf = allocShared(ctx.device, 16u);
            if (!errBuf) {
                outcome = {false, false, HdrGpuBackend::Metal, "Metal display error buffer allocation failed"};
                return false;
            }
            const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
            for (uint32_t y0 = 0u; y0 < height; ) {
                checkProcessingCancellation();
                const uint32_t rows = std::min(maxBandRows, height - y0);
                const size_t bandPixels = static_cast<size_t>(rows) * width;
                const size_t bandOutBytes = static_cast<size_t>(rows - 1u) * dstStride + pixelRowBytes;
                @autoreleasepool {
                    if (!ensureMetalShared(ctx.device, hdrBuf, bandPixels * sizeof(RGB)) ||
                        !ensureMetalShared(ctx.device, sdrBuf, bandPixels * sizeof(RGB)) ||
                        !ensureMetalShared(ctx.device, outBuf, bandOutBytes)) {
                        outcome = {false, false, HdrGpuBackend::Metal, "Metal display band buffer exceeds device limit"};
                        return false;
                    }
                    std::memcpy(hdrBuf.contents, packedHdr + static_cast<size_t>(y0) * width, bandPixels * sizeof(RGB));
                    std::memcpy(sdrBuf.contents, packedSdr + static_cast<size_t>(y0) * width, bandPixels * sizeof(RGB));
                    std::memcpy(errBuf.contents, initFlags, sizeof(initFlags));
                    const MetalBandParams band{y0, 0u, rows, 0u};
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
                        return true;
                    }
                    const auto* srcBytes = static_cast<const uint8_t*>(outBuf.contents);
                    for (uint32_t ly = 0u; ly < rows; ++ly) {
                        std::memcpy(dst + static_cast<size_t>(y0 + ly) * dstStride,
                                    srcBytes + static_cast<size_t>(ly) * dstStride,
                                    pixelRowBytes);
                    }
                }
                y0 += rows;
            }
            outcome = {true, true, HdrGpuBackend::Metal, {}};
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
        const size_t budget = effectiveMetalHdrBudget(ctx);
        const size_t maxBufLen = static_cast<size_t>([ctx.device maxBufferLength]);
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(surfRow));
        const NSUInteger maxT = std::max<NSUInteger>(1u, ctx.displayTexturePipe.maxTotalThreadsPerThreadgroup);
        const NSUInteger tx = std::min<NSUInteger>(16u, maxT);
        const NSUInteger ty = std::max<NSUInteger>(1u, std::min<NSUInteger>(16u, maxT / tx));

        if (count * sizeof(RGB) * 2u > budget || count * sizeof(RGB) > maxBufLen) {
            const size_t bandBytes = std::min<size_t>(kHdrBandBytes, budget);
            const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(width) * sizeof(RGB), bandBytes, height);
            id<MTLBuffer> hdrBuf = nil;
            id<MTLBuffer> sdrBuf = nil;
            id<MTLBuffer> errBuf = allocShared(ctx.device, 16u);
            if (!errBuf) {
                outcome = {false, false, HdrGpuBackend::Metal, "Metal display surface error buffer allocation failed"};
                return false;
            }
            const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
            for (uint32_t y0 = 0u; y0 < height; ) {
                checkProcessingCancellation();
                const uint32_t rows = std::min(maxBandRows, height - y0);
                const size_t bandPixels = static_cast<size_t>(rows) * width;
                @autoreleasepool {
                    if (!ensureMetalShared(ctx.device, hdrBuf, bandPixels * sizeof(RGB)) ||
                        !ensureMetalShared(ctx.device, sdrBuf, bandPixels * sizeof(RGB))) {
                        outcome = {false, false, HdrGpuBackend::Metal, "Metal display surface band buffer exceeds device limit"};
                        return false;
                    }
                    std::memcpy(hdrBuf.contents, packedHdr + static_cast<size_t>(y0) * width, bandPixels * sizeof(RGB));
                    std::memcpy(sdrBuf.contents, packedSdr + static_cast<size_t>(y0) * width, bandPixels * sizeof(RGB));
                    std::memcpy(errBuf.contents, initFlags, sizeof(initFlags));
                    const MetalBandParams band{y0, 0u, rows, 0u};
                    id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
                    id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                    [enc setComputePipelineState:ctx.displayTexturePipe];
                    [enc setBuffer:hdrBuf offset:0 atIndex:0];
                    [enc setBuffer:sdrBuf offset:0 atIndex:1];
                    [enc setTexture:outTex atIndex:0];
                    [enc setBuffer:errBuf offset:0 atIndex:2];
                    [enc setBytes:&dp length:sizeof(dp) atIndex:3];
                    [enc setBytes:&band length:sizeof(band) atIndex:4];
                    [enc dispatchThreadgroups:MTLSizeMake((width + tx - 1u) / tx, (rows + ty - 1u) / ty, 1u)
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
                        return true;
                    }
                }
                y0 += rows;
            }
            outcome = {true, true, HdrGpuBackend::Metal, {}};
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
