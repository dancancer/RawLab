#if defined(__APPLE__)

#include "backends/gpu/metal/metal_photo_internal.h"
#include "backends/gpu/common/metal_library_loader.h"
#include "backends/gpu/common/metal_texture_limits.h"
#include "domain/effects/photo_film_optics.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace sony2fuji::metal_photo {
namespace {

SpatialGpuParams makeBaseSpatialParams(const PhotoRenderState& state) {
    SpatialGpuParams sp{};
    sp.width = state.processingWidth;
    sp.height = state.processingHeight;
    sp.rowOffset = 0;
    sp.rows = state.processingHeight;
    sp.srcRowOffset = 0;
    sp.auxRowOffset = 0;
    sp.bandDims[0] = state.processingHeight;
    sp.bandDims[1] = state.processingHeight;
    return sp;
}

void computeDehazeCacheKey(PhotoRenderState& state) {
    const RenderParams& renderParams = state.renderParams;
    state.dehazeKey = 0;
    if (!(state.session || renderParams.dehazeCache || renderParams.clarityCache || renderParams.maskClarityCache || renderParams.textureV5Cache) || state.sourceFingerprint == 0) {
        return;
    }
    uint64_t h = 14695981039346656037ull;
    h = fnvHashVal(h, state.sourceFingerprint);
    h = fnvHashVal(h, state.processingWidth);
    h = fnvHashVal(h, state.processingHeight);
    h = fnvHashVal(h, state.diagSrcW);
    h = fnvHashVal(h, state.diagSrcH);
    h = fnvHashVal(h, renderParams.processingVersion);
    h = fnvHashVal(h, state.toSRGB);
    h = fnvHashVal(h, state.toFGamut);
    h = fnvHashVal(h, state.workParams.exposureScale);
    h = fnvHashVal(h, renderParams.relativeWB);
    h = fnvHashVal(h, renderParams.displayV5ExpWb.hash());
    h = fnvHashVal(h, renderParams.displayInput);
    h = fnvHashVal(h, renderParams.calibration);
    h = fnvHashVal(h, renderParams.basicV3);
    h = fnvHashVal(h, renderParams.basicTone);
    h = fnvHashVal(h, renderParams.basicToneGuideQuantiles.hash());
    h = fnvHashVal(h, renderParams.defringe);
    h = fnvHashVal(h, hashLocalMaskStackPreLook(renderParams.localMasks, usesBasicV5Controls(renderParams.processingVersion)));
    h = fnvHashVal(h, fnvHashSpotHeal(renderParams.spotHeal));
    h = fnvHashVal(h, renderParams.roiMap);
    const void* lutPtr = renderParams.lut.get();
    const void* dcpPtr = renderParams.dcp.get();
    h = fnvHashVal(h, lutPtr);
    h = fnvHashVal(h, dcpPtr);
    h = fnvHashVal(h, state.lutStrength);
    h = fnvHashVal(h, renderParams.analog.diffusionEnabled);
    h = fnvHashVal(h, renderParams.analog.filmEnabled);
    h = fnvHashVal(h, state.workParams.targetGamut);
    if (state.analogActive) {
        h = fnvHashVal(h, renderParams.exifFocal35mm);
        for (unsigned char ch : renderParams.analog.diffusionJson) h = fnvHashVal(h, ch);
        for (unsigned char ch : renderParams.analog.filmJson) h = fnvHashVal(h, ch);
    }
    state.dehazeKey = h;
}

bool runResidentGpuDehazeAnalysis(PhotoRenderState& state, uint32_t aw, uint32_t ah, size_t atmoCount, size_t dehazeBytes) {
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    const bool basicV3Atmo = usesBasicV3Controls(state.renderParams.processingVersion);
    const bool basicV5Atmo = usesBasicV5Controls(state.renderParams.processingVersion);
    const uint32_t longEdge = std::max(aw, ah);
    const uint32_t dRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(longEdge * 0.0075))));
    constexpr uint32_t kNumAirGroups = 64u;
    auto getBuf = [&](__strong id<MTLBuffer> MetalPhotoSession::* slot, size_t bytes) -> id<MTLBuffer> {
        return session ? acquireMetalBuffer(context.device, session->*slot, bytes, state.budget)
                       : makeBuffer(context.device, bytes);
    };
    id<MTLBuffer> analysisBuf = getBuf(&MetalPhotoSession::atmoAnalysisBuf, atmoCount * sizeof(RGB));
    id<MTLBuffer> darkBuf = getBuf(&MetalPhotoSession::atmoDarkBuf, atmoCount * sizeof(float));
    id<MTLBuffer> lumaBuf = getBuf(&MetalPhotoSession::atmoLumaBuf, atmoCount * sizeof(float));
    id<MTLBuffer> tmp1Buf = getBuf(&MetalPhotoSession::atmoTmp1Buf, atmoCount * sizeof(float));
    id<MTLBuffer> tmp4ABuf = getBuf(&MetalPhotoSession::atmoTmp4ABuf, atmoCount * sizeof(float) * 4u);
    id<MTLBuffer> tmp4BBuf = getBuf(&MetalPhotoSession::atmoTmp4BBuf, atmoCount * sizeof(float) * 4u);
    id<MTLBuffer> histBuf = getBuf(&MetalPhotoSession::atmoHistBuf, 4096u * sizeof(uint32_t));
    id<MTLBuffer> stateBuf = getBuf(&MetalPhotoSession::atmoStateBuf, 4u * sizeof(uint32_t));
    id<MTLBuffer> partialsBuf = getBuf(&MetalPhotoSession::atmoPartialsBuf, kNumAirGroups * 2u * sizeof(float) * 4u);
    state.dehazeFieldBuffer = getBuf(&MetalPhotoSession::dehazeFieldBuf, dehazeBytes);
    if (!analysisBuf || !darkBuf || !lumaBuf || !tmp1Buf || !tmp4ABuf || !tmp4BBuf ||
        !histBuf || !stateBuf || !partialsBuf || !state.dehazeFieldBuffer) {
        return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError,
            "Failed to allocate Metal GPU dehaze analysis buffers");
    }
    std::memset(histBuf.contents, 0, 4096u * sizeof(uint32_t));

    AtmoFieldGpuParams ap{};
    ap.srcWidth = state.processingWidth; ap.srcHeight = state.processingHeight;
    ap.aw = aw; ap.ah = ah; ap.radius = dRadius;
    ap.basicV3 = basicV5Atmo ? 2u : 0u;
    ap.pad0 = state.workParams.targetGamut;
    ap.epsilon = 0.001f;
    ap.minTransmission = basicV3Atmo ? 0.2f : 0.5f;
    ap.topCount = static_cast<uint32_t>(std::max<size_t>(1, atmoCount / (basicV5Atmo ? 200u : 500u)));
    ap.totalPixels = static_cast<uint32_t>(atmoCount);
    ap.numGroups = kNumAirGroups;

    const NSUInteger histTg = std::min<NSUInteger>(256u, context.atmoDarkHistogramPipeline.maxTotalThreadsPerThreadgroup);
    const NSUInteger histGroups = histTg > 0 ? (static_cast<NSUInteger>(atmoCount) + histTg - 1u) / histTg : 0u;
    const NSUInteger airTg = clampMetalPow2Threads(context.atmoSumAirlightPartialsPipeline, 256u);
    if (!dispatch1D(state.activeEnc, context.atmoAnalysisImagePipeline, ap,
            {state.current, analysisBuf, darkBuf, lumaBuf}, atmoCount) ||
        !dispatch1D(state.activeEnc, context.atmoMinHPipeline, ap, {darkBuf, tmp1Buf}, atmoCount) ||
        !dispatch1D(state.activeEnc, context.atmoMinVPipeline, ap, {tmp1Buf, darkBuf}, atmoCount) ||
        !dispatchGroups(state.activeEnc, context.atmoDarkHistogramPipeline, ap, {darkBuf, histBuf}, histGroups, histTg) ||
        !dispatchGroups(state.activeEnc, context.atmoFindAirlightThresholdPipeline, ap, {histBuf, stateBuf, darkBuf}, 1u, basicV5Atmo ? 128u : 1u) ||
        !dispatchGroups(state.activeEnc, context.atmoSumAirlightPartialsPipeline, ap,
            {analysisBuf, darkBuf, stateBuf, partialsBuf}, kNumAirGroups, airTg) ||
        !dispatchGroups(state.activeEnc, context.atmoFinalizeAirlightPipeline, ap,
            {stateBuf, partialsBuf, state.dehazeFieldBuffer}, 1u, 1u) ||
        !dispatch1D(state.activeEnc, context.atmoDehazeNormDarkPipeline, ap,
            {analysisBuf, state.dehazeFieldBuffer, darkBuf}, atmoCount)) {
        return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError,
            "Failed to encode Metal GPU dehaze airlight passes");
    }
    id<MTLBuffer> guideInputBuf = tmp1Buf;
    if (basicV5Atmo) {
        const uint32_t r2 = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(longEdge * 0.03))));
        const uint32_t r3 = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(longEdge * 0.06))));
        ap.radius = r2;
        if (!dispatch1D(state.activeEnc, context.atmoMinHPipeline, ap, {darkBuf, tmp1Buf}, atmoCount) ||
            !dispatch1D(state.activeEnc, context.atmoMinVPipeline, ap, {tmp1Buf, darkBuf}, atmoCount))
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal dehaze v5 min pass failed");
        ap.basicV3 = 2u | 4u;
        if (!dispatch1D(state.activeEnc, context.atmoMinHPipeline, ap, {darkBuf, tmp1Buf}, atmoCount) ||
            !dispatch1D(state.activeEnc, context.atmoMinVPipeline, ap, {tmp1Buf, darkBuf}, atmoCount))
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal dehaze v5 max pass failed");
        ap.basicV3 = 2u; ap.radius = r3; guideInputBuf = darkBuf;
    } else {
        if (!dispatch1D(state.activeEnc, context.atmoMinHPipeline, ap, {darkBuf, tmp1Buf}, atmoCount) ||
            !dispatch1D(state.activeEnc, context.atmoMinVPipeline, ap, {tmp1Buf, darkBuf}, atmoCount) ||
            !dispatch1D(state.activeEnc, context.atmoDehazeTransmissionPipeline, ap, {darkBuf, tmp1Buf}, atmoCount))
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal dehaze transmission failed");
        ap.radius = 2u * dRadius;
    }
    if (!dispatch1D(state.activeEnc, context.atmoBoxMean4HPipeline, ap, {lumaBuf, guideInputBuf, tmp4ABuf}, atmoCount) ||
        !dispatch1D(state.activeEnc, context.atmoBoxMean4VCoeffPipeline, ap, {tmp4ABuf, tmp4BBuf}, atmoCount) ||
        !dispatch1D(state.activeEnc, context.atmoBoxMean4HVecPipeline, ap, {tmp4BBuf, tmp4ABuf}, atmoCount) ||
        !dispatch1D(state.activeEnc, context.atmoBoxMean4VPackDehazePipeline, ap,
            {tmp4ABuf, tmp4BBuf, state.dehazeFieldBuffer}, atmoCount)) {
        return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError,
            "Failed to encode Metal GPU dehaze guided passes");
    }

    state.dehazeParamsTemplate = {};
    state.dehazeParamsTemplate.flags[0] = (basicV3Atmo ? 1u : 0u) |
        (basicV5Atmo ? (2u | ((state.workParams.targetGamut & 3u) << 2u)) : 0u);
    state.dehazeParamsTemplate.flags[1] = aw;
    state.dehazeParamsTemplate.flags[2] = ah;
    state.dehazeParamsTemplate.flags[3] = 0u;
    state.dehazeParamsTemplate.airlight[3] = basicV5Atmo ? -0.06f : -(ap.minTransmission);
    if (session) { session->dehazeGpuKey = state.dehazeKey; session->dehazeParamsCache = state.dehazeParamsTemplate; }
    if (state.renderParams.dehazeCache) {
        ++state.renderParams.dehazeCache->builds;
        state.builtGpuDehaze = true; state.builtDehazeAw = aw; state.builtDehazeAh = ah; state.builtDehazeKey = state.dehazeKey;
    }
    return true;
}

