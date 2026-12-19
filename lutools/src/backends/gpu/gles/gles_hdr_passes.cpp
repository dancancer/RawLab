#if defined(SONY2FUJI_ENABLE_GLES)

#include "backends/gpu/gles/gles_hdr_internal.h"

namespace sony2fuji::hdr::detail {

GlesHdrPassUbo makeGeomUbo(const HdrGeomGpuParams& g) {
    GlesHdrPassUbo u{};
    std::memcpy(u.p0, g.dims, 16);
    std::memcpy(u.p1, g.xform, 16);
    std::memcpy(u.f0, g.crop, 16);
    std::memcpy(u.f1, g.coeffs, 16);
    std::memcpy(u.f2, g.canvas, 16);
    return u;
}

GlesHdrPassUbo makeResampleUbo(const HdrResampleGpuParams& r) {
    GlesHdrPassUbo u{};
    std::memcpy(u.p0, r.dims, 16);
    return u;
}

GlesHdrPassUbo makeDetailUbo(const HdrDetailGpuParams& d) {
    GlesHdrPassUbo u{};
    std::memcpy(u.p0, d.dims, 16);
    std::memcpy(u.f0, d.scalars, 16);
    std::memcpy(u.f1, d.extra, 16);
    return u;
}

GlesHdrPassUbo makeEffectsUbo(const HdrEffectsGpuParams& e) {
    GlesHdrPassUbo u{};
    std::memcpy(u.p0, e.dims, 16);
    std::memcpy(u.p1, e.flags, 16);
    std::memcpy(u.f0, e.vignette, 16);
    std::memcpy(u.f1, e.vignetteEx, 16);
    std::memcpy(u.f2, e.grain, 16);
    std::memcpy(u.f3, e.grainEx, 16);
    std::memcpy(u.f4, e.extra, 16);
    return u;
}

GlesHdrPassUbo makeDisplayUbo(const HdrDisplayGpuParams& d) {
    GlesHdrPassUbo u{};
    std::memcpy(u.p0, d.dims, 16);
    std::memcpy(u.p1, d.strides, 16);
    std::memcpy(u.f0, d.headroom, 16);
    return u;
}

bool checkHdrDisplayFlags(
    const uint32_t hostFlags[4], const RGB* packedHdr, const RGB* packedSdr,
    uint32_t width, uint32_t height, uint8_t* dst, size_t dstStride,
    float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, HdrGpuOutcome& outcome) {
    if (hostFlags[0] != 0u && hostFlags[1] != 0u) {
        std::vector<uint8_t> scratch;
        uint8_t* planeDst = dst;
        if (!planeDst) {
            scratch.resize(static_cast<size_t>(height) * dstStride);
            planeDst = scratch.data();
        }
        const DisplayPlanes cpuPlanes{
            reinterpret_cast<const float*>(packedHdr), static_cast<size_t>(width) * 3u,
            reinterpret_cast<const float*>(packedSdr), static_cast<size_t>(width) * 3u,
            planeDst, dstStride, width, height
        };
        outResult = mapDisplay(cpuPlanes, displayHeadroom, contentHeadroom, flags, GpuMode::Off);
        outcome = {true, true, HdrGpuBackend::Gles,
                   outResult == DisplayResult::Unrepresentable ? "Half-float overflow" : "Nonfinite HDR display input"};
        return true;
    }
    if (hostFlags[0] != 0u) {
        outResult = DisplayResult::NonFinite;
        outcome = {true, true, HdrGpuBackend::Gles, "Nonfinite HDR display input"};
        return true;
    }
    if (hostFlags[1] != 0u) {
        outResult = DisplayResult::Unrepresentable;
        outcome = {true, true, HdrGpuBackend::Gles, "Half-float overflow"};
        return true;
    }
    return false;
}

namespace {

void runGlesEditBanded(
    GlesHdrContext& ctx,
    const ImageData& srcPlane,
    const HdrGpuRenderPlan& plan,
    const GlesBuffer& lutBuf,
    RGB* dstPixels,
    float* outPeak,
    const HdrBandBudget& budget) {
    if (plan.editWidth <= 0 || plan.editHeight <= 0) return;

    const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
    GlesBuffer errBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(zeroFlags), zeroFlags);
    GlesBuffer bandSrc, bandDst, peakBuf;
    std::vector<float> hostPeaks;

