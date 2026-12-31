#if defined(__APPLE__)

#include "backends/gpu/metal/metal_photo_internal.h"
#include "base/processing_cancellation.h"
#include "platform/host_page_size.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace sony2fuji::metal_photo {

void MetalPhotoSession::releaseSourceCache() noexcept {
    sourceBuffer = nil;
    sourceRevision = 0;
    sourceWidth = 0;
    sourceHeight = 0;
    sourceHostPtr = nullptr;
    lastSourceZeroCopy = false;
    sourceBufferIsZeroCopy = false;
    basicQuantilesKey = 0;
    basicQuantiles = {};
    dehazeGpuKey = 0;
    clarityGpuKey = 0;
    maskClarityGpuKey = 0;
    texV5GpuKey = 0;
    localMaskPrefixBuf = nil;
    localMaskBuildDescBuf = nil;
    localMaskBrushPool.clear();
}

void MetalPhotoSession::releasePreLookResidentOverlap() noexcept {
    workA = nil;
    workB = nil;
    aux1 = nil;
    aux2 = nil;
    resizeOut = nil;
    geomOut = nil;
    uint8Out = nil;
    spotHealDescBuf = nil;
    spotHealAuxBuf = nil;
    spotHealGpuKey = 0;
    localMaskDescBuf = nil;
    localMaskBuildDescBuf = nil;
    localMaskPrefixBuf = nil;
    localMaskWork0Buf = nil;
    localMaskWork1Buf = nil;
    localMaskAuxBuf = nil;
    localMaskWeightBuf = nil;
    localMaskDescHash = 0;
    localMaskDescNeedsSample = false;
    localMaskBrushPool.clear();
}

void MetalPhotoSession::releaseWorkspace() noexcept {
    workA = nil;
    workB = nil;
    aux1 = nil;
    aux2 = nil;
    resizeOut = nil;
    geomOut = nil;
    uint8Out = nil;
    basicFieldBuf = nil;
    basicBaseFieldBuf = nil;
    basicTmpBuf = nil;
    basicScratchBuf = nil;
    basicFieldGpuKey = 0;
    basicQuantilesKey = 0;
    basicQuantiles = {};
    basicFieldOwner.reset();
    dehazeFieldBuf = nil;
    dehazeGpuKey = 0;
    clarityFieldBuf = nil;
    clarityGpuKey = 0;
    maskClarityFieldBuf = nil;
    maskClarityGpuKey = 0;
    texV5FieldBuf = nil;
    texV5GpuKey = 0;
    atmoAnalysisBuf = nil;
    atmoDarkBuf = nil;
    atmoLumaBuf = nil;
    atmoTmp1Buf = nil;
    atmoTmp4ABuf = nil;
    atmoTmp4BBuf = nil;
    atmoHistBuf = nil;
    atmoStateBuf = nil;
    atmoPartialsBuf = nil;
    chromaLabBuf = nil;
    chromaAbBuf = nil;
    chromaDeltaBuf = nil;
    chromaCandBuf = nil;
    chromaTmp2Buf = nil;
    chromaTmp3Buf = nil;
    chromaScalarABuf = nil;
    chromaScalarBBuf = nil;
    chromaGuidedABuf = nil;
    chromaGuidedBBuf = nil;
    chromaPatchWorkBuf = nil;
    chromaTileNoiseBuf = nil;
    chromaProfileBuf = nil;
    foGlowBuf = nil;
    foExcessBuf = nil;
    foTmpBuf = nil;
    foCoreBuf = nil;
    spotHealDescBuf = nil;
    spotHealAuxBuf = nil;
    spotHealGpuKey = 0;
    localMaskDescBuf = nil;
    localMaskBuildDescBuf = nil;
    localMaskPrefixBuf = nil;
    localMaskWork0Buf = nil;
    localMaskWork1Buf = nil;
    localMaskAuxBuf = nil;
    localMaskWeightBuf = nil;
    localMaskDescHash = 0;
    localMaskDescNeedsSample = false;
    localMaskBrushPool.clear();
}

size_t MetalPhotoSession::sourceCacheBytes() const noexcept {
    return sourceBuffer != nil ? static_cast<size_t>(sourceBuffer.length) : 0u;
}