void computeClarityCacheKey(PhotoRenderState& state) {
    const RenderParams& renderParams = state.renderParams;
    state.clarityKey = 0;
    if (!(state.session || renderParams.clarityCache || renderParams.maskClarityCache || renderParams.textureV5Cache) || state.dehazeKey == 0) return;
    uint64_t h = fnvHashVal(state.dehazeKey, renderParams.atmosphere.dehaze);
    if (!mixPrecomputedDehazeKey(h, renderParams.precomputedDehaze.get())) return;
    h = fnvHashVal(h, hashLocalMaskStackBeforeClarityV5(renderParams.localMasks, usesBasicV5Controls(renderParams.processingVersion)));
    h = fnvHashVal(h, renderParams.highlights); h = fnvHashVal(h, renderParams.shadows);
    h = fnvHashVal(h, renderParams.contrast); h = fnvHashVal(h, renderParams.saturation);
    h = fnvHashVal(h, renderParams.toneCurve); h = fnvHashVal(h, renderParams.curveApplyToLuminosity);
    h = fnvHashVal(h, renderParams.toneControls); h = fnvHashVal(h, renderParams.hsl);
    h = fnvHashVal(h, renderParams.colorGrading);
    h = fnvHashVal(h, renderParams.bw.hash());
    h = fnvHashVal(h, renderParams.pointColor.hash());
    h = fnvHashVal(h, renderParams.selectiveColor.hash());
    h = fnvHashVal(h, renderParams.parametricCurve);
    h = fnvHashVal(h, renderParams.chromaDenoise);
    h = fnvHashVal(h, renderParams.noiseReduction);
    const auto custom = toneCurveGpuParameters(renderParams.customCurve);
    h = fnvHashVal(h, custom);
    for (const auto& cc : renderParams.channelCurves) {
        const auto ccP = toneCurveGpuParameters(cc);
        h = fnvHashVal(h, ccP);
    }
    state.clarityKey = h;
}

