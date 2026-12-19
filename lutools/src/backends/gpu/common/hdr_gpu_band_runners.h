#pragma once

#include "backends/gpu/common/hdr_gpu_bands.h"

namespace sony2fuji::hdr::detail {

// Shared stage drivers: own band iteration, cancellation polling, host slicing, and multi-stage
// buffer lifecycle so D3D11, GLES, and Metal supply only upload/dispatch/readback callbacks.

template <typename OnInvalid, typename DispatchBand>
inline bool runHdrBandedSpatial(
    const HdrBandPlan& plan,
    const RGB* input,
    uint32_t srcWidth,
    RGB* output,
    uint32_t dstWidth,
    OnInvalid&& onInvalid,
    DispatchBand&& dispatchBand) {
    if (!plan.valid) {
        onInvalid(plan.error ? plan.error : "Invalid HDR band plan");
        return false;
    }
    for (const HdrBandSlice& slice : plan.slices) {
        checkProcessingCancellation();
        const size_t srcPixels = static_cast<size_t>(slice.srcRows) * srcWidth;
        const size_t dstPixels = static_cast<size_t>(slice.dstRows) * dstWidth;
        const RGB* srcPtr = input + static_cast<size_t>(slice.srcY0) * srcWidth;
        RGB* dstPtr = output + static_cast<size_t>(slice.dstY0) * dstWidth;
        if (!dispatchBand(slice, srcPtr, srcPixels, dstPtr, dstPixels)) {
            return false;
        }
    }
    return true;
}

template <typename OnInvalid, typename DispatchBand>
inline bool runHdrBandedEdit(
    const ImageData& srcPlane,
    const HdrGpuRenderPlan& renderPlan,
    const HdrBandBudget& budget,
    RGB* dstPixels,
    float* outPeak,
    OnInvalid&& onInvalid,
    DispatchBand&& dispatchBand) {
    const uint32_t editW = static_cast<uint32_t>(renderPlan.editWidth);
    const uint32_t editH = static_cast<uint32_t>(renderPlan.editHeight);
    if (editW == 0u || editH == 0u) return true;

    const HdrBandPlan plan = planHdrLinearBands(editW, editW, editH, budget);
    if (!plan.valid) {
        onInvalid(plan.error ? plan.error : "Invalid HDR edit band plan");
        return false;
    }

    const bool hasIntGeom = renderPlan.editParams.meta[2] != 0u;
    std::vector<RGB> gatherBuf;
    float maxPeak = 1.0f;

    for (const HdrBandSlice& slice : plan.slices) {
        checkProcessingCancellation();
        const size_t bandPixels = static_cast<size_t>(slice.dstRows) * editW;
        const RGB* srcPtr = nullptr;
        if (hasIntGeom) {
            hdrGatherIntGeomBand(srcPlane, renderPlan.editParams, slice.dstY0, slice.dstRows, gatherBuf);
            srcPtr = gatherBuf.data();
        } else {
            srcPtr = srcPlane.pixels.data() + static_cast<size_t>(slice.srcY0) * editW;
        }
        HdrEditGpuParams ep = renderPlan.editParams;
        ep.dims[0] = editW;
        ep.dims[1] = slice.dstRows;
        ep.dims[2] = editW;
        ep.dims[3] = slice.dstRows;
        ep.meta[2] = 0u;

        RGB* dstPtr = dstPixels + static_cast<size_t>(slice.dstY0) * editW;
        float bandPeak = 1.0f;
        if (!dispatchBand(slice, ep, srcPtr, dstPtr, bandPixels, outPeak ? &bandPeak : nullptr)) {
            return false;
        }
        if (outPeak && std::isfinite(bandPeak)) {
            maxPeak = std::max(maxPeak, bandPeak);
        }
    }
    if (outPeak) *outPeak = maxPeak;
    return true;
}

template <typename OnInvalid, typename DispatchBand>
inline bool runHdrBandedAnalyze(
    const float* packedRgb,
    uint32_t width,
    uint32_t height,
    const HdrBandBudget& budget,
    float& outPeak,
    OnInvalid&& onInvalid,
    DispatchBand&& dispatchBand) {
    const HdrBandPlan plan = planHdrLinearBands(width, width, height, budget);
    if (!plan.valid) {
        onInvalid(plan.error ? plan.error : "Invalid HDR analyze band plan");
        return false;
    }
    float peak = 1.0f;
    for (const HdrBandSlice& slice : plan.slices) {
        checkProcessingCancellation();
        const size_t bandPixels = static_cast<size_t>(slice.dstRows) * width;
        const float* bandRgb = packedRgb + static_cast<size_t>(slice.srcY0) * width * 3u;
        float bandPeak = 1.0f;
        if (!dispatchBand(slice, bandRgb, bandPixels, bandPeak)) {
            return false;
        }
        peak = std::max(peak, bandPeak);
    }
    outPeak = peak;
    return true;
}

template <typename OnInvalid, typename DispatchBand>
inline bool runHdrBandedDisplay(
    const RGB* packedHdr,
    const RGB* packedSdr,
    uint32_t width,
    uint32_t height,
    uint8_t* dst,
    size_t dstStride,
    size_t pixelRowBytes,
    const HdrBandBudget& budget,
    OnInvalid&& onInvalid,
    DispatchBand&& dispatchBand) {
    const HdrBandPlan plan = planHdrDisplayBands(width, height, dstStride, pixelRowBytes, budget);
    if (!plan.valid) {
        onInvalid(plan.error ? plan.error : "Invalid HDR display band plan");
        return false;
    }
    std::vector<uint8_t> hostOut;
    for (const HdrBandSlice& slice : plan.slices) {
        checkProcessingCancellation();
        const size_t bandPixels = static_cast<size_t>(slice.dstRows) * width;
        const size_t bandOutBytes = static_cast<size_t>(slice.dstRows - 1u) * dstStride + pixelRowBytes;
        const RGB* hdrPtr = packedHdr + static_cast<size_t>(slice.srcY0) * width;
        const RGB* sdrPtr = packedSdr + static_cast<size_t>(slice.srcY0) * width;
        bool earlyStop = false;
        const uint8_t* bandOutPtr = nullptr;
        if (!dispatchBand(slice, hdrPtr, sdrPtr, bandPixels, bandOutBytes, hostOut, bandOutPtr, earlyStop)) {
            return false;
        }
        if (earlyStop) {
            return true;
        }
        const uint8_t* srcRows = bandOutPtr ? bandOutPtr : hostOut.data();
        for (uint32_t ly = 0u; ly < slice.dstRows; ++ly) {
            std::memcpy(dst + static_cast<size_t>(slice.dstY0 + ly) * dstStride,
                        srcRows + static_cast<size_t>(ly) * dstStride,
                        pixelRowBytes);
        }
    }
    return true;
}

template <typename OnInvalid, typename DispatchBand>
inline bool runHdrBandedDisplaySurface(
    const RGB* packedHdr,
    const RGB* packedSdr,
    uint32_t width,
    uint32_t height,
    const HdrBandBudget& budget,
    OnInvalid&& onInvalid,
    DispatchBand&& dispatchBand) {
    const HdrBandPlan plan = planHdrLinearBands(width, width, height, budget);
    if (!plan.valid) {
        onInvalid(plan.error ? plan.error : "Invalid HDR display surface band plan");
        return false;
    }
    for (const HdrBandSlice& slice : plan.slices) {
        checkProcessingCancellation();
        const size_t bandPixels = static_cast<size_t>(slice.dstRows) * width;
        const RGB* hdrPtr = packedHdr + static_cast<size_t>(slice.srcY0) * width;
        const RGB* sdrPtr = packedSdr + static_cast<size_t>(slice.srcY0) * width;
        bool earlyStop = false;
        if (!dispatchBand(slice, hdrPtr, sdrPtr, bandPixels, earlyStop)) {
            return false;
        }
        if (earlyStop) {
            return true;
        }
    }
    return true;
}

template <typename StageOps>
inline bool runHdrBandedPlanePipeline(
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    const HdrBandBudget& budget,
    float* outEditedHeadroom,
    ImageData& outPlane,
    StageOps&& ops) {
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * static_cast<uint64_t>(plan.outHeight);
    const bool doResampleH = plan.needsResize && (plan.outWidth != plan.geomWidth);
    const bool doResampleV = plan.needsResize && (plan.outHeight != plan.geomHeight);
    const bool needsLaterStages = plan.hasNonIntegerGeometry || doResampleH || doResampleV ||
        plan.hasDetail || plan.hasEffects || plan.hasOutputSharpening;
    const bool canReuseDst = reusableDstPlane && reusableDstPlane->pixels.size() == outCount;
    const bool editOnly = !needsLaterStages;

    ImageData curHost;
    float editPeak = 1.0f;
    if (editOnly && canReuseDst && plan.editParams.meta[2] == 0u) {
        reusableDstPlane->width = plan.editWidth;
        reusableDstPlane->height = plan.editHeight;
        if (!ops.edit(srcPlane, plan, reusableDstPlane->pixels.data(),
                outEditedHeadroom ? &editPeak : nullptr, budget)) {
            return false;
        }
        outPlane = std::move(*reusableDstPlane);
    } else {
        curHost = ImageData(plan.editWidth, plan.editHeight);
        if (!ops.edit(srcPlane, plan, curHost.pixels.data(),
                (outEditedHeadroom && editOnly) ? &editPeak : nullptr, budget)) {
            return false;
        }
        if (editOnly) {
            if (canReuseDst) {
                reusableDstPlane->width = plan.outWidth;
                reusableDstPlane->height = plan.outHeight;
                std::memcpy(reusableDstPlane->pixels.data(), curHost.pixels.data(),
                    static_cast<size_t>(outCount) * sizeof(RGB));
                outPlane = std::move(*reusableDstPlane);
            } else {
                outPlane = std::move(curHost);
            }
        }
    }

    if (needsLaterStages) {
        auto acquireTarget = [&](int w, int h, bool isFinal, ImageData& owned) -> RGB* {
            if (isFinal && canReuseDst) {
                reusableDstPlane->width = w;
                reusableDstPlane->height = h;
                return reusableDstPlane->pixels.data();
            }
            owned = ImageData(w, h);
            return owned.pixels.data();
        };
        auto finishStage = [&](bool isFinal, ImageData& owned) {
            if (isFinal) {
                outPlane = canReuseDst ? std::move(*reusableDstPlane) : std::move(owned);
                curHost = ImageData();
            } else {
                curHost = std::move(owned);
            }
        };

        if (plan.hasNonIntegerGeometry) {
            const bool isFinal = !doResampleH && !doResampleV && !plan.hasDetail &&
                !plan.hasEffects && !plan.hasOutputSharpening;
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.geomWidth, plan.geomHeight, isFinal, nextHost);
            if (!ops.geom(curHost.pixels.data(), dst, plan.geomParams, budget)) return false;
            finishStage(isFinal, nextHost);
        }
        if (doResampleH) {
            const bool isFinal = !doResampleV && !plan.hasDetail &&
                !plan.hasEffects && !plan.hasOutputSharpening;
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.outWidth, plan.geomHeight, isFinal, nextHost);
            if (!ops.resampleH(curHost.pixels.data(), dst, plan.resampleParams, budget)) return false;
            finishStage(isFinal, nextHost);
        }
        if (doResampleV) {
            const bool isFinal = !plan.hasDetail && !plan.hasEffects && !plan.hasOutputSharpening;
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.outWidth, plan.outHeight, isFinal, nextHost);
            if (!ops.resampleV(curHost.pixels.data(), dst, plan.resampleParams, budget)) return false;
            finishStage(isFinal, nextHost);
        }
        if (plan.hasDetail) {
            const bool isFinal = !plan.hasEffects && !plan.hasOutputSharpening;
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.outWidth, plan.outHeight, isFinal, nextHost);
            if (!ops.detail(curHost.pixels.data(), dst, plan.outWidth, plan.outHeight,
                    options.detail, nullptr, plan.peakLimit, budget)) {
                return false;
            }
            finishStage(isFinal, nextHost);
        }
        if (plan.hasEffects) {
            const bool isFinal = !plan.hasOutputSharpening;
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.outWidth, plan.outHeight, isFinal, nextHost);
            if (!ops.effects(curHost.pixels.data(), dst, plan.effectsParams, budget)) return false;
            finishStage(isFinal, nextHost);
        }
        if (plan.hasOutputSharpening) {
            ImageData nextHost;
            RGB* dst = acquireTarget(plan.outWidth, plan.outHeight, true, nextHost);
            if (!ops.outputSharpen(curHost.pixels.data(), dst, plan.outWidth, plan.outHeight,
                    plan.outputSharpenParams, budget)) {
                return false;
            }
            finishStage(true, nextHost);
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
                    throw std::overflow_error("HDR processing produced nonfinite output");
                }
                peak = std::max(peak, lum);
            }
            *outEditedHeadroom = peak;
        }
    }
    return true;
}

} // namespace sony2fuji::hdr::detail
