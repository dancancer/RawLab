#if defined(__APPLE__)

#include "backends/gpu/metal/metal_photo_internal.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/metal_library_loader.h"
#include "backends/gpu/common/metal_texture_limits.h"
#include "domain/gpu_plan/chroma_guided_strips.h"
#include "domain/effects/chroma_denoise.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace sony2fuji::metal_photo {
namespace {

struct ChromaBuffers {
    id<MTLBuffer> lab = nil;
    id<MTLBuffer> ab = nil;
    id<MTLBuffer> delta = nil;
    id<MTLBuffer> cand = nil;
    id<MTLBuffer> tmp2 = nil;
    id<MTLBuffer> tmp3 = nil;
    id<MTLBuffer> scA = nil;
    id<MTLBuffer> scB = nil;
    id<MTLBuffer> guidedA = nil;
    id<MTLBuffer> guidedB = nil;
    id<MTLBuffer> patchWork = nil;
    id<MTLBuffer> tileNoise = nil;
    id<MTLBuffer> profile = nil;
};

bool allocateChromaBuffers(
    PhotoRenderState& state,
    uint32_t cw,
    uint32_t ch,
    uint32_t pCount,
    size_t guidedBufBytes,
    ChromaBuffers& out
) {
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    const size_t abBytes = state.processingCount * sizeof(float) * 2u;
    const size_t scBytes = state.processingCount * sizeof(float);
    const size_t patchWorkBytes = static_cast<size_t>(pCount) * 4096u * 9u * sizeof(float);
    const size_t tileNoiseBytes = static_cast<size_t>(pCount) * sizeof(ChromaTileNoiseGpu);
    const size_t profileBytes = sizeof(ChromaNoiseProfileGpu);

    auto getBuf = [&](__strong id<MTLBuffer> MetalPhotoSession::* slot, size_t bytes) -> id<MTLBuffer> {
        return session ? acquireMetalBuffer(context.device, session->*slot, bytes, state.budget)
                       : makeBuffer(context.device, bytes);
    };
    out.lab = getBuf(&MetalPhotoSession::chromaLabBuf, state.workBytes);
    out.ab = getBuf(&MetalPhotoSession::chromaAbBuf, abBytes);
    out.delta = getBuf(&MetalPhotoSession::chromaDeltaBuf, abBytes);
    out.cand = (state.renderParams.chromaDenoise == 2) ? getBuf(&MetalPhotoSession::chromaCandBuf, abBytes) : nil;
    out.tmp2 = getBuf(&MetalPhotoSession::chromaTmp2Buf, abBytes);
    out.tmp3 = getBuf(&MetalPhotoSession::chromaTmp3Buf, state.workBytes);
    out.scA = getBuf(&MetalPhotoSession::chromaScalarABuf, scBytes);
    out.scB = getBuf(&MetalPhotoSession::chromaScalarBBuf, scBytes);
    out.guidedA = getBuf(&MetalPhotoSession::chromaGuidedABuf, guidedBufBytes);
    out.guidedB = getBuf(&MetalPhotoSession::chromaGuidedBBuf, guidedBufBytes);
    out.patchWork = getBuf(&MetalPhotoSession::chromaPatchWorkBuf, patchWorkBytes);
    out.tileNoise = getBuf(&MetalPhotoSession::chromaTileNoiseBuf, tileNoiseBytes);
    out.profile = getBuf(&MetalPhotoSession::chromaProfileBuf, profileBytes);

    (void)cw;
    (void)ch;
    if (!out.lab || !out.ab || !out.delta || !out.tmp2 || !out.tmp3 || !out.scA || !out.scB ||
        !out.guidedA || !out.guidedB || !out.patchWork || !out.tileNoise || !out.profile ||
        (state.renderParams.chromaDenoise == 2 && !out.cand)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to allocate Metal GPU chroma denoise buffers");
    }
    return true;
}

bool encodeChromaGuidedStrips(
    PhotoRenderState& state,
    const ChromaBuffers& bufs,
    const ChromaGpuParams& cp,
    size_t guidedBufBytes,
    id<MTLBuffer> gBuf,
    id<MTLBuffer> inAb,
    id<MTLBuffer> outDelta,
    uint32_t gW,
    uint32_t gH,
    uint32_t radius,
    uint32_t isCoarse
) {
    MetalContext& context = *state.context;
    return chroma_gpu::forEachGuidedStrip(guidedBufBytes, gW, gH, radius,
        [&](const chroma_gpu::GuidedStrip& strip) -> bool {
            const uint32_t tRows = strip.outRows;
            const uint32_t bH = strip.srcRows;
            ChromaGpuParams gp = cp;
            gp.width = gW;
            gp.height = gH;
            gp.bufWidth = gW;
            gp.bufHeight = bH;
            gp.tileOffsetY = strip.outY0;
            gp.tileRows = tRows;
            gp.srcOffsetY = strip.srcY0;
            gp.radius = radius;
            gp.coarse = isCoarse;
            const size_t bufPx = static_cast<size_t>(gW) * static_cast<size_t>(bH);
            if (!dispatch1D(state.activeEnc, context.chromaGuideProductsPipeline, gp,
                    {gBuf, inAb, bufs.profile, bufs.guidedA}, bufPx)) return false;
            gp.channels = 17u;
            if (!dispatch1D(state.activeEnc, context.chromaGuideMeanRowsPipeline, gp,
                    {bufs.guidedA, bufs.profile, bufs.guidedB}, bufPx * 17u) ||
                !dispatch1D(state.activeEnc, context.chromaGuideMeanColsPipeline, gp,
                    {bufs.guidedB, bufs.profile, bufs.guidedA}, bufPx * 17u) ||
                !dispatch1D(state.activeEnc, context.chromaGuideCoefficientsPipeline, gp,
                    {bufs.guidedA, bufs.profile, bufs.guidedB}, bufPx)) return false;
            gp.channels = 8u;
            if (!dispatch1D(state.activeEnc, context.chromaGuideMeanRowsPipeline, gp,
                    {bufs.guidedB, bufs.profile, bufs.guidedA}, bufPx * 8u) ||
                !dispatch1D(state.activeEnc, context.chromaGuideMeanColsPipeline, gp,
                    {bufs.guidedA, bufs.profile, bufs.guidedB}, bufPx * 8u) ||
                !dispatch1D(state.activeEnc, context.chromaGuideReconstructDeltaPipeline, gp,
                    {gBuf, inAb, bufs.guidedB, bufs.profile, outDelta}, static_cast<size_t>(gW) * tRows)) return false;
            return true;
        });
}

bool encodeChromaCoarsePasses(
    PhotoRenderState& state,
    const ChromaBuffers& bufs,
    const ChromaGpuParams& cp,
    size_t guidedBufBytes,
    uint32_t cw,
    uint32_t ch
) {
    MetalContext& context = *state.context;
    ChromaGpuParams copyP = cp;
    copyP.radius = 0u;
    copyP.weights[0] = 1.0f;
    if (!dispatch1D(state.activeEnc, context.chromaGaussBlur2HPipeline, copyP,
            {bufs.ab, bufs.profile, bufs.cand}, state.processingCount)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to initialize Metal chroma coarse candidate buffer");
    }
    for (uint32_t scaleDiv : chroma_gpu::kCoarseScales) {
        const uint32_t dw = chroma_gpu::coarseExtent(cw, scaleDiv);
        const uint32_t dh = chroma_gpu::coarseExtent(ch, scaleDiv);
        const size_t dCount = static_cast<size_t>(dw) * static_cast<size_t>(dh);
        ChromaGpuParams dp = cp;
        dp.width = cw;
        dp.height = ch;
        dp.bufWidth = dw;
        dp.bufHeight = dh;
        if (!dispatch1D(state.activeEnc, context.chromaCoarseDownsampleAreaPipeline, dp,
                {bufs.lab, bufs.cand, bufs.profile, bufs.tmp3, bufs.tmp2}, dCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal chroma coarse downsample");
        }
        ChromaGpuParams bp = dp;
        bp.width = dw;
        bp.height = dh;
        bp.radius = 3u;
        fillChromaGaussianHalfWeights(0.7f, 3, bp.weights);
        if (!dispatch1D(state.activeEnc, context.chromaBlurGuideHPipeline, bp,
                {bufs.tmp3, bufs.profile, state.next}, dCount) ||
            !dispatch1D(state.activeEnc, context.chromaBlurGuideVPipeline, bp,
                {state.next, bufs.profile, bufs.tmp3}, dCount) ||
            !encodeChromaGuidedStrips(state, bufs, cp, guidedBufBytes, bufs.tmp3, bufs.tmp2, bufs.delta,
                dw, dh, chroma_gpu::kCoarseRadius, 1u) ||
            !dispatch1D(state.activeEnc, context.chromaCoarseUpsampleAddPipeline, dp,
                {bufs.delta, bufs.profile, bufs.cand}, state.processingCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal chroma coarse guided pass");
        }
    }
    if (!dispatch1D(state.activeEnc, context.chromaCoarseFinalizePipeline, cp,
            {bufs.cand, bufs.profile, bufs.ab}, state.processingCount)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal chroma coarse finalize");
    }
    return true;
}

bool encodeResidentPostSpotHealCalibration(PhotoRenderState& state) {
    MetalContext& context = *state.context;
    const RenderParams& renderParams = state.renderParams;
    static const ColorConverter::Matrix3x3 identityMatrix{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
    PhotoParams idParams = state.workParams;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) idParams.matrix[r * 3 + c] = (r == c) ? 1.0f : 0.0f;
    }
    idParams.exposureScale = 1.0f;
    idParams.wbR = 1.0f;
    idParams.wbG = 1.0f;
    idParams.wbB = 1.0f;
    idParams.displayV5ExpActive = 0u;

    id<MTLBuffer> bfBuf = state.basicFieldBuffer ? state.basicFieldBuffer : state.dummyFieldBuffer;
    const bool deferGpuBasicField = state.spotHealActive || renderParams.basicToneGpuAfterCalibration || state.earlyResize;
    if (renderParams.basicToneGpuAfterCalibration) {
        if ((state.csValues.csFlags[0] & 1u) != 0u) {
            PhotoParams calOnly = idParams;
            calOnly.basicToneActive = 0u;
            if (!runResidentPhotoStage(state, context.matrixExposurePipeline, nil, nullptr,
                    bfBuf, &state.csValues, sizeof(state.csValues), &calOnly)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to encode Metal post-SpotHeal calibration pass");
            }
        }
        if (state.buildBasicFieldOnGpu && deferGpuBasicField) {
            if (!runGpuBuildBasicField(state, state.current, state.processingWidth, state.processingHeight,
                    identityMatrix, RGB(1.0f, 1.0f, 1.0f), 1.0f, false)) {
                return false;
            }
            bfBuf = state.basicFieldBuffer ? state.basicFieldBuffer : state.dummyFieldBuffer;
        }
        if (idParams.basicToneActive != 0u) {
            ColorScienceGpuParams postCalCs = state.csValues;
            postCalCs.csFlags[0] = 0u;
            if (!runResidentPhotoStage(state, context.matrixExposurePipeline, nil, nullptr,
                    bfBuf, &postCalCs, sizeof(postCalCs), &idParams)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to encode Metal post-SpotHeal BasicToneV3 pass");
            }
        }
    } else {
        if (state.buildBasicFieldOnGpu && deferGpuBasicField) {
            if (!runGpuBuildBasicField(state, state.current, state.processingWidth, state.processingHeight,
                    identityMatrix, RGB(1.0f, 1.0f, 1.0f), 1.0f, false)) {
                return false;
            }
            bfBuf = state.basicFieldBuffer ? state.basicFieldBuffer : state.dummyFieldBuffer;
        }
        if ((state.csValues.csFlags[0] & 1u) != 0u || idParams.basicToneActive != 0u) {
            if (!runResidentPhotoStage(state, context.matrixExposurePipeline, nil, nullptr,
                    bfBuf, &state.csValues, sizeof(state.csValues), &idParams)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to encode Metal post-SpotHeal calibration/BasicToneV3 pass");
            }
        }
    }
    return true;
}

}

bool dispatchPhotoKernel(
    id<MTLComputeCommandEncoder> encoder,
    id<MTLComputePipelineState> pipeline,
    const PhotoParams& params,
    id<MTLBuffer> source,
    id<MTLBuffer> destination,
    id<MTLTexture> lut,
    size_t count,
    const CachedDcp* dcp,
    id<MTLBuffer> invalid,
    id<MTLBuffer> extraBuffer,
    const void* extraBytes,
    size_t extraBytesLen
) {
    static_assert(sizeof(PhotoParams) <= 4096, "PhotoParams must fit in Metal setBytes limit");
    if (!encoder || !pipeline || !source || !destination || count == 0) return false;
    const NSUInteger maxThreads = pipeline.maxTotalThreadsPerThreadgroup;
    if (maxThreads == 0) return false;
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&params length:sizeof(params) atIndex:0];
    [encoder setBuffer:source offset:0 atIndex:1];
    [encoder setBuffer:destination offset:0 atIndex:2];
    [encoder setTexture:lut atIndex:0];
    if (dcp) {
        [encoder setBuffer:dcp->params offset:0 atIndex:3];
        [encoder setBuffer:dcp->data offset:0 atIndex:4];
        [encoder setBuffer:invalid offset:0 atIndex:5];
    } else if (extraBuffer != nil) {
        [encoder setBuffer:extraBuffer offset:0 atIndex:3];
        if (extraBytes != nullptr && extraBytesLen > 0) {
            [encoder setBytes:extraBytes length:extraBytesLen atIndex:4];
        }
    } else if (extraBytes != nullptr && extraBytesLen > 0) {
        [encoder setBytes:extraBytes length:extraBytesLen atIndex:3];
    }
    const NSUInteger threadgroup = std::min<NSUInteger>(256, maxThreads);
    [encoder dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(count), 1, 1)
        threadsPerThreadgroup:MTLSizeMake(threadgroup, 1, 1)];
    return true;
}