bool runResidentGpuClarityAnalysis(PhotoRenderState& state, uint32_t aw, uint32_t ah, size_t atmoCount, size_t clarityBytes) {
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    const bool basicV3Atmo = usesBasicV3Controls(state.renderParams.processingVersion);
    const uint32_t cRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(std::max(aw, ah) * 0.01))));
    const uint32_t medRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(cRadius / 8u)));
    auto getBuf = [&](__strong id<MTLBuffer> MetalPhotoSession::* slot, size_t bytes) -> id<MTLBuffer> {
        return session ? acquireMetalBuffer(context.device, session->*slot, bytes, state.budget)
                       : makeBuffer(context.device, bytes);
    };
    id<MTLBuffer> analysisBuf = getBuf(&MetalPhotoSession::atmoAnalysisBuf, atmoCount * sizeof(RGB));
    id<MTLBuffer> darkBuf = getBuf(&MetalPhotoSession::atmoDarkBuf, atmoCount * sizeof(float));
    id<MTLBuffer> lumaBuf = getBuf(&MetalPhotoSession::atmoLumaBuf, atmoCount * sizeof(float));
    id<MTLBuffer> tmp1Buf = getBuf(&MetalPhotoSession::atmoTmp1Buf, atmoCount * sizeof(float));
    id<MTLBuffer> tmp4ABuf = getBuf(&MetalPhotoSession::atmoTmp4ABuf, atmoCount * sizeof(float) * 4u);
    id<MTLBuffer> tmp4BBuf = getBuf(&MetalPhotoSession::atmoTmp4BBuf, atmoCount * sizeof(float) * 4u);
    state.clarityFieldBuffer = getBuf(&MetalPhotoSession::clarityFieldBuf, clarityBytes);
    if (!analysisBuf || !darkBuf || !lumaBuf || !tmp1Buf || !tmp4ABuf || !tmp4BBuf || !state.clarityFieldBuffer)
        return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to allocate Metal GPU clarity buffers");
    AtmoFieldGpuParams ap{};
    ap.srcWidth = state.processingWidth; ap.srcHeight = state.processingHeight;
    ap.aw = aw; ap.ah = ah; ap.radius = medRadius; ap.basicV3 = basicV3Atmo ? 1u : 0u;
    ap.epsilon = basicV3Atmo ? 0.02f : 0.001f; ap.totalPixels = static_cast<uint32_t>(atmoCount);
    if (!dispatch1D(state.activeEnc, context.atmoAnalysisImagePipeline, ap, {state.current, analysisBuf, darkBuf, lumaBuf}, atmoCount))
        return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to encode Metal GPU clarity analysis pass");
    id<MTLBuffer> mediumBuf = lumaBuf;
    if (!basicV3Atmo) {
        if (!dispatch1D(state.activeEnc, context.atmoBoxMean1HPipeline, ap, {lumaBuf, tmp1Buf}, atmoCount) ||
            !dispatch1D(state.activeEnc, context.atmoBoxMean1VPipeline, ap, {tmp1Buf, darkBuf}, atmoCount))
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to encode Metal GPU clarity medium pass");
        mediumBuf = darkBuf;
    }
    ap.radius = cRadius;
    if (!dispatch1D(state.activeEnc, context.atmoSelfGuidedCoeffPipeline, ap, {mediumBuf, tmp4ABuf}, atmoCount) ||
        !dispatch1D(state.activeEnc, context.atmoSelfGuidedVCoeffPipeline, ap, {tmp4ABuf, tmp4BBuf}, atmoCount) ||
        !dispatch1D(state.activeEnc, context.atmoBoxMean4HVecPipeline, ap, {tmp4BBuf, tmp4ABuf}, atmoCount) ||
        !dispatch1D(state.activeEnc, context.atmoPackClarityFieldPipeline, ap, {mediumBuf, tmp4ABuf, tmp4BBuf, state.clarityFieldBuffer}, atmoCount))
        return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to encode Metal GPU clarity guided passes");

    state.clarityParamsTemplate = {};
    state.clarityParamsTemplate.flags[0] = basicV3Atmo ? 1u : 0u;
    state.clarityParamsTemplate.flags[1] = aw;
    state.clarityParamsTemplate.flags[2] = ah;
    if (session) {
        session->clarityGpuKey = state.clarityKey;
        session->clarityParamsCache = state.clarityParamsTemplate;
    }
    if (state.renderParams.clarityCache) {
        ++state.renderParams.clarityCache->builds;
        state.builtGpuClarity = true;
        state.builtClarityAw = aw;
        state.builtClarityAh = ah;
        state.builtClarityKey = state.clarityKey;
    }
    return true;
}

