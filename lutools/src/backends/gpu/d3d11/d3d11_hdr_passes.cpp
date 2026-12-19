#if defined(SONY2FUJI_ENABLE_D3D11)

#include "backends/gpu/d3d11/d3d11_hdr_internal.h"
#include "backends/gpu/common/hdr_gpu_band_runners.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace sony2fuji::hdr::detail {

using Microsoft::WRL::ComPtr;

void runD3D11DetailBanded(
    D3D11HdrContext& ctx,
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
    ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &dp, 0, 0);

    const HdrBandPlan plan = planHdrHaloBands(w, h, hdrDetailHaloRows(detail, width, height), budget);
    D3D11Buffer bandSrc, bandStops, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, w, output, w, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * w);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * w);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandStops, maxSrcPixels, sizeof(float), true);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            {
                ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
                ID3D11UnorderedAccessView* uavs[4]{nullptr, bandStops.uav.Get(), nullptr, nullptr};
                ctx.context->CSSetShaderResources(0, 4, srvs);
                ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
                dispatchGrid2D(ctx, ctx.detailStopsShader.Get(), srcPixels, 0u, 0u, slice.srcRows);
            }
            {
                ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, bandStops.srv.Get(), nullptr};
                ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
                ctx.context->CSSetShaderResources(0, 4, srvs);
                ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
                dispatchGrid2D(ctx, ctx.detailApplyShader.Get(), dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);
            }
            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11OutputSharpenBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HdrDetailGpuParams& dp,
    const HdrBandBudget& budget) {
    if (width <= 0 || height <= 0) return;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &dp, 0, 0);

    const HdrBandPlan plan = planHdrHaloBands(w, h, 1u, budget);
    D3D11Buffer bandSrc, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, w, output, w, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * w);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * w);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.outSharpenShader.Get(), dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

namespace {

void runD3D11EditBanded(
    D3D11HdrContext& ctx,
    const ImageData& srcPlane,
    const HdrGpuRenderPlan& plan,
    D3D11Buffer& lutBuf,
    RGB* dstPixels,
    float* outPeak,
    const HdrBandBudget& budget) {
    if (plan.editWidth <= 0 || plan.editHeight <= 0) return;

    ctx.context->UpdateSubresource(ctx.cbCurve.Get(), 0, nullptr, &plan.curveParams, 0, 0);
    const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
    D3D11Buffer errBuf = allocStructured(ctx.device.Get(), 4u, sizeof(uint32_t), true, zeroFlags);
    D3D11Buffer bandSrc, bandDst, peakBuf;
    ComPtr<ID3D11Buffer> dstStaging, errStaging, peakStaging;
    size_t dstStagingBytes = 0, errStagingBytes = 0, peakStagingBytes = 0;
    std::vector<float> hostPeaks;

    runHdrBandedEdit(
        srcPlane, plan, budget, dstPixels, outPeak, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const HdrEditGpuParams& ep, const RGB* srcPtr,
            RGB* dstPtr, size_t bandPixels, float* bandPeakOut) {
            const size_t bandGroups = std::max<size_t>(1u, (bandPixels + 255u) / 256u);

            ensureStructured(ctx.device.Get(), bandSrc, bandPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, bandPixels, sizeof(RGB), true);
            ensureStructured(ctx.device.Get(), peakBuf, bandGroups, sizeof(float), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, bandPixels * sizeof(RGB));
            ctx.context->UpdateSubresource(ctx.cbEdit.Get(), 0, nullptr, &ep, 0, 0);

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), lutBuf.srv.Get(), nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), peakBuf.uav.Get(), errBuf.uav.Get(), nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.editShader.Get(), bandPixels, slice.dstY0, 0u, slice.dstRows);

            uint32_t hostFlags[4]{};
            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), errBuf.buf.Get(),
                sizeof(hostFlags), hostFlags, errStaging, errStagingBytes);
            if (hostFlags[0] != 0u) throw std::invalid_argument("Nonfinite HDR input");
            if (hostFlags[1] != 0u) throw std::overflow_error("HDR processing produced nonfinite output");

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                bandPixels * sizeof(RGB), dstPtr, dstStaging, dstStagingBytes);

            if (bandPeakOut) {
                hostPeaks.resize(bandGroups);
                readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), peakBuf.buf.Get(),
                    bandGroups * sizeof(float), hostPeaks.data(), peakStaging, peakStagingBytes);
                float localPeak = 1.0f;
                for (float v : hostPeaks) {
                    if (std::isfinite(v)) localPeak = std::max(localPeak, v);
                }
                *bandPeakOut = localPeak;
            }
            return true;
        });
}