size_t MetalPhotoSession::workspaceBytes() const noexcept {
    auto len = [](id<MTLBuffer> b) noexcept -> size_t {
        return b != nil ? static_cast<size_t>(b.length) : 0u;
    };
    return len(workA) + len(workB) + len(aux1) + len(aux2) + len(resizeOut) + len(geomOut) + len(uint8Out) +
        len(basicFieldBuf) + len(basicBaseFieldBuf) + len(basicTmpBuf) + len(basicScratchBuf) +
        len(dehazeFieldBuf) + len(clarityFieldBuf) + len(maskClarityFieldBuf) + len(texV5FieldBuf) +
        len(atmoAnalysisBuf) + len(atmoDarkBuf) + len(atmoLumaBuf) + len(atmoTmp1Buf) +
        len(atmoTmp4ABuf) + len(atmoTmp4BBuf) + len(atmoHistBuf) + len(atmoStateBuf) + len(atmoPartialsBuf) +
        len(chromaLabBuf) + len(chromaAbBuf) + len(chromaDeltaBuf) + len(chromaCandBuf) +
        len(chromaTmp2Buf) + len(chromaTmp3Buf) + len(chromaScalarABuf) + len(chromaScalarBBuf) +
        len(chromaGuidedABuf) + len(chromaGuidedBBuf) + len(chromaPatchWorkBuf) +
        len(chromaTileNoiseBuf) + len(chromaProfileBuf) +
        len(foGlowBuf) + len(foExcessBuf) + len(foTmpBuf) + len(foCoreBuf) +
        len(spotHealDescBuf) + len(spotHealAuxBuf) +
        len(localMaskDescBuf) + len(localMaskBuildDescBuf) + len(localMaskPrefixBuf) +
        len(localMaskWork0Buf) + len(localMaskWork1Buf) + len(localMaskAuxBuf) + len(localMaskWeightBuf);
}

namespace {

bool prepareResidentSourceBuffer(PhotoRenderState& state) {
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    const GpuSourceSpan& inputSpan = state.inputSpan;
#if defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
    // MTLSimDevice proxies newBufferWithBytesNoCopy: via _xpc_shmem_create_with_prot,
    // which traps (_xpc_api_misuse) on posix_memalign/malloc-backed pages on iOS Simulator.
    const bool canZeroCopy = false;
#else
    const uintptr_t srcAddr = reinterpret_cast<uintptr_t>(inputSpan.pixels);
    const size_t ps = inputSpan.pageSize > 0 ? inputSpan.pageSize : hostPageSizeBytes();
    const bool canZeroCopy = inputSpan.owner != nullptr && ps > 0 && (srcAddr % ps) == 0 &&
        inputSpan.alignedBytes >= state.inputBytes && (inputSpan.alignedBytes % ps) == 0 &&
        inputSpan.alignedBytes <= state.budget;
#endif
    if (session && state.sourceRevision != 0 && session->sourceBuffer != nil &&
        session->sourceRevision == state.sourceRevision &&
        session->sourceWidth == state.inputWidth && session->sourceHeight == state.inputHeight &&
        session->sourceBuffer.length >= state.inputBytes &&
        (!canZeroCopy || session->sourceHostPtr == inputSpan.pixels)) {
        state.srcBuf = session->sourceBuffer;
        return true;
    }

    id<MTLBuffer> srcBuf = nil;
    bool usedZeroCopy = false;
    if (canZeroCopy) {
        auto* ownerCopy = new std::shared_ptr<const void>(inputSpan.owner);
        srcBuf = [context.device newBufferWithBytesNoCopy:const_cast<RGB*>(inputSpan.pixels)
                                                  length:inputSpan.alignedBytes
                                                 options:MTLResourceStorageModeShared
                                             deallocator:^(void*, NSUInteger) { delete ownerCopy; }];
        if (srcBuf) {
            usedZeroCopy = true;
        } else {
            delete ownerCopy;
        }
    }
    if (!srcBuf) {
        if (session) {
            session->sourceRevision = 0;
            if (session->sourceBufferIsZeroCopy) {
                session->sourceBuffer = nil;
                session->sourceHostPtr = nullptr;
                session->sourceBufferIsZeroCopy = false;
            }
            srcBuf = acquireMetalBuffer(context.device, session->sourceBuffer, state.inputBytes, state.budget);
        } else {
            srcBuf = makeBuffer(context.device, state.inputBytes);
        }
        if (!srcBuf) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to allocate Metal resident source buffer");
        }
        std::memcpy(srcBuf.contents, inputSpan.pixels, state.inputBytes);
    }
    if (session) {
        session->sourceBuffer = srcBuf;
        session->lastSourceZeroCopy = usedZeroCopy;
        session->sourceBufferIsZeroCopy = usedZeroCopy;
        session->sourceHostPtr = usedZeroCopy ? inputSpan.pixels : nullptr;
        ++session->sourceUploads;
        if (state.sourceRevision != 0) {
            session->sourceRevision = state.sourceRevision;
            session->sourceWidth = state.inputWidth;
            session->sourceHeight = state.inputHeight;
        } else {
            session->sourceRevision = 0;
            session->sourceWidth = 0;
            session->sourceHeight = 0;
        }
    }
    state.srcBuf = srcBuf;
    return true;
}