    uploadUbo(ctx, ctx.uboCurve, 1u, &plan.curveParams, sizeof(plan.curveParams));

    runHdrBandedEdit(
        srcPlane, plan, budget, dstPixels, outPeak, throwGlesBandLimit,
        [&](const HdrBandSlice& slice, const HdrEditGpuParams& ep, const RGB* srcPtr,
            RGB* dstPtr, size_t bandPixels, float* bandPeakOut) {
            const size_t bandGroups = std::max<size_t>(1u, (bandPixels + 127u) / 128u);
            ensureGlesSsbo(ctx, bandSrc, bandPixels * sizeof(RGB), srcPtr);
            ensureGlesSsbo(ctx, bandDst, bandPixels * sizeof(RGB));
            ensureGlesSsbo(ctx, peakBuf, bandGroups * sizeof(float));

            uploadUbo(ctx, ctx.uboEdit, 0u, &ep, sizeof(ep));

            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2u, lutBuf.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, peakBuf.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, errBuf.id);
            dispatch1D(ctx, ctx.editProg, bandPixels, slice.dstY0, 0u, slice.dstRows);

            uint32_t hostFlags[4]{};
            readBuffer(errBuf.id, sizeof(hostFlags), hostFlags);
            if (hostFlags[0] != 0u) throw std::invalid_argument("Nonfinite HDR input");
            if (hostFlags[1] != 0u) throw std::overflow_error("HDR processing produced nonfinite output");

            readBuffer(bandDst.id, bandPixels * sizeof(RGB), dstPtr);
            if (bandPeakOut) {
                hostPeaks.resize(bandGroups);
                readBuffer(peakBuf.id, bandGroups * sizeof(float), hostPeaks.data());
                float localPeak = 1.0f;
                for (float v : hostPeaks) {
                    if (std::isfinite(v)) localPeak = std::max(localPeak, v);
                }
                *bandPeakOut = localPeak;
            }
            return true;
        });
}

void runGlesGeomBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrGeomGpuParams& gp,
    const HdrBandBudget& budget) {
    const uint32_t srcW = gp.dims[0], srcH = gp.dims[1], dstW = gp.dims[2], dstH = gp.dims[3];
    if (srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u) return;
    const auto passUbo = makeGeomUbo(gp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const HdrBandPlan plan = planHdrGeomBands(gp, budget);
    GlesBuffer bandSrc, bandDst;

    runHdrBandedSpatial(
        plan, input, srcW, output, dstW, throwGlesBandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), srcPtr);
            ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
            dispatch1D(ctx, ctx.geomProg, dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);

            readBuffer(bandDst.id, dstPixels * sizeof(RGB), dstPtr);
            return true;
        });
}

void runGlesResampleHBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    const HdrBandBudget& budget) {
    const uint32_t srcW = rp.dims[0], srcH = rp.dims[1], dstW = rp.dims[2];
    if (srcW == 0u || srcH == 0u || dstW == 0u) return;
    const auto passUbo = makeResampleUbo(rp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const HdrBandPlan plan = planHdrLinearBands(srcW, dstW, srcH, budget);
    GlesBuffer bandSrc, bandDst;

    runHdrBandedSpatial(
        plan, input, srcW, output, dstW, throwGlesBandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), srcPtr);
            ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
            dispatch1D(ctx, ctx.resampleHProg, dstPixels, 0u, 0u, slice.dstRows);

            readBuffer(bandDst.id, dstPixels * sizeof(RGB), dstPtr);
            return true;
        });
}

void runGlesResampleVBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    const HdrBandBudget& budget) {
    const uint32_t dstW = rp.dims[2], srcH = rp.dims[1], dstH = rp.dims[3];
    if (dstW == 0u || srcH == 0u || dstH == 0u) return;
    const auto passUbo = makeResampleUbo(rp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const HdrBandPlan plan = planHdrResampleVBands(dstW, srcH, dstH, budget);
    GlesBuffer bandSrc, bandDst;

    runHdrBandedSpatial(
        plan, input, dstW, output, dstW, throwGlesBandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), srcPtr);
            ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
            dispatch1D(ctx, ctx.resampleVProg, dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);

            readBuffer(bandDst.id, dstPixels * sizeof(RGB), dstPtr);
            return true;
        });
}

void runGlesEffectsBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrEffectsGpuParams& fx,
    const HdrBandBudget& budget) {
    const uint32_t w = fx.dims[0], h = fx.dims[1];
    if (w == 0u || h == 0u) return;
    const auto passUbo = makeEffectsUbo(fx);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const HdrBandPlan plan = planHdrLinearBands(w, w, h, budget);
    GlesBuffer bandSrc, bandDst;

    runHdrBandedSpatial(
        plan, input, w, output, w, throwGlesBandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), srcPtr);
            ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
            dispatch1D(ctx, ctx.effectsProg, dstPixels, slice.dstY0, 0u, slice.dstRows);

            readBuffer(bandDst.id, dstPixels * sizeof(RGB), dstPtr);
            return true;
        });
}

void runGlesPlanePipelineBanded(
    GlesHdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    const GlesBuffer& lutBuf,
    const HdrBandBudget& budget,
    float* outEditedHeadroom,
    ImageData& outPlane) {
    struct GlesBandedOps {
        GlesHdrContext& ctx_;
        const GlesBuffer& lutBuf_;
        bool edit(const ImageData& src, const HdrGpuRenderPlan& p, RGB* dst, float* peak, const HdrBandBudget& b) {
            runGlesEditBanded(ctx_, src, p, lutBuf_, dst, peak, b);
            return true;
        }
        bool geom(const RGB* src, RGB* dst, const HdrGeomGpuParams& gp, const HdrBandBudget& b) {
            runGlesGeomBanded(ctx_, src, dst, gp, b);
            return true;
        }
        bool resampleH(const RGB* src, RGB* dst, const HdrResampleGpuParams& rp, const HdrBandBudget& b) {
            runGlesResampleHBanded(ctx_, src, dst, rp, b);
            return true;
        }
        bool resampleV(const RGB* src, RGB* dst, const HdrResampleGpuParams& rp, const HdrBandBudget& b) {
            runGlesResampleVBanded(ctx_, src, dst, rp, b);
            return true;
        }
        bool detail(const RGB* src, RGB* dst, int w, int h, const HDRDetailOptions& d,
                    const float* veil, float peakLimit, const HdrBandBudget& b) {
            runGlesDetailBanded(ctx_, src, dst, w, h, d, veil, peakLimit, b);
            return true;
        }
        bool effects(const RGB* src, RGB* dst, const HdrEffectsGpuParams& fx, const HdrBandBudget& b) {
            runGlesEffectsBanded(ctx_, src, dst, fx, b);
            return true;
        }
        bool outputSharpen(const RGB* src, RGB* dst, int w, int h, const HdrDetailGpuParams& dp, const HdrBandBudget& b) {
            runGlesOutputSharpenBanded(ctx_, src, dst, w, h, dp, b);
            return true;
        }
    } ops{ctx, lutBuf};
    runHdrBandedPlanePipeline(
        srcPlane, reusableDstPlane, options, plan, budget, outEditedHeadroom, outPlane, ops);
}

} // namespace

void runGlesDetailBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit,
    const HdrBandBudget& budget) {
    if (width <= 0 || height <= 0) return;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const HdrDetailGpuParams dp = prepareHdrDetailParams(input, width, height, detail, precomputedVeil, peakLimit);
    const auto passUbo = makeDetailUbo(dp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const HdrBandPlan plan = planHdrHaloBands(w, h, hdrDetailHaloRows(detail, width, height), budget);
    GlesBuffer bandSrc, bandStops, bandDst;

    runHdrBandedSpatial(
        plan, input, w, output, w, throwGlesBandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), srcPtr);
            ensureGlesSsbo(ctx, bandStops, srcPixels * sizeof(float));
            ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, bandStops.id);
            dispatch1D(ctx, ctx.detailStopsProg, srcPixels, 0u, 0u, slice.srcRows);

            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3u, bandStops.id);
            dispatch1D(ctx, ctx.detailApplyProg, dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);

            readBuffer(bandDst.id, dstPixels * sizeof(RGB), dstPtr);
            return true;
        });
}

void runGlesOutputSharpenBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HdrDetailGpuParams& dp,
    const HdrBandBudget& budget) {
    if (width <= 0 || height <= 0) return;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const auto passUbo = makeDetailUbo(dp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const HdrBandPlan plan = planHdrHaloBands(w, h, 1u, budget);
    GlesBuffer bandSrc, bandDst;

    runHdrBandedSpatial(
        plan, input, w, output, w, throwGlesBandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), srcPtr);
            ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
            dispatch1D(ctx, ctx.outSharpenProg, dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);

            readBuffer(bandDst.id, dstPixels * sizeof(RGB), dstPtr);
            return true;
        });
}

void runGlesDetailPasses(
    GlesHdrContext& ctx,
    GlesBuffer*& bufA,
    GlesBuffer*& bufB,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit) {
    const uint64_t count = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (count == 0u) return;

    GlesBuffer stopsBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, static_cast<size_t>(count) * sizeof(float));

    float veil = precomputedVeil ? *precomputedVeil : 0.0f;
    HdrDetailGpuParams dp = buildHdrDetailGpuParams(width, height, detail, veil, peakLimit);

    if (!precomputedVeil && detail.dehaze != 0.0f) {
        const uint32_t step = std::max<uint32_t>(1u, (std::max(uint32_t(width), uint32_t(height)) + 127u) / 128u);
        const uint32_t sw = std::max<uint32_t>(1u, (uint32_t(width) + step - 1u) / step);
        const uint32_t sh = std::max<uint32_t>(1u, (uint32_t(height) + step - 1u) / step);
        const size_t gridCount = static_cast<size_t>(sw) * sh;
        GlesBuffer veilBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, gridCount * sizeof(float));
        const auto passUbo = makeDetailUbo(dp);
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufA->id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, veilBuf.id);
        dispatch1D(ctx, ctx.detailVeilProg, gridCount);
        std::vector<float> hostVeil(gridCount);
        readBuffer(veilBuf.id, gridCount * sizeof(float), hostVeil.data());
        veil = static_cast<float>(computeVeilFromFloats(hostVeil.data(), gridCount));
        dp.extra[0] = veil;
    }

    const auto passUbo = makeDetailUbo(dp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufA->id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, stopsBuf.id);
    dispatch1D(ctx, ctx.detailStopsProg, count);

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufA->id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bufB->id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3u, stopsBuf.id);
    dispatch1D(ctx, ctx.detailApplyProg, count);
    std::swap(bufA, bufB);
}