void runD3D11GeomBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrGeomGpuParams& gp,
    const HdrBandBudget& budget) {
    const uint32_t srcW = gp.dims[0];
    const uint32_t srcH = gp.dims[1];
    const uint32_t dstW = gp.dims[2];
    const uint32_t dstH = gp.dims[3];
    if (srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u) return;

    ctx.context->UpdateSubresource(ctx.cbGeom.Get(), 0, nullptr, &gp, 0, 0);
    const HdrBandPlan plan = planHdrGeomBands(gp, budget);
    D3D11Buffer bandSrc, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, srcW, output, dstW, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * srcW);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * dstW);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.geomShader.Get(), dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11ResampleHBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    const HdrBandBudget& budget) {
    const uint32_t srcW = rp.dims[0];
    const uint32_t srcH = rp.dims[1];
    const uint32_t dstW = rp.dims[2];
    if (srcW == 0u || srcH == 0u || dstW == 0u) return;

    ctx.context->UpdateSubresource(ctx.cbResample.Get(), 0, nullptr, &rp, 0, 0);
    const HdrBandPlan plan = planHdrLinearBands(srcW, dstW, srcH, budget);
    D3D11Buffer bandSrc, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, srcW, output, dstW, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * srcW);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * dstW);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.resampleHShader.Get(), dstPixels, 0u, 0u, slice.dstRows);

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11ResampleVBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    const HdrBandBudget& budget) {
    const uint32_t dstW = rp.dims[2];
    const uint32_t srcH = rp.dims[1];
    const uint32_t dstH = rp.dims[3];
    if (dstW == 0u || srcH == 0u || dstH == 0u) return;

    ctx.context->UpdateSubresource(ctx.cbResample.Get(), 0, nullptr, &rp, 0, 0);
    const HdrBandPlan plan = planHdrResampleVBands(dstW, srcH, dstH, budget);
    D3D11Buffer bandSrc, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, dstW, output, dstW, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * dstW);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * dstW);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.resampleVShader.Get(), dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11EffectsBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrEffectsGpuParams& ep,
    const HdrBandBudget& budget) {
    const uint32_t w = ep.dims[0];
    const uint32_t h = ep.dims[1];
    if (w == 0u || h == 0u) return;

    ctx.context->UpdateSubresource(ctx.cbEffects.Get(), 0, nullptr, &ep, 0, 0);
    const HdrBandPlan plan = planHdrLinearBands(w, w, h, budget);
    D3D11Buffer bandSrc, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, w, output, w, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * w);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * w);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.effectsShader.Get(), dstPixels, slice.dstY0, 0u, slice.dstRows);

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11PlanePipelineBanded(
    D3D11HdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    D3D11Buffer& lutBuf,
    const HdrBandBudget& budget,
    float* outEditedHeadroom,
    ImageData& outPlane) {
    struct D3D11BandedOps {
        D3D11HdrContext& ctx_;
        D3D11Buffer& lutBuf_;
        bool edit(const ImageData& src, const HdrGpuRenderPlan& p, RGB* dst, float* peak, const HdrBandBudget& b) {
            runD3D11EditBanded(ctx_, src, p, lutBuf_, dst, peak, b);
            ctx_.context->Flush();  // Drain deferred buffer destruction before the next stage allocates.
            return true;
        }
        bool geom(const RGB* src, RGB* dst, const HdrGeomGpuParams& gp, const HdrBandBudget& b) {
            runD3D11GeomBanded(ctx_, src, dst, gp, b);
            ctx_.context->Flush();
            return true;
        }
        bool resampleH(const RGB* src, RGB* dst, const HdrResampleGpuParams& rp, const HdrBandBudget& b) {
            runD3D11ResampleHBanded(ctx_, src, dst, rp, b);
            ctx_.context->Flush();
            return true;
        }
        bool resampleV(const RGB* src, RGB* dst, const HdrResampleGpuParams& rp, const HdrBandBudget& b) {
            runD3D11ResampleVBanded(ctx_, src, dst, rp, b);
            ctx_.context->Flush();
            return true;
        }
        bool detail(const RGB* src, RGB* dst, int w, int h, const HDRDetailOptions& d,
                    const float* veil, float peakLimit, const HdrBandBudget& b) {
            runD3D11DetailBanded(ctx_, src, dst, w, h, d, veil, peakLimit, b);
            ctx_.context->Flush();
            return true;
        }
        bool effects(const RGB* src, RGB* dst, const HdrEffectsGpuParams& fx, const HdrBandBudget& b) {
            runD3D11EffectsBanded(ctx_, src, dst, fx, b);
            ctx_.context->Flush();
            return true;
        }
        bool outputSharpen(const RGB* src, RGB* dst, int w, int h, const HdrDetailGpuParams& dp, const HdrBandBudget& b) {
            runD3D11OutputSharpenBanded(ctx_, src, dst, w, h, dp, b);
            ctx_.context->Flush();
            return true;
        }
    } ops{ctx, lutBuf};
    runHdrBandedPlanePipeline(
        srcPlane, reusableDstPlane, options, plan, budget, outEditedHeadroom, outPlane, ops);
    ctx.context->Flush();
}