bool mapAnalogGpuError(PhotoRenderState& state, RenderStatus st, const char* stageName) {
    if (st == RenderStatus::Ok) return true;
    if (st == RenderStatus::Cancelled) {
        return state.failWith(GpuFailureKind::Cancelled, GpuBackendFault::None, "Cancelled");
    }
    if (st == RenderStatus::LicenseRequired) {
        return state.failWith(GpuFailureKind::LicenseRequired,
            GpuBackendFault::None, "RawLab Analog license required");
    }
    if (st == RenderStatus::OutOfMemory) {
        return state.failWith(GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, stageName);
    }
    if (st == RenderStatus::Unsupported) {
        return state.failWith(GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, stageName);
    }
    return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::FilterError, stageName);
}

bool encodeResidentPreLookAndLook(PhotoRenderState& state) {
    MetalContext& context = *state.context;
    const RenderParams& renderParams = state.renderParams;
    const bool deferGpuBasicField = state.hasPreLookLinearStages &&
        (state.spotHealActive || renderParams.basicToneGpuAfterCalibration || state.earlyResize);
    if (state.buildBasicFieldOnGpu && !deferGpuBasicField) {
        const RGB unitWb = renderParams.computeBasicToneFieldOnGpu
            ? renderParams.basicToneGpuUnitWB : RGB(1.0f, 1.0f, 1.0f);
        const float scalarExp = renderParams.computeBasicToneFieldOnGpu
            ? renderParams.basicToneGpuScalarExposure : 1.0f;
        if (!runGpuBuildBasicField(state, state.srcBuf, state.inputWidth, state.inputHeight,
                state.toSRGB, unitWb, scalarExp, true)) {
            return false;
        }
    }
    state.current = state.srcBuf;
    state.next = state.workA;
    if (state.earlyResize) {
        auto rParams = makeParams(state.inputWidth, state.inputHeight, state.processingWidth, state.processingHeight,
            state.toSRGB, state.toFGamut, renderParams, nullptr, state.lutStrength, false);
        rParams.srcRowOffset = 0; rParams.dstRowOffset = 0;
        rParams.srcRows = state.inputHeight; rParams.dstRows = state.processingHeight;
        if (!dispatchPhotoKernel(state.activeEnc, context.resizePipeline, rParams, state.current, state.workA,
                nil, state.processingCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal resize pass");
        }
        state.current = state.workA;
        state.next = state.workB;
    }

    state.workParams = makeParams(state.processingWidth, state.processingHeight, state.targetWidth, state.targetHeight,
        state.toSRGB, state.toFGamut, renderParams, state.useLUT ? &state.cachedLUT : nullptr, state.lutStrength,
        true, &state.resolvedBasicQuantiles);
    if (state.buildBasicFieldOnGpu) {
        state.workParams.basicFieldWidth = std::min(state.processingWidth, state.gpuBasicFieldW);
        state.workParams.basicFieldHeight = std::min(state.processingHeight, state.gpuBasicFieldH);
        state.workParams.basicToneActive = (renderParams.basicV3 && renderParams.basicTone.active()) ? 1u : 0u;
    }
    state.workParams.srcRowOffset = 0;
    state.workParams.fullWorkHeight = state.processingHeight;

    if (!state.hasPreLookLinearStages) {
        if (!runResidentPhotoStage(state, context.matrixExposurePipeline, nil, nullptr,
                state.basicFieldBuffer, &state.csValues, sizeof(state.csValues))) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal matrix/exposure pass");
        }
    } else {
        PhotoParams stage2Params = state.workParams;
        stage2Params.basicToneActive = 0u;
        const ColorScienceGpuParams zeroCs{};
        if (!runResidentPhotoStage(state, context.matrixExposurePipeline, nil, nullptr,
                state.basicFieldBuffer ? state.basicFieldBuffer : state.dummyFieldBuffer,
                &zeroCs, sizeof(zeroCs), &stage2Params)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal stage-2 matrix/exposure pass");
        }
        if (!encodeResidentSpotHeal(state)) return false;
        if (!encodeResidentPostSpotHealCalibration(state)) return false;
    }

    if (state.analogActive && renderParams.analog.diffusionEnabled) {
        if (!flushResidentCommand(state, false)) return false;
        const auto st = runAnalogDiffusionMetal(
            (__bridge void*)context.device, (__bridge void*)context.queue, (__bridge void*)state.current,
            static_cast<int>(state.processingWidth), static_cast<int>(state.processingHeight),
            state.diagSrcW, state.diagSrcH, renderParams.roiMap,
            renderParams.analog, renderParams.exifFocal35mm, renderParams.displayInput, state.analogPurpose);
        if (!mapAnalogGpuError(state, st, "Metal RawLab Analog diffusion failed")) return false;
        if (!ensureResidentEncoder(state)) return false;
    }
    if (state.defringeActive) {
        SpatialGpuParams sp{};
        sp.width = state.processingWidth;
        sp.height = state.processingHeight;
        sp.rows = state.processingHeight;
        sp.bandDims[0] = state.processingHeight;
        sp.bandDims[1] = state.processingHeight;
        fillSpatialDefringeParams(renderParams.defringe, sp);
        if (!dispatchSpatialKernel(state.activeEnc, context.defringePipeline, sp,
                state.current, state.next, state.current, state.dummyFieldBuffer)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal defringe pass");
        }
        std::swap(state.current, state.next);
    }
    if (!encodeResidentLocalMasks(state)) return false;

    if (state.analogActive && renderParams.analog.filmEnabled) {
        if (!flushResidentCommand(state, false)) return false;
        const auto st = runAnalogFilmMetal(
            (__bridge void*)context.device, (__bridge void*)context.queue,
            (__bridge void*)state.current, (__bridge void*)state.next,
            static_cast<int>(state.processingWidth), static_cast<int>(state.processingHeight),
            state.diagSrcW, state.diagSrcH, renderParams.roiMap,
            renderParams.analog, renderParams.displayInput, state.analogPurpose, 0u);
        if (!mapAnalogGpuError(state, st, "Metal RawLab Analog film emulation failed")) return false;
        std::swap(state.current, state.next);
        if (!ensureResidentEncoder(state)) return false;
        if (state.workParams.targetGamut != 0u) {
            if (!runResidentPhotoStage(state, context.convertDisplayTargetPipeline, nil)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to encode Metal display-to-target gamut conversion pass");
            }
        }
    } else {
        if (state.useDcp) *static_cast<uint32_t*>(state.invalid.contents) = 0;
        if (!runResidentPhotoStage(state, state.useDcp ? context.baseDcpPipeline : context.baseLutPipeline,
                state.useLUT ? state.cachedLUT.texture : nil, state.useDcp ? &state.cachedDcp : nullptr)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal look pass");
        }
    }
    return true;
}