bool encodeResidentFilmOpticsProxy(
    PhotoRenderState& state,
    id<MTLBuffer> excessBuf,
    id<MTLBuffer> tmpBuf,
    id<MTLBuffer> coreBuf,
    id<MTLBuffer> glowBuf,
    bool isBloom,
    float thresh,
    const FilmOpticsProxyGeometry& geom,
    size_t dstGlowOffset
) {
    MetalContext& context = *state.context;
    const uint32_t outW = static_cast<uint32_t>(geom.proxyWidth);
    const uint32_t outH = static_cast<uint32_t>(geom.proxyHeight);
    const uint32_t ch = isBloom ? 3u : 1u;
    const size_t totalPx = size_t(outW) * size_t(outH);
    FilmOpticsGpuParams dp{};
    dp.width = state.processingWidth; dp.height = state.processingHeight;
    dp.proxyWidth = outW; dp.proxyHeight = outH;
    dp.rows = outH;
    dp.channelCount = ch;
    dp.halationThresholdNorm = thresh;
    dp.bloomThresholdNorm = thresh;
    if (!dispatchFilmOpticsKernel(state.activeEnc, context.filmOpticsDownsamplePipeline, dp,
            state.current, 0, excessBuf, 0, nil, 0, totalPx)) {
        return false;
    }
    FilmOpticsGpuParams p1{};
    p1.proxyWidth = outW; p1.proxyHeight = outH;
    p1.blurRadiusPx = static_cast<uint32_t>(geom.coreRadiusPx);
    p1.channelCount = ch; p1.passFlags = 0u;
    p1.proxySigma = geom.coreSigma; p1.coreWeight = 0.40f; p1.tailWeight = 0.60f;
    FilmOpticsGpuParams p2{};
    p2.proxyWidth = outW; p2.proxyHeight = outH;
    p2.blurRadiusPx = static_cast<uint32_t>(geom.tailRadiusPx);
    p2.channelCount = ch; p2.passFlags = 1u;
    p2.proxySigma = geom.tailSigma; p2.coreWeight = 0.40f; p2.tailWeight = 0.60f;
    return dispatchFilmOpticsKernel(state.activeEnc, context.filmOpticsBlurHPipeline, p1,
               excessBuf, 0, tmpBuf, 0, nil, 0, totalPx) &&
           dispatchFilmOpticsKernel(state.activeEnc, context.filmOpticsBlurVPipeline, p1,
               tmpBuf, 0, coreBuf, 0, context.filmOpticsDummyBuffer, 0, totalPx) &&
           dispatchFilmOpticsKernel(state.activeEnc, context.filmOpticsBlurHPipeline, p2,
               coreBuf, 0, tmpBuf, 0, nil, 0, totalPx) &&
           dispatchFilmOpticsKernel(state.activeEnc, context.filmOpticsBlurVPipeline, p2,
               tmpBuf, 0, glowBuf, dstGlowOffset, coreBuf, 0, totalPx);
}

}

bool dispatchSpatialKernel(
    id<MTLComputeCommandEncoder> encoder,
    id<MTLComputePipelineState> pipeline,
    const SpatialGpuParams& sp,
    id<MTLBuffer> source,
    id<MTLBuffer> destination,
    id<MTLBuffer> auxBuffer,
    id<MTLBuffer> fieldBuffer
) {
    static_assert(sizeof(SpatialGpuParams) <= 4096, "SpatialGpuParams must fit in Metal setBytes limit");
    const size_t count = size_t(sp.width) * size_t(sp.rows);
    if (!encoder || !pipeline || !source || !destination || !auxBuffer || !fieldBuffer || count == 0) {
        return false;
    }
    const NSUInteger maxThreads = pipeline.maxTotalThreadsPerThreadgroup;
    if (maxThreads == 0) return false;
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&sp length:sizeof(sp) atIndex:0];
    [encoder setBuffer:source offset:0 atIndex:1];
    [encoder setBuffer:destination offset:0 atIndex:2];
    [encoder setBuffer:auxBuffer offset:0 atIndex:3];
    [encoder setBuffer:fieldBuffer offset:0 atIndex:4];
    const NSUInteger threadgroup = std::min<NSUInteger>(256, maxThreads);
    [encoder dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(count), 1, 1)
        threadsPerThreadgroup:MTLSizeMake(threadgroup, 1, 1)];
    return true;
}

bool dispatchEffectsKernel(
    id<MTLComputeCommandEncoder> encoder,
    id<MTLComputePipelineState> pipeline,
    const PhotoEffectsParams& values,
    id<MTLBuffer> source,
    id<MTLBuffer> destination,
    size_t count
) {
    static_assert(sizeof(PhotoEffectsParams) <= 4096, "PhotoEffectsParams must fit in Metal setBytes limit");
    if (!encoder || !pipeline || !source || !destination || count == 0) return false;
    const NSUInteger maxThreads = pipeline.maxTotalThreadsPerThreadgroup;
    if (maxThreads == 0) return false;
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&values length:sizeof(values) atIndex:0];
    [encoder setBuffer:source offset:0 atIndex:1];
    [encoder setBuffer:destination offset:0 atIndex:2];
    const NSUInteger threadgroup = std::min<NSUInteger>(256, maxThreads);
    [encoder dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(count), 1, 1)
        threadsPerThreadgroup:MTLSizeMake(threadgroup, 1, 1)];
    return true;
}

bool dispatchFilmOpticsKernel(
    id<MTLComputeCommandEncoder> encoder,
    id<MTLComputePipelineState> pipeline,
    const FilmOpticsGpuParams& fp,
    id<MTLBuffer> source,
    size_t sourceOffset,
    id<MTLBuffer> destination,
    size_t destinationOffset,
    id<MTLBuffer> auxBuffer,
    size_t auxOffset,
    size_t count
) {
    static_assert(sizeof(FilmOpticsGpuParams) <= 4096, "FilmOpticsGpuParams must fit in Metal setBytes limit");
    if (!encoder || !pipeline || !source || !destination || count == 0) return false;
    const NSUInteger maxThreads = pipeline.maxTotalThreadsPerThreadgroup;
    if (maxThreads == 0) return false;
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&fp length:sizeof(fp) atIndex:0];
    [encoder setBuffer:source offset:sourceOffset atIndex:1];
    [encoder setBuffer:destination offset:destinationOffset atIndex:2];
    if (auxBuffer != nil) {
        [encoder setBuffer:auxBuffer offset:auxOffset atIndex:3];
    }
    const NSUInteger threadgroup = std::min<NSUInteger>(256, maxThreads);
    [encoder dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(count), 1, 1)
        threadsPerThreadgroup:MTLSizeMake(threadgroup, 1, 1)];
    return true;
}

