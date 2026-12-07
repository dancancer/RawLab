#if defined(__APPLE__)

#include "gpu/hdr_gpu.h"
#include "gpu/metal_hdr_shader.h"
#include "gpu/metal_library_loader.h"
#include "gpu/device_retry.h"
#include "core/hdr_look.h"
#include "core/photo_geometry.h"
#include "core/processing_cancellation.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#if __has_include(<IOSurface/IOSurface.h>)
#import <IOSurface/IOSurface.h>
#elif __has_include(<IOSurface/IOSurfaceRef.h>)
#import <IOSurface/IOSurfaceRef.h>
#endif

#include <algorithm>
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

bool waitCommandBuffer(id<MTLCommandBuffer> cmd, std::string& outErr) {
    [cmd commit];
    [cmd waitUntilCompleted];
    if (cmd.status == MTLCommandBufferStatusError) {
        outErr = cmd.error ? cmd.error.localizedDescription.UTF8String : "Metal command buffer failed";
        return false;
    }
    return true;
}

double computeVeilFromFloats(const float* data, size_t count) {
    if (!data || count == 0u) return 0.0;
    std::vector<double> samples(data, data + count);
    const size_t idx = (samples.size() - 1u) / 10u;
    std::nth_element(samples.begin(), samples.begin() + idx, samples.end());
    return samples[idx];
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

    [enc setBuffer:bufA offset:0 atIndex:0];
    [enc setBuffer:stopsBuf offset:0 atIndex:1];
    [enc setBytes:&dp length:sizeof(dp) atIndex:2];
    dispatch1D(enc, ctx.detailStopsPipe, count, 256u);

    [enc setBuffer:bufA offset:0 atIndex:0];
    [enc setBuffer:bufB offset:0 atIndex:1];
    [enc setBuffer:stopsBuf offset:0 atIndex:2];
    [enc setBytes:&dp length:sizeof(dp) atIndex:3];
    dispatch1D(enc, ctx.detailApplyPipe, count, 256u);
    [enc endEncoding];

    if (!waitCommandBuffer(cmd, outErr)) return false;
    std::swap(bufA, bufB);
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

        [enc setBuffer:bufA offset:0 atIndex:0];
        [enc setBuffer:bufB offset:0 atIndex:1];
        [enc setBuffer:lutBuf offset:0 atIndex:2];
        [enc setBytes:&plan.editParams length:sizeof(plan.editParams) atIndex:3];
        [enc setBytes:&plan.curveParams length:sizeof(plan.curveParams) atIndex:4];
        [enc setBuffer:errBuf offset:0 atIndex:5];
        [enc setBuffer:peakBuf offset:0 atIndex:6];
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
                dispatch1D(enc, ctx.resampleHPipe, resampHCount, 256u);
                bufA = dstBuf;
            }
            if (plan.outHeight != plan.geomHeight) {
                id<MTLBuffer> dstBuf = (bufA == bufC) ? bufB : bufC;
                [enc setBuffer:bufA offset:0 atIndex:0];
                [enc setBuffer:dstBuf offset:0 atIndex:1];
                [enc setBytes:&plan.resampleParams length:sizeof(plan.resampleParams) atIndex:2];
                [enc setBuffer:dummyStops offset:0 atIndex:3];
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
        if (plan.hasEffects) {
            id<MTLBuffer> dstBuf = (bufA == bufC) ? bufB : bufC;
            [enc setBuffer:bufA offset:0 atIndex:0];
            [enc setBuffer:dstBuf offset:0 atIndex:1];
            [enc setBytes:&plan.effectsParams length:sizeof(plan.effectsParams) atIndex:2];
            dispatch1D(enc, ctx.effectsPipe, outCount, 256u);
            bufA = dstBuf;
        }
        if (plan.hasOutputSharpening) {
            id<MTLBuffer> dstBuf = (bufA == bufC) ? bufB : bufC;
            [enc setBuffer:bufA offset:0 atIndex:0];
            [enc setBuffer:dstBuf offset:0 atIndex:1];
            [enc setBytes:&plan.outputSharpenParams length:sizeof(plan.outputSharpenParams) atIndex:2];
            [enc setBuffer:dummyStops offset:0 atIndex:3];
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
        id<MTLBuffer> bufA = allocShared(ctx.device, bytes, input);
        id<MTLBuffer> bufB = allocShared(ctx.device, bytes);
        if (!bufA || !bufB) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal detail buffer exceeds device limit"};
            return false;
        }
        id<MTLBuffer> stopsBuf = nil;
        const float veil = static_cast<float>(plan.veil);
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
        id<MTLBuffer> bufA = allocShared(ctx.device, bytes, input);
        id<MTLBuffer> bufB = allocShared(ctx.device, bytes);
        id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);
        if (!bufA || !bufB || !dummyStops) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal output sharpen buffer exceeds device limit"};
            return false;
        }
        const HdrDetailGpuParams dp = buildHdrOutputSharpenGpuParams(width, height, level, static_cast<float>(peak));
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setBuffer:bufA offset:0 atIndex:0];
        [enc setBuffer:bufB offset:0 atIndex:1];
        [enc setBytes:&dp length:sizeof(dp) atIndex:2];
        [enc setBuffer:dummyStops offset:0 atIndex:3];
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
        id<MTLBuffer> srcBuf = allocShared(ctx.device, count * sizeof(RGB), packedRgb);
        id<MTLBuffer> binsBuf = allocShared(ctx.device, 258u * sizeof(uint32_t));
        const NSUInteger tpg = clampMetalPow2Threads(ctx.analyzePipe, 256u);
        if (tpg == 0u) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal HDR analyze pipeline reported zero threadgroup capacity"};
            return false;
        }
        const NSUInteger groups = std::max<NSUInteger>(1u, static_cast<NSUInteger>((count + tpg - 1u) / tpg));
        id<MTLBuffer> peakBuf = allocShared(ctx.device, static_cast<size_t>(groups) * sizeof(float));
        if (!srcBuf || !binsBuf || !peakBuf) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal analyze buffer exceeds device limit"};
            return false;
        }
        std::memset(binsBuf.contents, 0, 258u * sizeof(uint32_t));
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height), 1.0f, 1.0f, 0u, 0u);
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setBuffer:srcBuf offset:0 atIndex:0];
        [enc setBuffer:binsBuf offset:0 atIndex:1];
        [enc setBuffer:peakBuf offset:0 atIndex:2];
        [enc setBytes:&dp length:sizeof(dp) atIndex:3];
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
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(dstStride));
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setBuffer:hdrBuf offset:0 atIndex:0];
        [enc setBuffer:sdrBuf offset:0 atIndex:1];
        [enc setBuffer:outBuf offset:0 atIndex:2];
        [enc setBuffer:errBuf offset:0 atIndex:3];
        [enc setBytes:&dp length:sizeof(dp) atIndex:4];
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
        id<MTLBuffer> hdrBuf = allocShared(ctx.device, count * sizeof(RGB), packedHdr);
        id<MTLBuffer> sdrBuf = allocShared(ctx.device, count * sizeof(RGB), packedSdr);
        id<MTLBuffer> errBuf = allocShared(ctx.device, 16u);
        if (!hdrBuf || !sdrBuf || !errBuf) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal display buffer exceeds device limit"};
            return false;
        }
        const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
        std::memcpy(errBuf.contents, initFlags, sizeof(initFlags));
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(surfRow));
        id<MTLCommandBuffer> cmd = [ctx.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setComputePipelineState:ctx.displayTexturePipe];
        [enc setBuffer:hdrBuf offset:0 atIndex:0];
        [enc setBuffer:sdrBuf offset:0 atIndex:1];
        [enc setTexture:outTex atIndex:0];
        [enc setBuffer:errBuf offset:0 atIndex:2];
        [enc setBytes:&dp length:sizeof(dp) atIndex:3];
        const NSUInteger maxT = std::max<NSUInteger>(1u, ctx.displayTexturePipe.maxTotalThreadsPerThreadgroup);
        const NSUInteger tx = std::min<NSUInteger>(16u, maxT);
        const NSUInteger ty = std::max<NSUInteger>(1u, std::min<NSUInteger>(16u, maxT / tx));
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

} // namespace sony2fuji::hdr::detail

#endif // __APPLE__