bool encodeMetalToneAndContrastMasks(
    PhotoRenderState& state, id<MTLComputeCommandEncoder> encoder,
    const PhotoParams& params, uint32_t workWidth, uint32_t workHeight,
    uint32_t workRowOffset, uint32_t bandRows, bool allowAnchorSample,
    __strong id<MTLBuffer>& current, __strong id<MTLBuffer>& next
) {
    MetalContext& context = *state.context;
    const size_t bandCount = static_cast<size_t>(workWidth) * bandRows;
    if (!state.maskContrastV5Active) {
        if (!dispatchPhotoKernel(encoder, context.tonePipeline, params, current, next, nil,
                bandCount, nullptr, nullptr, nil, &state.csValues, sizeof(state.csValues))) {
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to encode Metal tone pass");
        }
        std::swap(current, next);
        return true;
    }
    const bool hasPre = (state.csValues.csFlags[1] != 0u) || params.blackPoint != 0.0f || params.whitePoint != 0.0f ||
        (params.toneEnabled != 0u && (params.parametricActive != 0u || params.customCurveCount != 0u || params.toneCurve != 0.0f ||
            params.channelCurveCount[0] != 0u || params.channelCurveCount[1] != 0u || params.channelCurveCount[2] != 0u ||
            params.contrast != 1.0f));
    bool hasGrading = false;
    for (float v : params.colorGrading) if (v != 0.0f) hasGrading = true;
    for (float v : params.colorGradingLuminance) if (v != 0.0f) hasGrading = true;
    const bool hasPost = (params.toneEnabled != 0u && params.saturation != 1.0f) || params.vibrance != 0.0f ||
        params.hslEnabled != 0u || hasGrading || (state.csValues.csFlags[2] != 0u) || ((state.csValues.csFlags[3] & 1u) != 0u);
    if (hasPre) {
        PhotoParams pPre = params;
        pPre.saturation = 1.0f; pPre.vibrance = 0.0f; pPre.hslEnabled = 0u;
        std::memset(pPre.colorGrading, 0, sizeof(pPre.colorGrading));
        std::memset(pPre.colorGradingLuminance, 0, sizeof(pPre.colorGradingLuminance));
        ColorScienceGpuParams csPre = state.csValues;
        csPre.csFlags[2] = 0u; csPre.csFlags[3] &= 4u;
        if (!dispatchPhotoKernel(encoder, context.tonePipeline, pPre, current, next, nil,
                bandCount, nullptr, nullptr, nil, &csPre, sizeof(csPre))) {
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to encode Metal pre-contrast tone pass");
        }
        std::swap(current, next);
    }
    if (!encodeMetalPostLookV5Masks(state, encoder, workWidth, workHeight, workRowOffset, bandRows,
            allowAnchorSample, LocalMaskPostLookV5Kind::Contrast, current, next)) return false;
    if (hasPost) {
        PhotoParams pPost = params;
        pPost.blackPoint = 0.0f; pPost.whitePoint = 0.0f; pPost.highlights = 0.0f; pPost.shadows = 0.0f;
        pPost.toneCurve = 0.0f; pPost.customCurveCount = 0u; pPost.parametricActive = 0u;
        pPost.channelCurveCount[0] = pPost.channelCurveCount[1] = pPost.channelCurveCount[2] = 0u;
        pPost.contrast = 1.0f; pPost.contrastV5Exponent = 1.0f; pPost.contrastV5PivotScale = 1.0f;
        pPost.toneEnabled = (params.saturation != 1.0f) ? 1u : 0u;
        ColorScienceGpuParams csPost = state.csValues;
        csPost.csFlags[1] = 0u;
        if (!dispatchPhotoKernel(encoder, context.tonePipeline, pPost, current, next, nil,
                bandCount, nullptr, nullptr, nil, &csPost, sizeof(csPost))) {
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to encode Metal post-contrast tone pass");
        }
        std::swap(current, next);
    }
    return true;
}