bool allocateResidentWorkBuffers(PhotoRenderState& state) {
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    const bool needAux1 = state.textureActive || state.sharpenV2Active;
    const bool needAux2 = state.sharpenV2Active;
    state.workA = session ? acquireMetalBuffer(context.device, session->workA, state.workBytes, state.budget)
                          : makeBuffer(context.device, state.workBytes);
    state.workB = session ? acquireMetalBuffer(context.device, session->workB, state.workBytes, state.budget)
                          : makeBuffer(context.device, state.workBytes);
    state.aux1 = needAux1
        ? (session ? acquireMetalBuffer(context.device, session->aux1, state.workBytes, state.budget)
                   : makeBuffer(context.device, state.workBytes))
        : nil;
    state.aux2 = needAux2
        ? (session ? acquireMetalBuffer(context.device, session->aux2, state.workBytes, state.budget)
                   : makeBuffer(context.device, state.workBytes))
        : nil;
    if (!state.workA || !state.workB || (needAux1 && !state.aux1) || (needAux2 && !state.aux2)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to allocate Metal resident working buffers");
    }
    return true;
}

void computeSourceFingerprint(PhotoRenderState& state) {
    state.sourceFingerprint = state.sourceRevision;
    if (state.sourceFingerprint == 0 && (state.buildBasicFieldOnGpu || state.dehazeActive || state.clarityActive || state.textureActive)) {
        uint64_t fp = 14695981039346656037ull;
        fp = fnvHashVal(fp, state.inputWidth);
        fp = fnvHashVal(fp, state.inputHeight);
        const size_t step = state.inputCount <= 65536u ? 1u : std::max<size_t>(1u, state.inputCount / 4096u);
        for (size_t i = 0; i < state.inputCount; i += step) {
            fp = fnvHashVal(fp, state.inputSpan.pixels[i]);
        }
        if (state.inputCount > 0) {
            fp = fnvHashVal(fp, state.inputSpan.pixels[state.inputCount - 1u]);
        }
        if (fp == 0) fp = 1u;
        state.sourceFingerprint = fp;
    }
}

}

bool ensureResidentEncoder(PhotoRenderState& state) {
    if (state.activeEnc) return true;
    checkProcessingCancellation();
    state.activeCmd = [state.context->queue commandBuffer];
    if (!state.activeCmd) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to create Metal command buffer");
    }
    state.activeEnc = [state.activeCmd computeCommandEncoder];
    if (!state.activeEnc) {
        state.activeCmd = nil;
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to create Metal compute encoder");
    }
    return true;
}

void abortResidentEncoder(PhotoRenderState& state) {
    // 命令缓冲未提交就被丢弃：前缀构建和扩容拷贝都没有执行，整池作废。
    if (state.activeCmd && state.session) state.session->localMaskBrushPool.clear();
    if (state.activeEnc) {
        [state.activeEnc endEncoding];
        state.activeEnc = nil;
    }
    state.activeCmd = nil;
}