void runGlesPlanePipeline(
    GlesHdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    const GlesBuffer& lutBuf,
    float* outEditedHeadroom,
    ImageData& outPlane) {
    const uint64_t srcCount = static_cast<uint64_t>(srcPlane.width) * srcPlane.height;
    const uint64_t editCount = static_cast<uint64_t>(plan.editWidth) * plan.editHeight;
    const uint64_t geomCount = static_cast<uint64_t>(plan.geomWidth) * plan.geomHeight;
    const uint64_t resampHCount = static_cast<uint64_t>(plan.outWidth) * plan.geomHeight;
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * plan.outHeight;
    const size_t maxPixels = static_cast<size_t>(std::max({srcCount, editCount, geomCount, resampHCount, outCount, uint64_t(1)}));
    const size_t editGroups = std::max<size_t>(1u, static_cast<size_t>((editCount + 127u) / 128u));
    const bool doResampleH = plan.needsResize && (plan.outWidth != plan.geomWidth);
    const bool doResampleV = plan.needsResize && (plan.outHeight != plan.geomHeight);
    const bool needsLaterStages = plan.hasNonIntegerGeometry || doResampleH || doResampleV || plan.hasDetail ||
        plan.hasEffects || plan.hasOutputSharpening;
    const HdrBandBudget budget = effectiveGlesHdrBudget(ctx);

    if (hdrShouldBandPlanePipeline(plan, 128u, budget)) {
        runGlesPlanePipelineBanded(
            ctx, srcPlane, reusableDstPlane, options, plan, lutBuf, budget, outEditedHeadroom, outPlane);
        return;
    }

    GlesBuffer bufSrc = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, static_cast<size_t>(srcCount) * sizeof(RGB), srcPlane.pixels.data());
    GlesBuffer bufA = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, maxPixels * sizeof(RGB));
    GlesBuffer bufB = needsLaterStages
        ? allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, maxPixels * sizeof(RGB))
        : GlesBuffer{};
    GlesBuffer* cur = &bufA;
    GlesBuffer* nxt = &bufB;

    const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
    GlesBuffer errBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(zeroFlags), zeroFlags);
    GlesBuffer peakBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, editGroups * sizeof(float));

    uploadUbo(ctx, ctx.uboEdit, 0u, &plan.editParams, sizeof(plan.editParams));
    uploadUbo(ctx, ctx.uboCurve, 1u, &plan.curveParams, sizeof(plan.curveParams));

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufSrc.id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, cur->id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2u, lutBuf.id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, peakBuf.id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, errBuf.id);
    dispatch1D(ctx, ctx.editProg, editCount);

    uint32_t hostFlags[4]{};
    readBuffer(errBuf.id, sizeof(hostFlags), hostFlags);
    if (hostFlags[0] != 0u) throw std::invalid_argument("Nonfinite HDR input");
    if (hostFlags[1] != 0u) throw std::overflow_error("HDR processing produced nonfinite output");

    if (plan.hasNonIntegerGeometry) {
        const auto passUbo = makeGeomUbo(plan.geomParams);
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, cur->id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, nxt->id);
        dispatch1D(ctx, ctx.geomProg, geomCount);
        std::swap(cur, nxt);
    }

    if (plan.needsResize) {
        const auto passUbo = makeResampleUbo(plan.resampleParams);
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        if (plan.outWidth != plan.geomWidth) {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, cur->id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, nxt->id);
            dispatch1D(ctx, ctx.resampleHProg, resampHCount);
            std::swap(cur, nxt);
        }
        if (plan.outHeight != plan.geomHeight) {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, cur->id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, nxt->id);
            dispatch1D(ctx, ctx.resampleVProg, outCount);
            std::swap(cur, nxt);
        }
    }

    if (plan.hasDetail) {
        runGlesDetailPasses(
            ctx, cur, nxt, plan.outWidth, plan.outHeight, options.detail, nullptr, plan.peakLimit);
    }

    if (plan.hasEffects) {
        const auto passUbo = makeEffectsUbo(plan.effectsParams);
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, cur->id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, nxt->id);
        dispatch1D(ctx, ctx.effectsProg, outCount);
        std::swap(cur, nxt);
    }

    if (plan.hasOutputSharpening) {
        const auto passUbo = makeDetailUbo(plan.outputSharpenParams);
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, cur->id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, nxt->id);
        dispatch1D(ctx, ctx.outSharpenProg, outCount);
        std::swap(cur, nxt);
    }

    if (reusableDstPlane && reusableDstPlane->pixels.size() == outCount) {
        reusableDstPlane->width = plan.outWidth;
        reusableDstPlane->height = plan.outHeight;
        readBuffer(cur->id, static_cast<size_t>(outCount) * sizeof(RGB), reusableDstPlane->pixels.data());
        outPlane = std::move(*reusableDstPlane);
    } else {
        outPlane = ImageData(plan.outWidth, plan.outHeight);
        readBuffer(cur->id, static_cast<size_t>(outCount) * sizeof(RGB), outPlane.pixels.data());
    }

    if (outEditedHeadroom) {
        float peak = 1.0f;
        if (!plan.hasDetail && !plan.hasEffects && !plan.hasOutputSharpening &&
            !plan.hasNonIntegerGeometry && !plan.needsResize) {
            std::vector<float> hostPeaks(editGroups);
            readBuffer(peakBuf.id, editGroups * sizeof(float), hostPeaks.data());
            for (float v : hostPeaks) {
                if (std::isfinite(v)) peak = std::max(peak, v);
            }
        } else {
            for (const auto& p : outPlane.pixels) {
                const float lum = 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
                if (!std::isfinite(lum)) throw std::overflow_error("HDR processing produced nonfinite output");
                peak = std::max(peak, lum);
            }
        }
        *outEditedHeadroom = peak;
    }
}

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_GLES