bool encodeResidentDehaze(PhotoRenderState& state) {
    computeDehazeCacheKey(state);
    if (!state.dehazeActive) return true;
    const RenderParams& renderParams = state.renderParams;
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    if (!state.hasPreDehaze) {
        const double scale = std::min(1.0, 1024.0 / std::max(1, std::max(state.diagSrcW, state.diagSrcH)));
        const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(state.diagSrcW * scale))));
        const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(state.diagSrcH * scale))));
        const size_t atmoCount = static_cast<size_t>(aw) * static_cast<size_t>(ah);
        const size_t dehazeBytes = (((atmoCount * 3u + 4u) + 1u) & ~size_t(1u)) * sizeof(float);
        const bool dehazeHit = session && state.dehazeKey != 0 &&
            session->dehazeGpuKey == state.dehazeKey && session->dehazeFieldBuf != nil &&
            session->dehazeFieldBuf.length >= dehazeBytes;
        const bool v5Atmo = usesBasicV5Controls(renderParams.processingVersion);
        const bool cpuDehazeCacheHit = !dehazeHit && renderParams.dehazeCache && state.dehazeKey != 0 &&
            renderParams.dehazeCache->processingVersion == renderParams.processingVersion &&
            renderParams.dehazeCache->targetGamut == static_cast<TargetGamut>(state.workParams.targetGamut) &&
            renderParams.dehazeCache->fingerprint == state.dehazeKey &&
            renderParams.dehazeCache->width == static_cast<int>(aw) &&
            renderParams.dehazeCache->height == static_cast<int>(ah) &&
            renderParams.dehazeCache->slope.size() == atmoCount &&
            renderParams.dehazeCache->intercept.size() == atmoCount &&
            (v5Atmo || renderParams.dehazeCache->variance.size() == atmoCount);
        if (dehazeHit) {
            state.dehazeFieldBuffer = session->dehazeFieldBuf;
            state.dehazeParamsTemplate = session->dehazeParamsCache;
        } else if (cpuDehazeCacheHit) {
            std::vector<float> dehazeData;
            packDehazeAnalysisBuffer(*renderParams.dehazeCache, dehazeData, state.dehazeParamsTemplate);
            state.dehazeFieldBuffer = acquireFloatBuffer(
                context.device, session ? &session->dehazeFieldBuf : nullptr, dehazeData, state.budget);
            if (!state.dehazeFieldBuffer) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to upload cached Metal dehaze field buffer");
            }
            if (session) {
                session->dehazeGpuKey = state.dehazeKey;
                session->dehazeParamsCache = state.dehazeParamsTemplate;
            }
        } else if (!runResidentGpuDehazeAnalysis(state, aw, ah, atmoCount, dehazeBytes)) {
            return false;
        }
    }
    if (renderParams.atmosphere.dehaze != 0.0f) {
        auto sp = state.dehazeParamsTemplate;
        sp.width = state.processingWidth; sp.height = state.processingHeight;
        sp.rowOffset = 0; sp.rows = state.processingHeight;
        sp.srcRowOffset = 0; sp.auxRowOffset = 0;
        sp.bandDims[0] = state.processingHeight; sp.bandDims[1] = state.processingHeight;
        fillSpatialDehazeV5Params(renderParams.atmosphere.dehaze, static_cast<TargetGamut>(state.workParams.targetGamut), sp);
        fillRoiNormalizedRect(renderParams.roiMap, sp.roiRect);
        if (!dispatchSpatialKernel(state.activeEnc, context.dehazePipeline, sp,
                state.current, state.next, state.current, state.dehazeFieldBuffer)) {
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError,
                "Failed to encode Metal dehaze pass");
        }
        std::swap(state.current, state.next);
    }
    if (state.maskDehazeV5Active) {
        return encodeMetalPostLookV5Masks(state, state.activeEnc,
            state.processingWidth, state.processingHeight, 0u, state.processingHeight,
            true, LocalMaskPostLookV5Kind::Dehaze, state.current, state.next);
    }
    return true;
}

bool encodeResidentClarity(PhotoRenderState& state) {
    computeClarityCacheKey(state);
    if (!state.clarityActive) return true;
    const RenderParams& renderParams = state.renderParams;
    if (usesBasicV5Controls(renderParams.processingVersion)) return encodeResidentClarityV5(state);
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    if (!state.hasPreClarity) {
        const double scale = std::min(1.0, 1024.0 / std::max(1, std::max(state.diagSrcW, state.diagSrcH)));
        const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(state.diagSrcW * scale))));
        const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(state.diagSrcH * scale))));
        const size_t atmoCount = static_cast<size_t>(aw) * static_cast<size_t>(ah);
        const size_t clarityBytes = atmoCount * 2u * sizeof(float);
        const bool clarityHit = session && state.clarityKey != 0 &&
            session->clarityGpuKey == state.clarityKey && session->clarityFieldBuf != nil &&
            session->clarityFieldBuf.length >= clarityBytes;
        const bool cpuClarityCacheHit = !clarityHit && renderParams.clarityCache && state.clarityKey != 0 &&
            renderParams.clarityCache->fingerprint == state.clarityKey &&
            renderParams.clarityCache->width == static_cast<int>(aw) &&
            renderParams.clarityCache->height == static_cast<int>(ah) &&
            renderParams.clarityCache->medium.size() == atmoCount &&
            renderParams.clarityCache->residual.size() == atmoCount;
        if (clarityHit) {
            state.clarityFieldBuffer = session->clarityFieldBuf;
            state.clarityParamsTemplate = session->clarityParamsCache;
        } else if (cpuClarityCacheHit) {
            std::vector<float> clarityData;
            packClarityFieldBuffer(*renderParams.clarityCache, clarityData, state.clarityParamsTemplate);
            state.clarityFieldBuffer = acquireFloatBuffer(
                context.device, session ? &session->clarityFieldBuf : nullptr, clarityData, state.budget);
            if (!state.clarityFieldBuffer) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to upload cached Metal clarity field buffer");
            }
            if (session) {
                session->clarityGpuKey = state.clarityKey;
                session->clarityParamsCache = state.clarityParamsTemplate;
            }
        } else if (!runResidentGpuClarityAnalysis(state, aw, ah, atmoCount, clarityBytes)) {
            return false;
        }
    }
    auto sp = state.clarityParamsTemplate;
    sp.width = state.processingWidth;
    sp.height = state.processingHeight;
    sp.rowOffset = 0;
    sp.rows = state.processingHeight;
    sp.srcRowOffset = 0;
    sp.auxRowOffset = 0;
    sp.bandDims[0] = state.processingHeight;
    sp.bandDims[1] = state.processingHeight;
    sp.strength = renderParams.atmosphere.clarity;
    fillRoiNormalizedRect(renderParams.roiMap, sp.roiRect);
    if (!dispatchSpatialKernel(state.activeEnc, context.clarityPipeline, sp,
            state.current, state.next, state.current, state.clarityFieldBuffer)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal clarity pass");
    }
    std::swap(state.current, state.next);
    return true;
}