bool encodeResidentChromaDenoise(PhotoRenderState& state) {
    const RenderParams& renderParams = state.renderParams;
    if (renderParams.chromaDenoise == 0) return true;
    MetalContext& context = *state.context;
    const uint32_t cw = state.processingWidth;
    const uint32_t ch = state.processingHeight;
    const uint32_t pCols = std::min<uint32_t>(12u, std::max<uint32_t>(1u, cw / 64u));
    const uint32_t pRows = std::min<uint32_t>(12u, std::max<uint32_t>(1u, ch / 64u));
    const uint32_t pCount = pCols * pRows;
    const size_t guidedBufBytes = chroma_gpu::guidedScratchBytes(cw, ch, renderParams.chromaDenoise == 2, state.budget);

    ChromaBuffers bufs;
    if (!allocateChromaBuffers(state, cw, ch, pCount, guidedBufBytes, bufs)) return false;

    ChromaGpuParams cp{};
    cp.width = cw;
    cp.height = ch;
    cp.coarse = 0u;
    cp.patchCols = pCols;
    cp.patchRows = pRows;
    cp.patchCount = pCount;
    cp.radius = 3u;
    cp.targetGamut = state.workParams.targetGamut;
    cp.allowUnbounded = (usesSceneGamutCompression(renderParams.processingVersion) ||
        state.workParams.targetGamut != 0u) ? 1u : 0u;
    fillChromaGaussianHalfWeights(0.7f, 3, cp.weights);

    const NSUInteger chromaPatchTg = clampMetalPow2Threads(context.chromaEstimatePatchPipeline, 256u);
    if (!dispatch1D(state.activeEnc, context.chromaRgbToLabPipeline, cp, {state.current, bufs.lab}, state.processingCount) ||
        !dispatchGroups(state.activeEnc, context.chromaEstimatePatchPipeline, cp,
            {bufs.lab, bufs.patchWork, bufs.tileNoise}, pCount, chromaPatchTg) ||
        !dispatchGroups(state.activeEnc, context.chromaBuildProfilePipeline, cp,
            {bufs.tileNoise, bufs.profile}, 1u, 1u) ||
        !dispatch1D(state.activeEnc, context.chromaExtractAndBlurGuideHPipeline, cp,
            {bufs.lab, bufs.profile, bufs.tmp3, bufs.ab}, state.processingCount) ||
        !dispatch1D(state.activeEnc, context.chromaBlurGuideVPipeline, cp,
            {bufs.tmp3, bufs.profile, state.next}, state.processingCount)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal GPU chroma denoise noise estimate passes");
    }
    id<MTLBuffer> guideBuf = state.next;

    if (!encodeChromaGuidedStrips(state, bufs, cp, guidedBufBytes, guideBuf, bufs.ab, bufs.delta,
            cw, ch, chroma_gpu::kFineRadius, 0u)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal GPU chroma fine guided filter");
    }
    cp.radius = 24u;
    fillChromaGaussianHalfWeights(6.0f, 24, cp.weights);
    if (!dispatch1D(state.activeEnc, context.chromaGaussBlur2HPipeline, cp,
            {bufs.delta, bufs.profile, bufs.tmp2}, state.processingCount) ||
        !dispatch1D(state.activeEnc, context.chromaGaussBlur2VSubPipeline, cp,
            {bufs.tmp2, bufs.profile, bufs.delta}, state.processingCount)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal GPU chroma high-pass delta blur");
    }
    cp.radius = 12u;
    fillChromaGaussianHalfWeights(3.0f, 12, cp.weights);
    if (!dispatch1D(state.activeEnc, context.chromaHighPassPowerAndSmoothLHPipeline, cp,
            {bufs.lab, bufs.ab, bufs.profile, bufs.scA, bufs.scB}, state.processingCount) ||
        !dispatch1D(state.activeEnc, context.chromaApplyFineUpdatePipeline, cp,
            {bufs.scA, bufs.scB, bufs.delta, bufs.profile, bufs.ab}, state.processingCount)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal GPU chroma fine variance update");
    }
    if (renderParams.chromaDenoise == 2 && !encodeChromaCoarsePasses(state, bufs, cp, guidedBufBytes, cw, ch)) {
        return false;
    }
    if (!dispatch1D(state.activeEnc, context.chromaLabToRgbPipeline, cp,
            {bufs.lab, bufs.ab, bufs.profile, state.current}, state.processingCount)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal chroma Lab->RGB pass");
    }
    return true;
}