bool flushResidentCommand(PhotoRenderState& state, bool checkDcp) {
    if (!state.activeCmd) return true;
    if (state.activeEnc) {
        [state.activeEnc endEncoding];
        state.activeEnc = nil;
    }
    id<MTLCommandBuffer> cmd = state.activeCmd;
    state.activeCmd = nil;
    [cmd commit];
    [cmd waitUntilCompleted];
    if (state.session) {
        ++state.session->commandBuffers;
        if (cmd.status == MTLCommandBufferStatusCompleted) state.session->localMaskBrushPool.confirmFrame();
        else state.session->localMaskBrushPool.clear();
    }
    if (cmd.status != MTLCommandBufferStatusCompleted ||
        (checkDcp && state.useDcp && *static_cast<const uint32_t*>(state.invalid.contents) != 0)) {
        const char* detail = cmd.error ? cmd.error.localizedDescription.UTF8String : nullptr;
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            detail && *detail ? detail : "Metal command buffer execution failed");
    }
    return true;
}

bool runGpuBuildBasicField(
    PhotoRenderState& state,
    id<MTLBuffer> fieldSrcBuf,
    uint32_t fieldSrcW,
    uint32_t fieldSrcH,
    const ColorConverter::Matrix3x3& mat,
    const RGB& unitWbArg,
    float scalarExpArg,
    bool allowCache
) {
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    const uint32_t fieldW = std::min(fieldSrcW, state.gpuBasicFieldW);
    const uint32_t fieldH = std::min(fieldSrcH, state.gpuBasicFieldH);
    const size_t bfCount = static_cast<size_t>(fieldW) * static_cast<size_t>(fieldH);
    const size_t bfBytes = bfCount * 2u * sizeof(float);
    id<MTLBuffer> baseFieldBuf = session
        ? acquireMetalBuffer(context.device, session->basicBaseFieldBuf, bfBytes, state.budget)
        : makeBuffer(context.device, bfBytes);
    state.basicFieldBuffer = session
        ? acquireMetalBuffer(context.device, session->basicFieldBuf, bfBytes, state.budget)
        : makeBuffer(context.device, bfBytes);
    if (!baseFieldBuf || !state.basicFieldBuffer) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to allocate Metal GPU BasicToneV3 buffers");
    }
    const float varianceEps = basicToneFieldVarianceEps(state.renderParams.processingVersion);
    const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(
        state.renderParams.processingVersion, !state.renderParams.displayInput);
    const RGB effectiveWb = unrollLuma
        ? RGB(unitWbArg.r * scalarExpArg, unitWbArg.g * scalarExpArg, unitWbArg.b * scalarExpArg)
        : unitWbArg;
    const uint32_t unrollFlag = unrollLuma ? 1u : 0u;
    uint64_t bfKey = 0;
    if (allowCache && session && state.sourceFingerprint != 0 && !state.spotHealActive &&
        !state.renderParams.basicToneGpuAfterCalibration) {
        bfKey = 14695981039346656037ull;
        bfKey = fnvHashVal(bfKey, state.sourceFingerprint);
        bfKey = fnvHashVal(bfKey, fieldSrcW);
        bfKey = fnvHashVal(bfKey, fieldSrcH);
        bfKey = fnvHashVal(bfKey, fieldW);
        bfKey = fnvHashVal(bfKey, fieldH);
        bfKey = fnvHashVal(bfKey, mat);
        bfKey = fnvHashVal(bfKey, effectiveWb);
        bfKey = fnvHashVal(bfKey, varianceEps);
        bfKey = fnvHashVal(bfKey, unrollFlag);
        bfKey = fnvHashVal(bfKey, fnvHashSpotHeal(state.renderParams.spotHeal));
    }
    const bool bfCacheHit = allowCache && session && bfKey != 0 &&
        session->basicFieldGpuKey == bfKey && session->basicBaseFieldBuf != nil &&
        session->basicBaseFieldBuf.length >= bfBytes;
    const uint32_t bfRadius = static_cast<uint32_t>(
        std::max(1, static_cast<int>(std::lround(std::max(fieldW, fieldH) * 0.025))));
    BasicFieldGenGpuParams bfp{};
    bfp.srcWidth = fieldSrcW;
    bfp.srcHeight = fieldSrcH;
    bfp.fieldWidth = fieldW;
    bfp.fieldHeight = fieldH;
    bfp.radius = bfRadius;
    bfp.log2Exposure = unrollLuma ? 0.0f : std::log2(std::max(scalarExpArg, 1e-7f));
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) bfp.matrix[r * 3 + c] = mat[r][c];
    }
    bfp.wbR = effectiveWb.r;
    bfp.wbG = effectiveWb.g;
    bfp.wbB = effectiveWb.b;
    bfp.varianceEps = varianceEps;
    bfp.unrollLuma = unrollFlag;
    if (!bfCacheHit) {
        id<MTLBuffer> tmpBuf = session
            ? acquireMetalBuffer(context.device, session->basicTmpBuf, bfBytes, state.budget)
            : makeBuffer(context.device, bfBytes);
        id<MTLBuffer> scratchBuf = session
            ? acquireMetalBuffer(context.device, session->basicScratchBuf, bfBytes, state.budget)
            : makeBuffer(context.device, bfBytes);
        if (!tmpBuf || !scratchBuf) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to allocate Metal BasicToneV3 scratch buffers");
        }
        if (!dispatch1D(state.activeEnc, context.basicFieldGuidePipeline, bfp, {fieldSrcBuf, tmpBuf}, bfCount) ||
            !dispatch1D(state.activeEnc, context.boxMean2HPipeline, bfp, {tmpBuf, scratchBuf}, bfCount) ||
            !dispatch1D(state.activeEnc, context.boxMean2VToSlopeInterceptPipeline, bfp, {scratchBuf, tmpBuf}, bfCount) ||
            !dispatch1D(state.activeEnc, context.boxMean2HPipeline, bfp, {tmpBuf, scratchBuf}, bfCount) ||
            !dispatch1D(state.activeEnc, context.boxMean2VOutPipeline, bfp, {scratchBuf, baseFieldBuf}, bfCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal GPU BasicToneV3 field synthesis");
        }
        if (session) {
            session->basicFieldGpuKey = allowCache ? bfKey : 0u;
            session->basicFieldOwner.reset();
        }
        if (state.renderParams.basicToneFieldBuildCounter) {
            ++(*state.renderParams.basicToneFieldBuildCounter);
        }
    }
    if (std::abs(bfp.log2Exposure) > 1e-7f) {
        if (!dispatch1D(state.activeEnc, context.basicFieldDeriveExposurePipeline, bfp,
                {baseFieldBuf, state.basicFieldBuffer}, bfCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal BasicToneV3 exposure derivation");
        }
    } else {
        state.basicFieldBuffer = baseFieldBuf;
    }
    return true;
}