static bool encodeMetalBuildTexV5Field(
    PhotoRenderState& state, id<MTLComputeCommandEncoder> encoder, id<MTLBuffer> srcBuf,
    uint32_t srcW, uint32_t srcH, int32_t originX, int32_t originY, bool allowCache, uint64_t cacheKey,
    __strong id<MTLBuffer>& outFieldBuf, uint32_t& outGridW, uint32_t& outGridH, int32_t& outGx0, int32_t& outGy0
) {
    MetalContext& context = *state.context; MetalPhotoSession* session = state.session;
    const int s = std::max(1, state.texV5Grid.s), q = std::max(1, state.texV5Grid.q);
    auto floorDiv = [](int a, int b) noexcept -> int { const int d = a / b, r = a % b; return (r != 0 && ((r < 0) != (b < 0))) ? (d - 1) : d; };
    outGx0 = floorDiv(originX, s); outGy0 = floorDiv(originY, s);
    outGridW = static_cast<uint32_t>(std::max(1, floorDiv(originX + static_cast<int>(srcW) - 1, s) + 1 - outGx0));
    outGridH = static_cast<uint32_t>(std::max(1, floorDiv(originY + static_cast<int>(srcH) - 1, s) + 1 - outGy0));
    const size_t gridCount = static_cast<size_t>(outGridW) * static_cast<size_t>(outGridH);
    const size_t vec4Bytes = gridCount * 4u * sizeof(float);
    const size_t fieldBytes = (((gridCount * 5u) + 1u) & ~size_t(1u)) * sizeof(float);
    if (allowCache && session && cacheKey != 0 && session->texV5GpuKey == cacheKey && session->texV5FieldBuf != nil &&
        session->texV5FieldBuf.length >= fieldBytes && session->texV5GridW == outGridW && session->texV5GridH == outGridH &&
        session->texV5Gx0 == outGx0 && session->texV5Gy0 == outGy0) { outFieldBuf = session->texV5FieldBuf; return true; }
    auto getS = [&](__strong id<MTLBuffer> MetalPhotoSession::* slot, size_t bytes) -> id<MTLBuffer> {
        return (allowCache && session) ? acquireMetalBuffer(context.device, session->*slot, bytes, state.budget) : makeBuffer(context.device, bytes);
    };
    id<MTLBuffer> clA = getS(&MetalPhotoSession::atmoTmp4ABuf, vec4Bytes), clB = getS(&MetalPhotoSession::atmoTmp4BBuf, vec4Bytes);
    id<MTLBuffer> l2A = getS(&MetalPhotoSession::atmoDarkBuf, gridCount * sizeof(float)), l2B = getS(&MetalPhotoSession::atmoLumaBuf, gridCount * sizeof(float));
    outFieldBuf = (allowCache && session) ? acquireMetalBuffer(context.device, session->texV5FieldBuf, fieldBytes, state.budget) : makeBuffer(context.device, fieldBytes);
    if (!clA || !clB || !l2A || !l2B || !outFieldBuf)
        return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to allocate Metal BasicV5 texture field buffers");
    AtmoFieldGpuParams ap{};
    ap.srcWidth = srcW; ap.srcHeight = srcH; ap.aw = outGridW; ap.ah = outGridH; ap.radius = static_cast<uint32_t>(q);
    ap.basicV3 = (static_cast<uint32_t>(s) & 0xFFu) | ((state.workParams.targetGamut & 3u) << 8u);
    ap.pad0 = static_cast<uint32_t>(originX); ap.topCount = static_cast<uint32_t>(originY);
    ap.numGroups = static_cast<uint32_t>(outGx0); ap.epsilon = static_cast<float>(outGy0); ap.totalPixels = static_cast<uint32_t>(gridCount);
    if (!dispatch1D(encoder, context.atmoTexV5DownsamplePipeline, ap, {srcBuf, clA, l2A}, gridCount) ||
        !dispatch1D(encoder, context.atmoTexV5BoxHPipeline, ap, {clA, l2A, clB, l2B}, gridCount) ||
        !dispatch1D(encoder, context.atmoTexV5VarPrepVPipeline, ap, {clB, l2B, clA, l2A}, gridCount) ||
        !dispatch1D(encoder, context.atmoTexV5FinalHPipeline, ap, {clA, l2A, clB, l2B}, gridCount) ||
        !dispatch1D(encoder, context.atmoTexV5FinalVPipeline, ap, {clB, l2B, outFieldBuf}, gridCount))
        return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to encode Metal BasicV5 texture field passes");
    if (session) ++session->texV5FieldBuilds;
    if (state.renderParams.textureV5Cache) ++state.renderParams.textureV5Cache->builds;
    if (allowCache && session && cacheKey != 0) {
        session->texV5GpuKey = cacheKey; session->texV5GridW = outGridW; session->texV5GridH = outGridH; session->texV5Gx0 = outGx0; session->texV5Gy0 = outGy0;
    }
    return true;
}

