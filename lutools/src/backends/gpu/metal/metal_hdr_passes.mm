#if defined(__APPLE__)

#include "backends/gpu/metal/metal_hdr_internal.h"
#include "backends/gpu/common/metal_library_loader.h"
#include "backends/gpu/common/metal_texture_limits.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sony2fuji::hdr::detail {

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

namespace {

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
    const NSUInteger tpg = sony2fuji::clampMetalPow2Threads(ctx.editPipe, 256u);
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

bool runMetalPlaneBanded(
    MetalHdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    id<MTLBuffer> lutBuf,
    const HdrBandBudget& budget,
    float* outEditedHeadroom,
    ImageData& outPlane,
    std::string& outErr,
    int& outFailureKind,
    bool& outUnsupported) {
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

bool encodeMetalPlaneCorePasses(
    MetalHdrContext& ctx,
    const HdrGpuRenderPlan& plan,
    id<MTLBuffer> lutBuf,
    id<MTLBuffer> errBuf,
    id<MTLBuffer> peakBuf,
    id<MTLBuffer> dummyStops,
    NSUInteger editTpg,
    NSUInteger editGroups,
    size_t workBytes,
    id<MTLBuffer> __strong& bufA,
    id<MTLBuffer> __strong& bufB,
    id<MTLBuffer> bufC,
    std::string& outErr,
    int& outFailureKind) {
    const uint64_t geomCount = static_cast<uint64_t>(plan.geomWidth) * plan.geomHeight;
    const uint64_t resampHCount = static_cast<uint64_t>(plan.outWidth) * plan.geomHeight;
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * plan.outHeight;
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
    if (bufB.length < workBytes) bufB = bufC;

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
    return true;
}

bool encodeMetalPlanePostPasses(
    MetalHdrContext& ctx,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    id<MTLBuffer> dummyStops,
    id<MTLBuffer> __strong& bufA,
    id<MTLBuffer> bufB,
    id<MTLBuffer> bufC,
    std::string& outErr) {
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * plan.outHeight;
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
    return true;
}

bool finalizeMetalPlaneResult(
    const HdrGpuRenderPlan& plan,
    id<MTLBuffer> bufA,
    id<MTLBuffer> peakBuf,
    NSUInteger editGroups,
    ImageData* reusableDstPlane,
    float* outEditedHeadroom,
    ImageData& outPlane,
    std::string& outErr,
    int& outFailureKind) {
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * plan.outHeight;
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
    const NSUInteger editTpg = sony2fuji::clampMetalPow2Threads(ctx.editPipe, 256u);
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
        return runMetalPlaneBanded(ctx, srcPlane, reusableDstPlane, options, plan, lutBuf, budget,
                                   outEditedHeadroom, outPlane, outErr, outFailureKind, outUnsupported);
    }

    const bool needC = plan.hasNonIntegerGeometry || plan.needsResize || plan.hasDetail ||
        plan.hasEffects || plan.hasOutputSharpening;
    id<MTLBuffer> bufA = allocShared(ctx.device, static_cast<size_t>(srcCount) * sizeof(RGB), srcPlane.pixels.data());
    id<MTLBuffer> bufB = allocShared(ctx.device, workBytes);
    id<MTLBuffer> bufC = needC ? allocShared(ctx.device, workBytes) : nil;
    if (!bufA || !bufB || (needC && !bufC)) {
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

    if (!lutBuf) lutBuf = allocShared(ctx.device, 16u);
    id<MTLBuffer> dummyStops = allocShared(ctx.device, 16u);

    if (!encodeMetalPlaneCorePasses(ctx, plan, lutBuf, errBuf, peakBuf, dummyStops,
            editTpg, editGroups, workBytes, bufA, bufB, bufC, outErr, outFailureKind)) {
        return false;
    }
    if (!encodeMetalPlanePostPasses(ctx, options, plan, dummyStops, bufA, bufB, bufC, outErr)) {
        return false;
    }
    return finalizeMetalPlaneResult(plan, bufA, peakBuf, editGroups, reusableDstPlane,
                                    outEditedHeadroom, outPlane, outErr, outFailureKind);
}

} // namespace sony2fuji::hdr::detail

#endif // __APPLE__