bool runResidentPhotoStage(
    PhotoRenderState& state,
    id<MTLComputePipelineState> pipeline,
    id<MTLTexture> texture,
    const CachedDcp* stagesDcp,
    id<MTLBuffer> extraBuffer,
    const void* extraBytes,
    size_t extraBytesLen,
    const PhotoParams* overrideParams
) {
    const PhotoParams& stageParams = overrideParams ? *overrideParams : state.workParams;
    if (!dispatchPhotoKernel(state.activeEnc, pipeline, stageParams, state.current, state.next, texture,
            state.processingCount, stagesDcp, stagesDcp ? state.invalid : nil,
            extraBuffer, extraBytes, extraBytesLen)) {
        return false;
    }
    if (state.current == state.srcBuf) {
        state.current = state.workA;
        state.next = state.workB;
    } else {
        std::swap(state.current, state.next);
    }
    return true;
}

static bool buildMetalClarityV5Field(
    PhotoRenderState& state, id<MTLBuffer> srcBuf, uint64_t cacheKey, bool isMaskSlot,
    __strong id<MTLBuffer>& outFieldBuf, SpatialGpuParams& outParams
) {
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    const RenderParams& renderParams = state.renderParams;
    const TargetGamut gamut = static_cast<TargetGamut>(state.workParams.targetGamut);
    const auto [awI, ahI] = clarityV5SmallSize(static_cast<int>(state.processingWidth), static_cast<int>(state.processingHeight));
    const uint32_t aw = static_cast<uint32_t>(awI), ah = static_cast<uint32_t>(ahI);
    const size_t n = static_cast<size_t>(aw) * static_cast<size_t>(ah);
    const size_t fieldFloats = ((n * 3u) + 1u) & ~size_t(1u);
    const size_t fieldBytes = fieldFloats * sizeof(float);

    uint64_t* sessKey = session ? &(isMaskSlot ? session->maskClarityGpuKey : session->clarityGpuKey) : nullptr;
    __strong id<MTLBuffer>* sessBuf = session ? &(isMaskSlot ? session->maskClarityFieldBuf : session->clarityFieldBuf) : nullptr;
    SpatialGpuParams* sessParams = session ? &(isMaskSlot ? session->maskClarityParamsCache : session->clarityParamsCache) : nullptr;
    if (session && cacheKey != 0 && *sessKey == cacheKey && *sessBuf != nil && (*sessBuf).length >= fieldBytes &&
        sessParams->flags[1] == aw && sessParams->flags[2] == ah &&
        ((sessParams->flags[0] & 2u) != 0u) && (((sessParams->flags[0] >> 2u) & 3u) == state.workParams.targetGamut)) {
        outFieldBuf = *sessBuf;
        outParams = *sessParams;
        return true;
    }
    ClarityField* cpuCache = isMaskSlot ? renderParams.maskClarityCache : renderParams.clarityCache;
    if (cpuCache && cacheKey != 0 &&
        cpuCache->version == ProcessingVersion::BasicV5 &&
        cpuCache->targetGamut == gamut &&
        cpuCache->fingerprint == cacheKey &&
        cpuCache->width == awI && cpuCache->height == ahI &&
        !cpuCache->empty()) {
        std::vector<float> data;
        packClarityFieldBuffer(*cpuCache, data, outParams);
        outFieldBuf = acquireFloatBuffer(context.device, sessBuf, data, state.budget);
        if (!outFieldBuf) return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to upload cached Metal BasicV5 clarity field");
        if (session) { *sessKey = cacheKey; *sessParams = outParams; }
        return true;
    }

    auto getBuf = [&](__strong id<MTLBuffer> MetalPhotoSession::* slot, size_t bytes) -> id<MTLBuffer> {
        return session ? acquireMetalBuffer(context.device, session->*slot, bytes, state.budget) : makeBuffer(context.device, bytes);
    };
    id<MTLBuffer> dummyAnalysis = getBuf(&MetalPhotoSession::atmoAnalysisBuf, sizeof(RGB));
    id<MTLBuffer> darkBuf = getBuf(&MetalPhotoSession::atmoDarkBuf, n * sizeof(float));
    id<MTLBuffer> lumaBuf = getBuf(&MetalPhotoSession::atmoLumaBuf, n * sizeof(float));
    if (!dummyAnalysis || !darkBuf || !lumaBuf)
        return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to allocate Metal BasicV5 clarity downsample buffers");
    AtmoFieldGpuParams ap{};
    ap.srcWidth = state.processingWidth; ap.srcHeight = state.processingHeight;
    ap.aw = aw; ap.ah = ah; ap.basicV3 = 4u; ap.pad0 = state.workParams.targetGamut; ap.totalPixels = static_cast<uint32_t>(n);
    [state.activeEnc setComputePipelineState:context.atmoAnalysisImagePipeline];
    [state.activeEnc setBytes:&ap length:sizeof(ap) atIndex:0];
    [state.activeEnc setBuffer:srcBuf offset:0 atIndex:1];
    [state.activeEnc setBuffer:dummyAnalysis offset:0 atIndex:2];
    [state.activeEnc setBuffer:darkBuf offset:0 atIndex:3];
    [state.activeEnc setBuffer:lumaBuf offset:0 atIndex:4];
    const NSUInteger tg = std::min<NSUInteger>(256, context.atmoAnalysisImagePipeline.maxTotalThreadsPerThreadgroup);
    [state.activeEnc dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(n), 1, 1) threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
    if (!flushResidentCommand(state, true)) return false;

    ClarityField built;
    buildClarityV5FieldFromSmall(static_cast<const float*>(darkBuf.contents), static_cast<const float*>(lumaBuf.contents), awI, ahI, gamut, built);
    std::vector<float> data;
    packClarityFieldBuffer(built, data, outParams);
    outFieldBuf = acquireFloatBuffer(context.device, sessBuf, data, state.budget);
    if (!outFieldBuf) return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to upload Metal BasicV5 clarity field");
    if (session && cacheKey != 0) { *sessKey = cacheKey; *sessParams = outParams; }
    if (cpuCache) {
        auto& cc = *cpuCache;
        const uint64_t nextBuilds = cc.builds + 1u;
        cc = std::move(built);
        cc.builds = nextBuilds;
        cc.fingerprint = cacheKey;
        cc.sourceWidth = state.diagSrcW; cc.sourceHeight = state.diagSrcH;
        cc.workingWidth = static_cast<int>(state.processingWidth); cc.workingHeight = static_cast<int>(state.processingHeight);
    }
    return ensureResidentEncoder(state);
}