bool encodeMetalTextureV5Stage(
    PhotoRenderState& state, id<MTLComputeCommandEncoder> encoder,
    uint32_t workWidth, uint32_t workHeight, uint32_t workRowOffset, uint32_t bandRows,
    bool allowCache, __strong id<MTLBuffer>& current, __strong id<MTLBuffer>& next
) {
    if (!state.textureActive || !state.texV5Grid.active) return true;
    const RenderParams& renderParams = state.renderParams;
    const auto [roiOx, roiOy] = resolveTextureV5OriginPx(static_cast<int>(workWidth), static_cast<int>(workHeight), renderParams.roiMap);
    const int32_t bandOriginY = roiOy + static_cast<int32_t>(workRowOffset);
    uint64_t cacheKey = 0;
    if (allowCache && state.session && renderParams.intent == RenderIntent::Preview && state.clarityKey != 0) {
        uint64_t h = fnvHashVal(fnvHashVal(state.clarityKey, renderParams.atmosphere.clarity),
            hashLocalMaskStackBeforeTextureV5(renderParams.localMasks, true));
        if (mixPrecomputedClarityKey(h, renderParams.precomputedClarity.get()) &&
            mixPrecomputedClarityKey(h, renderParams.precomputedMaskClarity.get())) {
            cacheKey = fnvHashVal(fnvHashVal(fnvHashVal(fnvHashVal(fnvHashVal(
                h, state.texV5Grid.s), state.texV5Grid.q), roiOx), bandOriginY), state.workParams.targetGamut);
        }
    }
    const bool useCache = (cacheKey != 0);
    if (renderParams.atmosphere.texture != 0.0f) {
        id<MTLBuffer> fieldBuf = nil; uint32_t gw = 0, gh = 0; int32_t gx0 = 0, gy0 = 0;
        if (!encodeMetalBuildTexV5Field(state, encoder, current, workWidth, bandRows, roiOx, bandOriginY, useCache, cacheKey, fieldBuf, gw, gh, gx0, gy0)) return false;
        SpatialGpuParams sp{};
        sp.width = workWidth; sp.height = workHeight; sp.rowOffset = workRowOffset; sp.rows = bandRows;
        sp.srcRowOffset = workRowOffset; sp.auxRowOffset = workRowOffset; sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
        sp.strength = textureV5Gain(renderParams.atmosphere.texture);
        sp.flags[0] = (state.workParams.targetGamut & 3u) | ((static_cast<uint32_t>(state.texV5Grid.s) & 0xFFu) << 4u);
        sp.flags[1] = gw; sp.flags[2] = gh; sp.flags[3] = 0u;
        sp.airlight[0] = static_cast<float>(roiOx); sp.airlight[1] = static_cast<float>(roiOy);
        sp.airlight[2] = static_cast<float>(gx0); sp.airlight[3] = static_cast<float>(gy0);
        if (!dispatchSpatialKernel(encoder, state.context->textureV5ApplyPipeline, sp, current, next, current, fieldBuf))
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to encode Metal BasicV5 texture apply pass");
        std::swap(current, next);
    }
    if (state.maskTextureV5Active) {
        id<MTLBuffer> fieldBuf = nil; uint32_t gw = 0, gh = 0; int32_t gx0 = 0, gy0 = 0;
        if (!encodeMetalBuildTexV5Field(state, encoder, current, workWidth, bandRows, roiOx, bandOriginY,
                useCache && (renderParams.atmosphere.texture == 0.0f), cacheKey, fieldBuf, gw, gh, gx0, gy0)) return false;
        const LocalMaskDehazeV5GpuContext texCtx = LocalMaskDehazeV5GpuContext::makeTexture(
            gw, gh, state.texV5Grid.s, gx0, gy0, roiOx, bandOriginY, static_cast<TargetGamut>(state.workParams.targetGamut), false, false);
        if (!encodeMetalPostLookV5Masks(state, encoder, workWidth, workHeight, workRowOffset, bandRows,
                false, LocalMaskPostLookV5Kind::Texture, current, next, fieldBuf, &texCtx)) return false;
    }
    return true;
}

bool encodeResidentTexture(PhotoRenderState& state) {
    if (!state.textureActive) return true;
    if (usesBasicV5Controls(state.renderParams.processingVersion)) {
        return encodeMetalTextureV5Stage(state, state.activeEnc,
            state.processingWidth, state.processingHeight, 0u, state.processingHeight,
            state.renderParams.intent == RenderIntent::Preview, state.current, state.next);
    }
    auto sp = makeBaseSpatialParams(state);
    sp.strength = state.renderParams.atmosphere.texture;
    fillSpatialGaussianWeights(state.texSigma, 12, sp);
    if (!dispatchSpatialKernel(state.activeEnc, state.context->textureBlurHPipeline, sp,
            state.current, state.aux1, state.current, state.dummyFieldBuffer) ||
        !dispatchSpatialKernel(state.activeEnc, state.context->textureApplyVPipeline, sp,
            state.current, state.next, state.aux1, state.dummyFieldBuffer)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal texture pass");
    }
    std::swap(state.current, state.next);
    return true;
}

