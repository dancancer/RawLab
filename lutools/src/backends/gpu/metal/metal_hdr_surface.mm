#if defined(__APPLE__)

#include "backends/gpu/metal/metal_hdr_internal.h"
#include "backends/gpu/common/metal_library_loader.h"
#include "backends/gpu/common/metal_texture_limits.h"

#if __has_include(<IOSurface/IOSurface.h>)
#import <IOSurface/IOSurface.h>
#elif __has_include(<IOSurface/IOSurfaceRef.h>)
#import <IOSurface/IOSurfaceRef.h>
#endif

#include <algorithm>
#include <cstring>
#include <vector>

namespace sony2fuji::hdr::detail {
namespace {

bool runMetalAnalyzeLuminanceBanded(
    MetalHdrContext& ctx,
    const float* packedRgb,
    uint32_t width,
    uint32_t height,
    const HdrDisplayGpuParams& dp,
    const HdrBandBudget& budget,
    NSUInteger tpg,
    LuminanceStatistics& outStats,
    HdrGpuOutcome& outcome) {
    id<MTLBuffer> binsBuf = allocShared(ctx.device, 258u * sizeof(uint32_t));
    if (!binsBuf) {
        outcome = {false, false, HdrGpuBackend::Metal, "Metal analyze bins allocation failed"};
        return false;
    }
    std::memset(binsBuf.contents, 0, 258u * sizeof(uint32_t));
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> peakBuf = nil;
    float peak = 1.0f;
    std::string err;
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

bool runMetalAnalyzeLuminanceFull(
    MetalHdrContext& ctx,
    const float* packedRgb,
    size_t count,
    const HdrDisplayGpuParams& dp,
    NSUInteger tpg,
    LuminanceStatistics& outStats,
    HdrGpuOutcome& outcome) {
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
    std::string err;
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

bool decodeDisplayErrors(id<MTLBuffer> errBuf, DisplayResult& outResult, HdrGpuOutcome& outcome) {
    const auto* e = static_cast<const uint32_t*>(errBuf.contents);
    if (e[0] == 0xFFFFFFFFu && e[1] == 0xFFFFFFFFu) {
        return false;
    }
    if (e[1] < e[0]) {
        outResult = DisplayResult::Unrepresentable;
        outcome = {true, true, HdrGpuBackend::Metal, "Half-float overflow"};
    } else {
        outResult = DisplayResult::NonFinite;
        outcome = {true, true, HdrGpuBackend::Metal, "Nonfinite HDR display input"};
    }
    return true;
}

bool runMetalMapDisplayBanded(
    MetalHdrContext& ctx,
    const RGB* packedHdr,
    const RGB* packedSdr,
    uint32_t width,
    uint32_t height,
    uint8_t* dst,
    size_t dstStride,
    size_t pixelRowBytes,
    const HdrDisplayGpuParams& dp,
    const HdrBandBudget& budget,
    DisplayResult& outResult,
    HdrGpuOutcome& outcome) {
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
    std::string err;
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
                if (decodeDisplayErrors(errBuf, outResult, outcome)) {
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

bool runMetalMapDisplayFull(
    MetalHdrContext& ctx,
    const RGB* packedHdr,
    const RGB* packedSdr,
    uint32_t width,
    uint32_t height,
    uint8_t* dst,
    size_t dstStride,
    size_t pixelRowBytes,
    size_t outputBytes,
    const HdrDisplayGpuParams& dp,
    DisplayResult& outResult,
    HdrGpuOutcome& outcome) {
    const size_t count = static_cast<size_t>(width) * height;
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
    std::string err;
    if (!waitCommandBuffer(cmd, err)) {
        outcome = {false, true, HdrGpuBackend::Metal, err};
        return false;
    }
    if (decodeDisplayErrors(errBuf, outResult, outcome)) {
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

bool resolveMetalDisplaySurfaceFormat(
    uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface,
    MTLPixelFormat& mtlFormat,
    size_t& expectedBpe,
    HdrGpuOutcome& outcome) {
    const bool bgra8 = (flags & kDisplayBgra8Srgb) != 0u;
    if (bgra8) {
        if (surface.pixelFormat == 3u) {
            mtlFormat = MTLPixelFormatBGRA8Unorm;
            expectedBpe = 4u;
            return true;
        }
        if (surface.pixelFormat == 1u) {
            mtlFormat = MTLPixelFormatRGBA8Unorm;
            expectedBpe = 4u;
            return true;
        }
        outcome = {false, false, HdrGpuBackend::Metal, "Unsupported 8-bit HDR display surface pixel format"};
        return false;
    }
    if (surface.pixelFormat == 2u) {
        mtlFormat = MTLPixelFormatRGBA16Float;
        expectedBpe = 8u;
        return true;
    }
    outcome = {false, false, HdrGpuBackend::Metal, "Unsupported float16 HDR display surface pixel format"};
    return false;
}

id<MTLTexture> wrapMetalDisplayIOSurface(
    MetalHdrContext& ctx,
    uint32_t width,
    uint32_t height,
    MTLPixelFormat mtlFormat,
    size_t expectedBpe,
    const sony2fuji::GpuSurfaceDesc& surface,
    size_t& outSurfRow,
    HdrGpuOutcome& outcome) {
    IOSurfaceRef ioSurface = static_cast<IOSurfaceRef>(surface.nativeHandle);
    const size_t surfW = IOSurfaceGetWidth(ioSurface);
    const size_t surfH = IOSurfaceGetHeight(ioSurface);
    const size_t surfBpe = IOSurfaceGetBytesPerElement(ioSurface);
    outSurfRow = IOSurfaceGetBytesPerRow(ioSurface);
    if (surfW < width || surfH < height || surfBpe != expectedBpe ||
        outSurfRow < static_cast<size_t>(width) * expectedBpe) {
        outcome = {false, false, HdrGpuBackend::Metal, "IOSurface layout does not match HDR display format"};
        return nil;
    }
    // 超限描述符会让 Metal 断言终止进程；报告不支持后调用方显示 SDR。
    if (!sony2fuji::gpu::metalTex2DFits(ctx.device, width, height)) {
        outcome = {false, false, HdrGpuBackend::Metal, "HDR display surface exceeds the Metal 2D texture size limit"};
        return nil;
    }
    MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:mtlFormat
                                                                                  width:width
                                                                                 height:height
                                                                              mipmapped:NO];
    desc.usage = MTLTextureUsageShaderWrite;
    id<MTLTexture> outTex = [ctx.device newTextureWithDescriptor:desc iosurface:ioSurface plane:0];
    if (!outTex) {
        outcome = {false, true, HdrGpuBackend::Metal, "Failed to wrap IOSurface as Metal texture"};
    }
    return outTex;
}

bool runMetalDisplaySurfaceBanded(
    MetalHdrContext& ctx,
    const RGB* packedHdr,
    const RGB* packedSdr,
    uint32_t width,
    uint32_t height,
    id<MTLTexture> outTex,
    const HdrDisplayGpuParams& dp,
    const HdrBandBudget& budget,
    NSUInteger tx,
    NSUInteger ty,
    DisplayResult& outResult,
    HdrGpuOutcome& outcome) {
    id<MTLBuffer> hdrBuf = nil;
    id<MTLBuffer> sdrBuf = nil;
    id<MTLBuffer> errBuf = allocShared(ctx.device, 16u);
    if (!errBuf) {
        outcome = {false, false, HdrGpuBackend::Metal, "Metal display surface error buffer allocation failed"};
        return false;
    }
    const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
    bool hitError = false;
    std::string err;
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
                if (decodeDisplayErrors(errBuf, outResult, outcome)) {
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

bool runMetalDisplaySurfaceFull(
    MetalHdrContext& ctx,
    const RGB* packedHdr,
    const RGB* packedSdr,
    uint32_t width,
    uint32_t height,
    id<MTLTexture> outTex,
    const HdrDisplayGpuParams& dp,
    NSUInteger tx,
    NSUInteger ty,
    DisplayResult& outResult,
    HdrGpuOutcome& outcome) {
    const size_t count = static_cast<size_t>(width) * height;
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
    std::string err;
    if (!waitCommandBuffer(cmd, err)) {
        outcome = {false, true, HdrGpuBackend::Metal, err};
        return false;
    }
    if (!decodeDisplayErrors(errBuf, outResult, outcome)) {
        outcome = {true, true, HdrGpuBackend::Metal, {}};
    }
    return true;
}

} // namespace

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
        const NSUInteger tpg = sony2fuji::clampMetalPow2Threads(ctx.analyzePipe, 256u);
        if (tpg == 0u) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal HDR analyze pipeline reported zero threadgroup capacity"};
            return false;
        }
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height), 1.0f, 1.0f, 0u, 0u);
        if (hdrShouldBandAnalyze(width, height, static_cast<size_t>(tpg), budget)) {
            return runMetalAnalyzeLuminanceBanded(ctx, packedRgb, width, height, dp, budget, tpg, outStats, outcome);
        }
        return runMetalAnalyzeLuminanceFull(ctx, packedRgb, count, dp, tpg, outStats, outcome);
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
            return runMetalMapDisplayBanded(
                ctx, packedHdr, packedSdr, width, height, dst, dstStride, pixelRowBytes,
                dp, budget, outResult, outcome);
        }
        return runMetalMapDisplayFull(
            ctx, packedHdr, packedSdr, width, height, dst, dstStride, pixelRowBytes, outputBytes,
            dp, outResult, outcome);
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
    MTLPixelFormat mtlFormat = MTLPixelFormatInvalid;
    size_t expectedBpe = 0;
    if (!resolveMetalDisplaySurfaceFormat(flags, surface, mtlFormat, expectedBpe, outcome)) {
        return false;
    }
    auto& ctx = sharedMetalContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Metal, err};
        return false;
    }
    @autoreleasepool {
        size_t surfRow = 0;
        id<MTLTexture> outTex = wrapMetalDisplayIOSurface(
            ctx, width, height, mtlFormat, expectedBpe, surface, surfRow, outcome);
        if (!outTex) return false;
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
            return runMetalDisplaySurfaceBanded(
                ctx, packedHdr, packedSdr, width, height, outTex, dp, budget, tx, ty, outResult, outcome);
        }
        return runMetalDisplaySurfaceFull(
            ctx, packedHdr, packedSdr, width, height, outTex, dp, tx, ty, outResult, outcome);
    }
}

} // namespace sony2fuji::hdr::detail

#endif // __APPLE__