bool encodeResidentPostEffectsAndResize(PhotoRenderState& state, __strong id<MTLBuffer>& finalBuf) {
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    const RenderParams& renderParams = state.renderParams;
    auto pickDstBuffer = [&](id<MTLBuffer> avoidBuf, size_t needBytes) -> id<MTLBuffer> {
        if (state.workA && state.workA != avoidBuf && state.workA.length >= needBytes) return state.workA;
        if (state.workB && state.workB != avoidBuf && state.workB.length >= needBytes) return state.workB;
        if (session && session->resizeOut != avoidBuf) {
            return acquireMetalBuffer(context.device, session->resizeOut, needBytes, state.budget);
        }
        if (session && session->geomOut != avoidBuf) {
            return acquireMetalBuffer(context.device, session->geomOut, needBytes, state.budget);
        }
        return makeBuffer(context.device, needBytes);
    };

    uint32_t curW = state.processingWidth;
    uint32_t curH = state.processingHeight;
    if (state.doGeom) {
        id<MTLBuffer> gDst = (finalBuf != state.workB && state.workB && state.workB.length >= state.geomBytes)
            ? state.workB
            : (session ? acquireMetalBuffer(context.device, session->geomOut, state.geomBytes, state.budget)
                       : makeBuffer(context.device, state.geomBytes));
        if (!gDst) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to allocate Metal geometry output buffer");
        }
        if (!dispatch1D(state.activeEnc, context.geometryTransformPipeline, state.geomParams,
                {finalBuf, gDst}, state.geomCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal GPU geometry pass");
        }
        finalBuf = gDst;
        curW = state.geomW;
        curH = state.geomH;
        state.outcome.appliedGeometry = true;
    } else if (renderParams.applyGeometryOnGpu) {
        state.outcome.appliedGeometry = true;
    }

    if (curW != state.targetWidth || curH != state.targetHeight) {
        id<MTLBuffer> rDst = pickDstBuffer(finalBuf, state.dstBytes);
        if (!rDst) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to allocate Metal output resize buffer");
        }
        auto resize = makeParams(curW, curH, state.targetWidth, state.targetHeight,
            state.toSRGB, state.toFGamut, renderParams, nullptr, state.lutStrength, false);
        resize.srcRowOffset = 0u; resize.dstRowOffset = 0u;
        resize.srcRows = curH; resize.dstRows = state.targetHeight;
        if (!dispatchPhotoKernel(state.activeEnc, context.resizePipeline, resize, finalBuf, rDst, nil, state.targetCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal output resize pass");
        }
        finalBuf = rDst;
    }

    if (renderParams.applyOutputSharpeningOnGpu) {
        float osStrength = 0.0f;
        switch (renderParams.outputSharpening) {
            case OutputSharpening::Low: osStrength = 0.20f; break;
            case OutputSharpening::Standard: osStrength = 0.40f; break;
            case OutputSharpening::High: osStrength = 0.70f; break;
            case OutputSharpening::Off: osStrength = 0.0f; break;
        }
        if (osStrength > 0.0f && state.targetWidth > 1u && state.targetHeight > 1u) {
            id<MTLBuffer> sDst = pickDstBuffer(finalBuf, state.dstBytes);
            if (!sDst) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to allocate Metal output sharpening buffer");
            }
            const uint32_t tgBits = (state.workParams.targetGamut & 0x3u) << 28;
            const uint32_t osFlags = 3u | (usesSceneGamutCompression(renderParams.processingVersion) ? 0x80000000u : 0u) | tgBits;
            const OutputPostGpuParams osp{state.targetWidth, state.targetHeight, osStrength, osFlags};
            if (!dispatch1D(state.activeEnc, context.outputSharpen3x3Pipeline, osp, {finalBuf, sDst}, state.targetCount)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to encode Metal GPU output sharpening pass");
            }
            finalBuf = sDst;
        }
        state.outcome.appliedOutputSharpening = true;
    }
    return true;
}