bool encodeResidentClarityV5(PhotoRenderState& state) {
    const RenderParams& renderParams = state.renderParams;
    const TargetGamut gamut = static_cast<TargetGamut>(state.workParams.targetGamut);
    if (!state.hasPreClarity) {
        if (!buildMetalClarityV5Field(state, state.current, state.clarityKey, false,
                state.clarityFieldBuffer, state.clarityParamsTemplate)) return false;
    }
    if (renderParams.atmosphere.clarity != 0.0f) {
        auto sp = state.clarityParamsTemplate;
        sp.width = state.processingWidth; sp.height = state.processingHeight;
        sp.rowOffset = 0; sp.rows = state.processingHeight; sp.srcRowOffset = 0; sp.auxRowOffset = 0;
        sp.bandDims[0] = state.processingHeight; sp.bandDims[1] = state.processingHeight;
        fillSpatialClarityV5Params(renderParams.atmosphere.clarity, gamut, sp);
        fillRoiNormalizedRect(renderParams.roiMap, sp.roiRect);
        if (!dispatchSpatialKernel(state.activeEnc, state.context->clarityPipeline, sp,
                state.current, state.next, state.current, state.clarityFieldBuffer))
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to encode Metal BasicV5 clarity pass");
        std::swap(state.current, state.next);
    }
    if (state.maskClarityV5Active) {
        id<MTLBuffer> mBuf = state.clarityFieldBuffer;
        SpatialGpuParams mParams = state.clarityParamsTemplate;
        if (renderParams.atmosphere.clarity != 0.0f) {
            if (state.hasPreMaskClarity) {
                mBuf = state.maskClarityFieldBuffer; mParams = state.maskClarityParamsTemplate;
            } else {
                uint64_t mKey = state.clarityKey != 0 ? fnvHashVal(state.clarityKey, renderParams.atmosphere.clarity) : 0;
                if (mKey != 0 && !mixPrecomputedClarityKey(mKey, renderParams.precomputedClarity.get())) mKey = 0;
                if (!buildMetalClarityV5Field(state, state.current, mKey, true, mBuf, mParams)) return false;
            }
        }
        const LocalMaskDehazeV5GpuContext clCtx = LocalMaskDehazeV5GpuContext::makeClarity(
            mParams.flags[1], mParams.flags[2], gamut, false, false);
        if (!encodeMetalPostLookV5Masks(state, state.activeEnc, state.processingWidth, state.processingHeight,
                0u, state.processingHeight, false, LocalMaskPostLookV5Kind::Clarity, state.current, state.next, mBuf, &clCtx))
            return false;
    }
    return true;
}

