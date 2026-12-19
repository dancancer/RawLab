#if defined(__APPLE__)

#include "backends/gpu/metal/metal_hdr_internal.h"
#include "domain/hdr/hdr_look.h"
#include "domain/geometry/photo_geometry.h"
#include "base/processing_cancellation.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>

namespace sony2fuji::hdr::detail {
namespace {

bool prepareHdrLookLutBuffer(
    MetalHdrContext& ctx,
    const HDRRenderOptions& options,
    id<MTLBuffer> __strong& lutBuf,
    HdrGpuOutcome& outcome) {
    if (options.processingVersion >= kHdrProcessingLookVersion && options.look && options.lookStrength > 0.0f) {
        const auto lutTable = extractHdrLookTable(*options.look);
        lutBuf = allocShared(ctx.device, lutTable.size() * sizeof(RGB), lutTable.data());
        if (!lutBuf) {
            outcome = {false, false, HdrGpuBackend::Metal, "Metal HDR look LUT buffer allocation failed"};
            return false;
        }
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
        if (!prepareHdrLookLutBuffer(ctx, options, lutBuf, outcome)) {
            return false;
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
        if (!prepareHdrLookLutBuffer(ctx, options, lutBuf, outcome)) {
            return false;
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

uint64_t metalHdrBandedDispatchCount() noexcept {
    return sharedMetalContext().bandedDispatches.load(std::memory_order_relaxed);
}

} // namespace sony2fuji::hdr::detail

#endif // __APPLE__