bool runBandedAnalogPath(PhotoRenderState& state, ImageData& work) {
    MetalContext& context = *state.context;
    const RenderParams& renderParams = state.renderParams;
    if (!runBands(state, state.inputSpan, work, state.earlyResize, kStageMatrixBasic)) return false;
    id<MTLBuffer> analogLinear = makeBuffer(context.device, state.workBytes);
    if (!analogLinear) {
        return state.failWith(GpuFailureKind::OutOfMemory,
            GpuBackendFault::DeviceError, "Failed to allocate Metal RawLab Analog linear buffer");
    }
    std::memcpy(analogLinear.contents, work.pixels.data(), state.workBytes);
    if (renderParams.analog.diffusionEnabled) {
        const auto st = runAnalogDiffusionMetal(
            (__bridge void*)context.device, (__bridge void*)context.queue, (__bridge void*)analogLinear,
            work.width, work.height, state.diagSrcW, state.diagSrcH, renderParams.roiMap,
            renderParams.analog, renderParams.exifFocal35mm, renderParams.displayInput, state.analogPurpose);
        if (!mapAnalogGpuError(state, st, "Metal RawLab Analog diffusion failed")) return false;
        if (state.defringeActive || !renderParams.analog.filmEnabled) {
            std::memcpy(work.pixels.data(), analogLinear.contents, state.workBytes);
        }
    }
    if (state.defringeActive) {
        if (!runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageDefringe)) return false;
        if (renderParams.analog.filmEnabled) {
            std::memcpy(analogLinear.contents, work.pixels.data(), state.workBytes);
        }
    }
    if (renderParams.analog.filmEnabled) {
        id<MTLBuffer> analogDisplay = makeBuffer(context.device, state.workBytes);
        if (!analogDisplay) {
            return state.failWith(GpuFailureKind::OutOfMemory,
                GpuBackendFault::DeviceError, "Failed to allocate Metal RawLab Analog display buffer");
        }
        const auto st = runAnalogFilmMetal(
            (__bridge void*)context.device, (__bridge void*)context.queue,
            (__bridge void*)analogLinear, (__bridge void*)analogDisplay,
            work.width, work.height, state.diagSrcW, state.diagSrcH, renderParams.roiMap,
            renderParams.analog, renderParams.displayInput, state.analogPurpose, 0u);
        if (!mapAnalogGpuError(state, st, "Metal RawLab Analog film emulation failed")) return false;
        std::memcpy(work.pixels.data(), analogDisplay.contents, state.workBytes);
        analogDisplay = nil;
        if (renderParams.exportColorSpace != ExportColorSpace::sRGB) {
            if (!runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageConvertDisplayTarget)) {
                return false;
            }
        }
    } else {
        analogLinear = nil;
        if (!runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageBaseLook)) return false;
    }
    return true;
}