bool executeResidentRender(PhotoRenderState& state, ImageData& output) {
    checkProcessingCancellation();
    if (!prepareResidentSourceBuffer(state) || !allocateResidentWorkBuffers(state)) {
        return false;
    }
    struct EncoderGuard {
        PhotoRenderState& st;
        ~EncoderGuard() { abortResidentEncoder(st); }
    } encoderGuard{state};

    if (!ensureResidentEncoder(state)) return false;
    computeSourceFingerprint(state);

    if (!encodeResidentPreLookAndLook(state)) return false;
    if (!encodeResidentDehaze(state)) return false;
    if (!encodeMetalToneAndContrastMasks(state, state.activeEnc, state.workParams,
            state.processingWidth, state.processingHeight, 0u, state.processingHeight,
            true, state.current, state.next)) return false;
    if (!state.maskClarityV5Active && !state.maskTextureV5Active) state.postLookMaskWeightBuf = nil;
    if (!encodeResidentChromaDenoise(state)) return false;
    if (state.renderParams.noiseReduction > 0.0f) {
        if (!runResidentPhotoStage(state, state.context->noisePipeline, nil)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal noise reduction pass");
        }
    }
    if (!encodeResidentClarity(state)) return false;
    if (!encodeResidentTexture(state)) return false;
    state.postLookMaskWeightBuf = nil;
    if (!encodeResidentFilmOptics(state)) return false;
    if (!encodeResidentSharpenAndEffects(state)) return false;

    id<MTLBuffer> finalBuf = state.current;
    if (!encodeResidentPostEffectsAndResize(state, finalBuf)) return false;

    id<MTLBuffer> u8Buf = nil;
    MetalImageStatsJob statsJob;
    if (!encodeResidentOutputAndQuantize(state, finalBuf, u8Buf, statsJob)) return false;
    if (!flushResidentCommand(state, true)) return false;
    checkProcessingCancellation();
    copyBackResidentAtmoCaches(state);
    return finalizeResidentOutput(state, finalBuf, u8Buf, statsJob, output);
}