bool encodeResidentFilmOptics(PhotoRenderState& state) {
    if (!state.filmOpticsActive) return true;
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    const RenderParams& renderParams = state.renderParams;
    if (state.hasPreFilmOptics) {
        if (state.preFilmOpticsGlow != nil &&
            (state.preFilmOpticsComp.halProxyWidth > 0u || state.preFilmOpticsComp.bloomProxyWidth > 0u)) {
            auto comp = state.preFilmOpticsComp;
            comp.width = state.processingWidth;
            comp.height = state.processingHeight;
            comp.rowOffset = 0u;
            comp.rows = state.processingHeight;
            if (usesSceneGamutCompression(renderParams.processingVersion)) comp.passFlags |= 2u;
            fillRoiNormalizedRect(renderParams.roiMap, comp.roiRect);
            if (!dispatchFilmOpticsKernel(state.activeEnc, context.filmOpticsCompositePipeline, comp,
                    state.current, 0, state.next, 0, state.preFilmOpticsGlow, 0, state.processingCount)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to encode Metal precomputed film optics composite pass");
            }
            std::swap(state.current, state.next);
        }
        return true;
    }

    const auto& opt = renderParams.filmOptics;
    const bool hasHal = opt.halationAmount > 0.0f;
    const bool hasBloom = opt.bloomAmount > 0.0f;
    const auto halGeom = hasHal
        ? computeFilmOpticsProxyGeometry(static_cast<int>(state.processingWidth), static_cast<int>(state.processingHeight), opt.halationRadius, false, 1024)
        : FilmOpticsProxyGeometry{};
    const auto bloomGeom = hasBloom
        ? computeFilmOpticsProxyGeometry(static_cast<int>(state.processingWidth), static_cast<int>(state.processingHeight), opt.bloomRadius, true, 1024)
        : FilmOpticsProxyGeometry{};
    const size_t halBytes = hasHal ? size_t(halGeom.proxyWidth) * size_t(halGeom.proxyHeight) * sizeof(float) : 0u;
    const size_t bloomBytes = hasBloom ? size_t(bloomGeom.proxyWidth) * size_t(bloomGeom.proxyHeight) * 3u * sizeof(float) : 0u;
    // 256-byte offset alignment keeps setBuffer:offset: valid across both Apple Silicon and Intel/AMD Metal GPUs.
    const size_t bloomOffsetBytes = (hasHal && hasBloom) ? ((halBytes + 255u) & ~size_t(255u)) : 0u;
    const size_t glowBytes = hasBloom ? (bloomOffsetBytes + bloomBytes) : halBytes;
    const size_t scratchBytes = std::max(halBytes, bloomBytes);
    if (glowBytes > state.budget || scratchBytes > state.budget) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Film optics proxy buffer exceeds Metal buffer limit");
    }
    auto getBuf = [&](__strong id<MTLBuffer> MetalPhotoSession::* slot, size_t bytes) -> id<MTLBuffer> {
        return session ? acquireMetalBuffer(context.device, session->*slot, bytes, state.budget)
                       : makeBuffer(context.device, bytes);
    };
    id<MTLBuffer> glowBuf = getBuf(&MetalPhotoSession::foGlowBuf, glowBytes);
    id<MTLBuffer> excessBuf = getBuf(&MetalPhotoSession::foExcessBuf, scratchBytes);
    id<MTLBuffer> tmpBuf = getBuf(&MetalPhotoSession::foTmpBuf, scratchBytes);
    id<MTLBuffer> coreBuf = getBuf(&MetalPhotoSession::foCoreBuf, scratchBytes);
    if (!glowBuf || !excessBuf || !tmpBuf || !coreBuf) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to allocate Metal film optics proxy buffers");
    }
    if ((hasHal && !encodeResidentFilmOpticsProxy(state, excessBuf, tmpBuf, coreBuf, glowBuf, false,
            filmOpticsThresholdNorm(opt.halationThreshold), halGeom, 0u)) ||
        (hasBloom && !encodeResidentFilmOpticsProxy(state, excessBuf, tmpBuf, coreBuf, glowBuf, true,
            filmOpticsThresholdNorm(opt.bloomThreshold), bloomGeom, bloomOffsetBytes))) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal resident film optics proxy passes");
    }
    FilmOpticsGpuParams comp{};
    comp.width = state.processingWidth;
    comp.height = state.processingHeight;
    comp.rowOffset = 0u;
    comp.rows = state.processingHeight;
    comp.halProxyWidth = static_cast<uint32_t>(halGeom.proxyWidth);
    comp.halProxyHeight = static_cast<uint32_t>(halGeom.proxyHeight);
    comp.bloomProxyWidth = static_cast<uint32_t>(bloomGeom.proxyWidth);
    comp.bloomProxyHeight = static_cast<uint32_t>(bloomGeom.proxyHeight);
    comp.bloomOffsetFloats = static_cast<uint32_t>(bloomOffsetBytes / sizeof(float));
    comp.halationAmountNorm = filmOpticsAmountNorm(opt.halationAmount);
    comp.halationHueNorm = filmOpticsHueNorm(opt.halationHue);
    comp.bloomAmountNorm = filmOpticsAmountNorm(opt.bloomAmount);
    comp.passFlags = usesSceneGamutCompression(renderParams.processingVersion) ? 2u : 0u;
    fillRoiNormalizedRect(renderParams.roiMap, comp.roiRect);
    if (!dispatchFilmOpticsKernel(state.activeEnc, context.filmOpticsCompositePipeline, comp,
            state.current, 0, state.next, 0, glowBuf, 0, state.processingCount)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal film optics composite pass");
    }
    std::swap(state.current, state.next);
    return true;
}

bool encodeResidentSharpenAndEffects(PhotoRenderState& state) {
    MetalContext& context = *state.context;
    const RenderParams& renderParams = state.renderParams;
    if (state.sharpenV2Active) {
        auto spSharp = makeBaseSpatialParams(state);
        fillSpatialSharpenV2Params(renderParams.sharpening, renderParams.sharpenV2, spSharp,
            usesSceneGamutCompression(renderParams.processingVersion));
        fillSpatialGaussianWeights(state.sharpSigma, 9, spSharp);
        if (!dispatchSpatialKernel(state.activeEnc, context.sharpenPrepHPipeline, spSharp,
                state.current, state.aux1, state.current, state.dummyFieldBuffer) ||
            !dispatchSpatialKernel(state.activeEnc, context.sharpenPrepVPipeline, spSharp,
                state.aux1, state.aux2, state.aux1, state.dummyFieldBuffer)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal sharpen v2 prep pass");
        }
        id<MTLBuffer> sharpenAux = state.aux2;
        auto spApply = spSharp;
        if (state.sharpMaskRadius > 0u) {
            auto spMask = spSharp;
            fillSpatialGaussianWeights(0.5f * state.sharpSigma, 5, spMask);
            if (!dispatchSpatialKernel(state.activeEnc, context.sharpenMaskHPipeline, spMask,
                    state.aux2, state.aux1, state.aux2, state.dummyFieldBuffer)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to encode Metal sharpen v2 mask pass");
            }
            sharpenAux = state.aux1;
            spApply = spMask;
        }
        if (!dispatchSpatialKernel(state.activeEnc, context.sharpenApplyPipeline, spApply,
                state.current, state.next, sharpenAux, state.dummyFieldBuffer)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal sharpen v2 apply pass");
        }
        std::swap(state.current, state.next);
    } else if (renderParams.sharpening > 0.0f) {
        if (!runResidentPhotoStage(state, context.sharpenPipeline, nil)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal sharpen pass");
        }
    }

    if (renderParams.effects.active()) {
        float effRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
        fillRoiNormalizedRect(renderParams.roiMap, effRoiRect);
        const uint32_t effFullW = renderParams.roiMap.active()
            ? static_cast<uint32_t>(renderParams.roiMap.fullWidth) : 0u;
        const uint32_t effFullH = renderParams.roiMap.active()
            ? static_cast<uint32_t>(renderParams.roiMap.fullHeight) : 0u;
        auto fxOpts = renderParams.effects;
        if (usesSceneGamutCompression(renderParams.processingVersion)) {
            fxOpts.grainFormatPreset = static_cast<GrainFormatPreset>(
                static_cast<uint32_t>(fxOpts.grainFormatPreset) | 0x80000000u);
        }
        const PhotoEffectsParams values{
            state.processingWidth, state.processingHeight, fxOpts, 0u, state.processingHeight,
            effFullW, effFullH, effRoiRect[0], effRoiRect[1], effRoiRect[2], effRoiRect[3]
        };
        if (!dispatchEffectsKernel(state.activeEnc, context.effectsPipeline, values,
                state.current, state.next, state.processingCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal photo effects pass");
        }
        std::swap(state.current, state.next);
    }
    return true;
}

}

#endif