bool runBandedChromaStage(PhotoRenderState& state, ImageData& work) {
    if (state.renderParams.chromaDenoise == 0) return true;
    lastGpuFilterOutcome() = {};
    const bool allowUnboundedChroma =
        usesSceneGamutCompression(state.renderParams.processingVersion) ||
        state.renderParams.exportColorSpace != ExportColorSpace::sRGB;
    const auto chromaErr = applyChromaDenoiseWorking(
        work, state.renderParams.chromaDenoise, nullptr, GpuMode::Force,
        state.renderParams.exportColorSpace, allowUnboundedChroma);
    if (chromaErr == ErrorCode::Success) return true;

    const auto filterOutcome = lastGpuFilterOutcome();
    if (chromaErr == ErrorCode::OutOfMemory || filterOutcome.failure == GpuFailureKind::OutOfMemory) {
        state.outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::FilterError,
            filterOutcome.message.empty() ? "Out of memory during Metal chroma denoise" : filterOutcome.message};
    } else if (chromaErr == ErrorCode::Unsupported || filterOutcome.failure == GpuFailureKind::Unsupported) {
        state.outcome = {GpuFailureKind::Unsupported,
            filterOutcome.fault != GpuBackendFault::None ? filterOutcome.fault : GpuBackendFault::FilterError,
            filterOutcome.message.empty() ? "Metal chroma denoise unavailable" : filterOutcome.message};
    } else {
        state.outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError,
            filterOutcome.message.empty() ? "Metal chroma denoise failed" : filterOutcome.message};
    }
    return false;
}

}

#endif