bool uploadCpuBasicField(
    PhotoRenderState& state,
    const RGB* fieldPixels,
    int fieldW,
    int fieldH,
    const ColorConverter::Matrix3x3& fieldMatrix,
    const RGB& exposureWb,
    bool calibrateBeforeField
) {
    const RenderParams& renderParams = state.renderParams;
    const int srcW = renderParams.atmosphereSourceWidth > 0 ? renderParams.atmosphereSourceWidth : fieldW;
    const int srcH = renderParams.atmosphereSourceHeight > 0 ? renderParams.atmosphereSourceHeight : fieldH;
    const PreparedCameraCalibration prepCal = prepareCameraCalibration(renderParams.calibration);
    const float varianceEps = basicToneFieldVarianceEps(renderParams.processingVersion);
    const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(renderParams.processingVersion, !renderParams.displayInput);
    const bool applyDv5 = calibrateBeforeField && renderParams.displayV5ExpWb.active;
    const RGB buildWb = applyDv5 ? RGB(1.0f, 1.0f, 1.0f) : exposureWb;
    const std::pair<const DisplayV5ExposureWbParams*, const PreparedCameraCalibration*> postCtx{
        applyDv5 ? &renderParams.displayV5ExpWb : nullptr,
        (calibrateBeforeField && prepCal.active) ? &prepCal : nullptr
    };
    auto applyPost = +[](const RGB& linear, const void* ctx) -> RGB {
        const auto& c = *static_cast<const std::pair<const DisplayV5ExposureWbParams*, const PreparedCameraCalibration*>*>(ctx);
        RGB r = c.first ? applyDisplayV5ExposureWb(linear, *c.first) : linear;
        return c.second ? applyCameraCalibrationPixel(r, *c.second) : r;
    };
    const BasicToneV3Field cpuFallbackField = buildBasicToneV3Field(fieldPixels, fieldW, fieldH,
        fieldMatrix, buildWb, (postCtx.first || postCtx.second) ? applyPost : nullptr, &postCtx,
        srcW, srcH, varianceEps, unrollLuma);
    state.fallbackBasicFieldW = static_cast<uint32_t>(cpuFallbackField.width);
    state.fallbackBasicFieldH = static_cast<uint32_t>(cpuFallbackField.height);
    if (cpuFallbackField.guideQuantiles.valid) {
        state.resolvedBasicQuantiles = cpuFallbackField.guideQuantiles;
    }
    const size_t fieldCount = cpuFallbackField.slope.size();
    const size_t fieldBytes = fieldCount * 2 * sizeof(float);
    state.basicFieldBuffer = state.session
        ? acquireMetalBuffer(state.context->device, state.session->basicFieldBuf, fieldBytes, state.budget)
        : makeBuffer(state.context->device, fieldBytes);
    if (!state.basicFieldBuffer) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to allocate Metal BasicToneV3 fallback field buffer");
    }
    auto* dstField = static_cast<float*>(state.basicFieldBuffer.contents);
    for (size_t i = 0; i < fieldCount; ++i) {
        dstField[i * 2] = cpuFallbackField.slope[i];
        dstField[i * 2 + 1] = cpuFallbackField.intercept[i];
    }
    if (renderParams.basicToneFieldBuildCounter) {
        ++(*renderParams.basicToneFieldBuildCounter);
    }
    if (state.session) {
        state.session->basicFieldOwner.reset();
        state.session->basicFieldGpuKey = 0u;
    }
    return true;
}

}

#endif