void runD3D11PlaneLaterStagesResident(
    D3D11HdrContext& ctx,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    D3D11Buffer*& cur,
    D3D11Buffer*& nxt) {
    const uint64_t geomCount = static_cast<uint64_t>(plan.geomWidth) * plan.geomHeight;
    const uint64_t resampHCount = static_cast<uint64_t>(plan.outWidth) * plan.geomHeight;
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * plan.outHeight;

    if (plan.hasNonIntegerGeometry) {
        ctx.context->UpdateSubresource(ctx.cbGeom.Get(), 0, nullptr, &plan.geomParams, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{cur->srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nxt->uav.Get(), nullptr, nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.geomShader.Get(), geomCount);
        std::swap(cur, nxt);
    }

    if (plan.needsResize) {
        ctx.context->UpdateSubresource(ctx.cbResample.Get(), 0, nullptr, &plan.resampleParams, 0, 0);
        if (plan.outWidth != plan.geomWidth) {
            ID3D11ShaderResourceView* srvs[4]{cur->srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{nxt->uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.resampleHShader.Get(), resampHCount);
            std::swap(cur, nxt);
        }
        if (plan.outHeight != plan.geomHeight) {
            ID3D11ShaderResourceView* srvs[4]{cur->srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{nxt->uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.resampleVShader.Get(), outCount);
            std::swap(cur, nxt);
        }
    }

    if (plan.hasDetail) {
        runD3D11DetailPasses(
            ctx, cur, nxt, plan.outWidth, plan.outHeight, options.detail, nullptr, plan.peakLimit);
    }

    if (plan.hasEffects) {
        ctx.context->UpdateSubresource(ctx.cbEffects.Get(), 0, nullptr, &plan.effectsParams, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{cur->srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nxt->uav.Get(), nullptr, nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.effectsShader.Get(), outCount);
        std::swap(cur, nxt);
    }

    if (plan.hasOutputSharpening) {
        ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &plan.outputSharpenParams, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{cur->srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nxt->uav.Get(), nullptr, nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.outSharpenShader.Get(), outCount);
        std::swap(cur, nxt);
    }
}

void runD3D11PlanePipelineResident(
    D3D11HdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    D3D11Buffer& lutBuf,
    float* outEditedHeadroom,
    ImageData& outPlane) {
    const uint64_t srcCount = static_cast<uint64_t>(srcPlane.width) * srcPlane.height;
    const uint64_t editCount = static_cast<uint64_t>(plan.editWidth) * plan.editHeight;
    const uint64_t geomCount = static_cast<uint64_t>(plan.geomWidth) * plan.geomHeight;
    const uint64_t resampHCount = static_cast<uint64_t>(plan.outWidth) * plan.geomHeight;
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * plan.outHeight;
    const size_t maxPixels = static_cast<size_t>(std::max({srcCount, editCount, geomCount, resampHCount, outCount, uint64_t(1)}));
    const bool doResampleH = plan.needsResize && (plan.outWidth != plan.geomWidth);
    const bool doResampleV = plan.needsResize && (plan.outHeight != plan.geomHeight);
    const bool needsLaterStages = plan.hasNonIntegerGeometry || doResampleH || doResampleV || plan.hasDetail ||
        plan.hasEffects || plan.hasOutputSharpening;

    D3D11Buffer bufSrc = allocStructured(ctx.device.Get(), static_cast<size_t>(srcCount), sizeof(RGB), false, srcPlane.pixels.data());
    D3D11Buffer bufA = allocStructured(ctx.device.Get(), maxPixels, sizeof(RGB), true);
    D3D11Buffer bufB;
    D3D11Buffer* cur = &bufA;
    D3D11Buffer* nxt = &bufB;

    const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
    D3D11Buffer errBuf = allocStructured(ctx.device.Get(), 4u, sizeof(uint32_t), true, zeroFlags);
    const size_t editGroups = std::max<size_t>(1u, static_cast<size_t>((editCount + 255u) / 256u));
    D3D11Buffer peakBuf = allocStructured(ctx.device.Get(), editGroups, sizeof(float), true);

    ctx.context->UpdateSubresource(ctx.cbEdit.Get(), 0, nullptr, &plan.editParams, 0, 0);
    ctx.context->UpdateSubresource(ctx.cbCurve.Get(), 0, nullptr, &plan.curveParams, 0, 0);

    {
        ID3D11ShaderResourceView* srvs[4]{bufSrc.srv.Get(), lutBuf.srv.Get(), nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{cur->uav.Get(), peakBuf.uav.Get(), errBuf.uav.Get(), nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.editShader.Get(), editCount);
    }

    uint32_t hostFlags[4]{};
    readbackBuffer(ctx.device.Get(), ctx.context.Get(), errBuf.buf.Get(), sizeof(hostFlags), hostFlags);
    bufSrc = {};
    errBuf = {};
    if (hostFlags[0] != 0u) throw std::invalid_argument("Nonfinite HDR input");
    if (hostFlags[1] != 0u) throw std::overflow_error("HDR processing produced nonfinite output");

    if (needsLaterStages) {
        bufB = allocStructured(ctx.device.Get(), maxPixels, sizeof(RGB), true);
        peakBuf = {};
        runD3D11PlaneLaterStagesResident(ctx, options, plan, cur, nxt);
    }

    *nxt = {};

    if (reusableDstPlane && reusableDstPlane->pixels.size() == outCount) {
        reusableDstPlane->width = plan.outWidth;
        reusableDstPlane->height = plan.outHeight;
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), cur->buf.Get(),
            static_cast<size_t>(outCount) * sizeof(RGB), reusableDstPlane->pixels.data());
        outPlane = std::move(*reusableDstPlane);
    } else {
        outPlane = ImageData(plan.outWidth, plan.outHeight);
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), cur->buf.Get(),
            static_cast<size_t>(outCount) * sizeof(RGB), outPlane.pixels.data());
    }
    *cur = {};

    if (outEditedHeadroom) {
        float peak = 1.0f;
        if (!needsLaterStages) {
            std::vector<float> hostPeaks(editGroups);
            readbackBuffer(ctx.device.Get(), ctx.context.Get(), peakBuf.buf.Get(),
                editGroups * sizeof(float), hostPeaks.data());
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
    peakBuf = {};
    ctx.context->Flush();
}

} // namespace

void runD3D11DetailPasses(
    D3D11HdrContext& ctx,
    D3D11Buffer*& bufA,
    D3D11Buffer*& bufB,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit) {
    const uint64_t count = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (count == 0u) return;

    D3D11Buffer stopsBuf = allocStructured(ctx.device.Get(), static_cast<size_t>(count), sizeof(float), true);

    float veil = precomputedVeil ? *precomputedVeil : 0.0f;
    HdrDetailGpuParams dp = buildHdrDetailGpuParams(width, height, detail, veil, peakLimit);

    if (!precomputedVeil && detail.dehaze != 0.0f) {
        const uint32_t step = std::max<uint32_t>(1u, (std::max(uint32_t(width), uint32_t(height)) + 127u) / 128u);
        const uint32_t sw = std::max<uint32_t>(1u, (uint32_t(width) + step - 1u) / step);
        const uint32_t sh = std::max<uint32_t>(1u, (uint32_t(height) + step - 1u) / step);
        const size_t gridCount = static_cast<size_t>(sw) * sh;
        D3D11Buffer veilBuf = allocStructured(ctx.device.Get(), gridCount, sizeof(float), true);
        ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &dp, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{bufA->srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nullptr, veilBuf.uav.Get(), nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.detailVeilShader.Get(), gridCount);
        std::vector<float> hostVeil(gridCount);
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), veilBuf.buf.Get(), gridCount * sizeof(float), hostVeil.data());
        veil = static_cast<float>(computeVeilFromFloats(hostVeil.data(), gridCount));
        dp.extra[0] = veil;
    }

    ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &dp, 0, 0);
    {
        ID3D11ShaderResourceView* srvs[4]{bufA->srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nullptr, stopsBuf.uav.Get(), nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.detailStopsShader.Get(), count);
    }
    {
        ID3D11ShaderResourceView* srvs[4]{bufA->srv.Get(), nullptr, stopsBuf.srv.Get(), nullptr};
        ID3D11UnorderedAccessView* uavs[4]{bufB->uav.Get(), nullptr, nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.detailApplyShader.Get(), count);
    }
    std::swap(bufA, bufB);
}

void runD3D11PlanePipeline(
    D3D11HdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    D3D11Buffer& lutBuf,
    float* outEditedHeadroom,
    ImageData& outPlane) {
    const uint32_t detailHalo = plan.hasDetail ? hdrDetailHaloRows(options.detail, plan.outWidth, plan.outHeight) : 0u;
    const HdrAdmission admission = admitHdrFootprint(ctx, [&](const HdrBandBudget& bands) {
        return hdrPlanePipelineFootprint(plan, 256u, detailHalo, bands);
    });
    if (admission.banded()) {
        runD3D11PlanePipelineBanded(
            ctx, srcPlane, reusableDstPlane, options, plan, lutBuf, admission.bands, outEditedHeadroom, outPlane);
        return;
    }
    runD3D11PlanePipelineResident(
        ctx, srcPlane, reusableDstPlane, options, plan, lutBuf, outEditedHeadroom, outPlane);
}

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_D3D11
