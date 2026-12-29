#if defined(__APPLE__)

#include "backends/gpu/metal/metal_photo_internal.h"
#include "backends/gpu/common/prelook_bands.h"
#include "base/processing_cancellation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <stdexcept>
#include <utility>
#include <vector>

namespace sony2fuji::metal_photo {
namespace {

prelook_bands::BandLimits buildPreLookBandLimits(const PhotoRenderState& state) {
    prelook_bands::BandLimits limits;
#if TARGET_OS_IPHONE
    limits.baseBandBytes = static_cast<size_t>(std::min<uint64_t>(state.iosBudget.bandBudgetBytes, SIZE_MAX));
    limits.maxBufferBytes = static_cast<size_t>(std::min<uint64_t>(state.iosBudget.maxBufferBytes, SIZE_MAX));
#else
    limits.baseBandBytes = std::min(state.budget, kMetalDesktopBandBytes);
    limits.maxBufferBytes = state.budget;
#endif
    limits.dispatchLimit = UINT32_MAX;
    limits.backendName = "Metal";
    return limits;
}

void commitPreLookBandCommand(PhotoRenderState& state, id<MTLCommandBuffer> command) {
    [command commit];
    [command waitUntilCompleted];
    if (state.session) ++state.session->commandBuffers;
    if (command.status != MTLCommandBufferStatusCompleted) {
        const char* detail = command.error ? command.error.localizedDescription.UTF8String : nullptr;
        throw std::runtime_error(detail && *detail ? detail : "Metal pre-look band command buffer failed");
    }
}

id<MTLBuffer> makePreLookBandBuffer(id<MTLDevice> device, size_t bytes) {
    id<MTLBuffer> buffer = makeBuffer(device, bytes);
    if (!buffer) throw std::bad_alloc();
    return buffer;
}

}

const char* encodeMetalLocalMaskLayers(
    id<MTLComputeCommandEncoder> encoder,
    const MetalContext& context,
    const LocalMaskGpuPackResult& pack,
    uint32_t layerBegin,
    uint32_t layerEnd,
    uint32_t width,
    uint32_t height,
    id<MTLBuffer> descBuf,
    id<MTLBuffer> prefixBuf,
    id<MTLBuffer> basicFieldBuf,
    __strong id<MTLBuffer>& current,
    __strong id<MTLBuffer>& next,
    id<MTLBuffer> work0,
    id<MTLBuffer> work1,
    id<MTLBuffer> aux,
    id<MTLBuffer> weightBuf,
    bool bandedWeightSlot0
) {
    const size_t count = static_cast<size_t>(width) * height;
    id<MTLComputePipelineState> pl = context.localMasksExecutePipeline;
    id<MTLBuffer> boundPrefix = prefixBuf ? prefixBuf : descBuf;
    id<MTLBuffer> boundField = basicFieldBuf ? basicFieldBuf : boundPrefix;
    id<MTLBuffer> boundWeights = weightBuf ? weightBuf : boundField;
    auto dispatchLm = [&](LocalMaskDispatchParams lp,
                          id<MTLBuffer> sBuf, id<MTLBuffer> dBuf, id<MTLBuffer> aBuf,
                          uint32_t maxChunkPixels) -> bool {
        if (!pl || !sBuf || !dBuf || !descBuf || count == 0) return false;
        const NSUInteger maxT = pl.maxTotalThreadsPerThreadgroup;
        if (maxT == 0) return false;
        const NSUInteger tg = std::min<NSUInteger>(256, maxT);
        const size_t chunkCap = std::max<size_t>(4096u, static_cast<size_t>(maxChunkPixels));
        for (size_t off = 0u; off < count; off += chunkCap) {
            const size_t chunk = std::min(chunkCap, count - off);
            lp.rowOffset = static_cast<uint32_t>(off);
            lp.srcRows = static_cast<uint32_t>(off + chunk);
            [encoder setComputePipelineState:pl];
            [encoder setBytes:&lp length:sizeof(lp) atIndex:0];
            [encoder setBuffer:sBuf offset:0 atIndex:1];
            [encoder setBuffer:dBuf offset:0 atIndex:2];
            [encoder setBuffer:(aBuf ? aBuf : sBuf) offset:0 atIndex:3];
            [encoder setBuffer:descBuf offset:0 atIndex:4];
            [encoder setBuffer:boundPrefix offset:0 atIndex:5];
            [encoder setBuffer:boundField offset:0 atIndex:6];
            [encoder setBuffer:boundWeights offset:0 atIndex:7];
            const NSUInteger groups = (static_cast<NSUInteger>(chunk) + tg - 1u) / tg;
            [encoder dispatchThreadgroups:MTLSizeMake(groups, 1, 1)
                    threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
        }
        return true;
    };
    auto makeLm = [&](uint32_t layerIdx, LocalMaskGpuPassMode mode,
                      uint32_t bKind = 0u, uint32_t bRad = 0u, float bSigma = 1.0f) {
        LocalMaskDispatchParams lp{};
        lp.width = width; lp.height = height; lp.rows = height;
        lp.layerIndex = layerIdx; lp.passMode = static_cast<uint32_t>(mode);
        lp.blurKind = bKind; lp.blurRadius = bRad; lp.blurSigma = bSigma;
        lp.auxRows = height; lp.srcRows = static_cast<uint32_t>(count);
        lp.dstWidth = width; lp.dstHeight = height; lp.totalPoints = pack.totalPoints;
        return lp;
    };
    using Mode = LocalMaskGpuPassMode;
    using Blur = LocalMaskGpuBlurKind;
    constexpr uint32_t kFullChunk = std::numeric_limits<uint32_t>::max();
    const bool postLookTexture = !pack.words.empty() && ((pack.words[15] & 4096u) != 0u);
    const bool postLookClarity = !postLookTexture && !pack.words.empty() && ((pack.words[15] & 8192u) != 0u);
    const bool postLookContrast = !postLookTexture && !postLookClarity && !pack.words.empty() && ((pack.words[15] & 1024u) != 0u);
    const bool postLookDehaze = !postLookTexture && !postLookClarity && !postLookContrast && !pack.words.empty() && ((pack.words[15] & 2048u) != 0u);
    const bool isPostLook = postLookTexture || postLookClarity || postLookContrast || postLookDehaze;
    const Mode nonSpatialMode = postLookTexture ? Mode::PostLookTexture
        : (postLookClarity ? Mode::PostLookClarity : (postLookContrast ? Mode::PostLookContrast : (postLookDehaze ? Mode::PostLookDehaze : Mode::NonSpatial)));
    for (uint32_t li = layerBegin; li < layerEnd; ++li) {
        const auto& meta = pack.layers[li];
        const uint32_t brushChunk = gpuLocalMaskMaxPixelsPerDispatch(meta.directBrushPoints);
        if (!isPostLook && meta.savedWeightSlot >= 0 && weightBuf != nil) {
            const uint32_t slotOff = static_cast<uint32_t>(bandedWeightSlot0 ? 0 : meta.savedWeightSlot) * static_cast<uint32_t>(count);
            if (!dispatchLm(makeLm(li, Mode::SaveWeight, 0u, slotOff), current, next, current, brushChunk)) {
                return "Failed to encode Metal local masks save-weight pass";
            }
        }
        if (!isPostLook && !meta.hasStage6Work) continue;
        if (!meta.hasSpatialOps) {
            if (!dispatchLm(makeLm(li, nonSpatialMode), current, next, current, brushChunk)) {
                return "Failed to encode Metal local masks non-spatial pass";
            }
            std::swap(current, next);
            continue;
        }
        if (!dispatchLm(makeLm(li, Mode::PrepSrgb), current, work0, current, kFullChunk)) {
            return "Failed to encode Metal local masks prep sRGB pass";
        }
        id<MTLBuffer> curW = work0;
        id<MTLBuffer> altW = work1;
        auto blurPair = [&](Blur kind, uint32_t rad, float sigma) -> bool {
            const auto lpH = makeLm(li, Mode::BlurH, static_cast<uint32_t>(kind), rad, sigma);
            const auto lpV = makeLm(li, Mode::BlurVApply, static_cast<uint32_t>(kind), rad, sigma);
            if (!dispatchLm(lpH, curW, aux, curW, kFullChunk) || !dispatchLm(lpV, curW, altW, aux, kFullChunk)) return false;
            std::swap(curW, altW);
            return true;
        };
        if (meta.hasDehaze && !blurPair(Blur::DehazeMin, meta.dehazeRadius, 1.0f)) return "Failed to encode Metal local masks dehaze pass";
        if (meta.hasDenoise) {
            if (!dispatchLm(makeLm(li, Mode::Denoise5x5), curW, altW, curW, kFullChunk)) return "Failed to encode Metal local masks denoise pass";
            std::swap(curW, altW);
        }
        if (meta.hasClarity && !blurPair(Blur::ClarityGaussian, meta.clarityRadius, meta.claritySigma)) return "Failed to encode Metal local masks clarity pass";
        if (meta.hasTexture && !blurPair(Blur::TextureGaussian, meta.textureRadius, meta.textureSigma)) return "Failed to encode Metal local masks texture pass";
        if (meta.hasSharpening && !blurPair(Blur::SharpenGaussian, meta.sharpenRadius, meta.sharpenSigma)) return "Failed to encode Metal local masks sharpening pass";
        if (!dispatchLm(makeLm(li, Mode::SpatialBlend), current, next, curW, brushChunk)) return "Failed to encode Metal local masks blend pass";
        std::swap(current, next);
    }
    return nullptr;
}

bool encodeResidentSpotHeal(PhotoRenderState& state) {
    if (!state.spotHealActive) return true;
    const RenderParams& renderParams = state.renderParams;
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    std::vector<ResolvedSpotHealItem> localResolved;
    const std::vector<ResolvedSpotHealItem>* resolvedPtr = renderParams.resolvedSpotHeal.get();
    if (!resolvedPtr || resolvedPtr->size() != renderParams.spotHeal.items.size()) {
        bool needGuide = false;
        for (const auto& item : renderParams.spotHeal.items) {
            if (item.active() && item.sourceMode == SpotHealSourceMode::Auto) {
                needGuide = true;
                break;
            }
        }
        ImageData linearGuide;
        if (needGuide && state.inputSpan.pixels != nullptr && state.inputWidth > 0 && state.inputHeight > 0) {
            const int longest = static_cast<int>(std::max(state.inputWidth, state.inputHeight));
            const float gs = (longest > 512) ? (512.0f / static_cast<float>(longest)) : 1.0f;
            const uint32_t gw = std::max(1u, static_cast<uint32_t>(std::lround(state.inputWidth * gs)));
            const uint32_t gh = std::max(1u, static_cast<uint32_t>(std::lround(state.inputHeight * gs)));
            linearGuide = downsampleSpotHealGuide(state.inputSpan.pixels, static_cast<int>(state.inputWidth),
                static_cast<int>(state.inputHeight), gw, gh);
            const RGB expWB(state.workParams.exposureScale * state.workParams.wbR,
                state.workParams.exposureScale * state.workParams.wbG,
                state.workParams.exposureScale * state.workParams.wbB);
            for (auto& px : linearGuide.pixels) {
                RGB p = ColorConverter::applyMatrix(px, state.toSRGB);
                px = RGB(p.r * expWB.r, p.g * expWB.g, p.b * expWB.b);
            }
        }
        resolveSpotHealSources(linearGuide, renderParams.spotHeal, renderParams.roiMap, localResolved);
        resolvedPtr = &localResolved;
    }

    const auto packedSpot = packSpotHealGpuDescriptor(
        state.processingWidth, state.processingHeight, renderParams.roiMap, renderParams.spotHeal,
        *resolvedPtr, renderParams.spotHealAuxPatches.get(),
        usesSceneGamutCompression(renderParams.processingVersion));
    if (!packedSpot.valid || packedSpot.items.empty()) return true;

    const size_t descBytes = packedSpot.descWords.size() * sizeof(uint32_t);
    id<MTLBuffer> descBuf = nil;
    if (session && session->spotHealGpuKey == packedSpot.hash &&
        session->spotHealDescBuf != nil && session->spotHealDescBuf.length >= descBytes) {
        descBuf = session->spotHealDescBuf;
    } else {
        descBuf = session
            ? acquireMetalBuffer(context.device, session->spotHealDescBuf, descBytes, state.budget)
            : makeBuffer(context.device, descBytes);
        if (!descBuf) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to allocate Metal Spot Heal descriptor buffer");
        }
        std::memcpy(descBuf.contents, packedSpot.descWords.data(), descBytes);
    }
    const bool hasAux = !packedSpot.auxPixels.empty();
    id<MTLBuffer> auxPatchBuf = state.dummyFieldBuffer;
    if (hasAux) {
        const size_t auxBytes = packedSpot.auxPixels.size() * sizeof(float);
        if (session && session->spotHealGpuKey == packedSpot.hash &&
            session->spotHealAuxBuf != nil && session->spotHealAuxBuf.length >= auxBytes) {
            auxPatchBuf = session->spotHealAuxBuf;
        } else {
            auxPatchBuf = session
                ? acquireMetalBuffer(context.device, session->spotHealAuxBuf, auxBytes, state.budget)
                : makeBuffer(context.device, auxBytes);
            if (!auxPatchBuf) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to allocate Metal Spot Heal aux patch buffer");
            }
            std::memcpy(auxPatchBuf.contents, packedSpot.auxPixels.data(), auxBytes);
        }
    }
    if (session) session->spotHealGpuKey = packedSpot.hash;

    const NSUInteger maxT = context.spotHealApplyPipeline
        ? context.spotHealApplyPipeline.maxTotalThreadsPerThreadgroup : 0u;
    const NSUInteger tg = std::min<NSUInteger>(256u, maxT);
    const NSUInteger groups = (tg > 0u) ? ((static_cast<NSUInteger>(state.processingCount) + tg - 1u) / tg) : 0u;

    // Run full-buffer ping-pong passes with uniform threadgroups so every
    // Metal GPU (including x86_64 paravirtual drivers) writes a clean output
    // buffer per item without partial-write aliasing or non-uniform tail groups.
    for (size_t k = 0; k < packedSpot.items.size(); ++k) {
        const auto& gi = packedSpot.items[k];
        SpatialGpuParams sp{};
        sp.width = state.processingWidth;
        sp.height = state.processingHeight;
        sp.stage = static_cast<uint32_t>(k);
        sp.flags[0] = 3u;
        sp.flags[1] = hasAux ? 1u : 0u;
        sp.bandDims[0] = gi.bboxX0;
        sp.bandDims[1] = gi.bboxY0;
        sp.bandDims[2] = gi.bboxX1;
        sp.bandDims[3] = gi.bboxY1;
        if (tg == 0u || !dispatchGroups(state.activeEnc, context.spotHealApplyPipeline, sp,
                {state.current, state.next, descBuf, auxPatchBuf}, groups, tg)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal Spot Heal pass");
        }
        std::swap(state.current, state.next);
    }
    return true;
}

bool prepareMetalBrushPrefixPool(
    PhotoRenderState& state,
    const float lmRoiRect[4],
    GpuBrushPrefixFramePlan& brushPlan,
    const GpuBrushPrefixFramePlan*& outPlanPtr,
    __strong id<MTLBuffer>& outPrefixBuf
) {
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    outPlanPtr = nullptr;
    outPrefixBuf = state.dummyFieldBuffer;
    if (!session || !context.localMasksBuildBrushPrefixPipeline) return true;
#if TARGET_OS_IPHONE
    const size_t poolBudget = std::min(kDefaultGpuBrushPrefixPoolBytes,
        static_cast<size_t>(state.iosBudget.maxBufferBytes / 2u));
#else
    const size_t poolBudget = std::min(kDefaultGpuBrushPrefixPoolBytes, state.budget / 2u);
#endif
    session->localMaskBrushPool.setBudgetBytes(poolBudget);
    brushPlan = session->localMaskBrushPool.planFrame(
        state.renderParams.localMasks, static_cast<int>(state.processingWidth),
        static_cast<int>(state.processingHeight), lmRoiRect, true);
    const size_t needPrefixBytes = static_cast<size_t>(brushPlan.requiredPoolFloats) * sizeof(float);
    if (needPrefixBytes > 0u) {
        id<MTLBuffer> prevPrefix = session->localMaskPrefixBuf;
        if (!prevPrefix || prevPrefix.length < needPrefixBytes) {
            id<MTLBuffer> grown = makeBuffer(context.device, needPrefixBytes);
            if (!grown) {
                session->localMaskBrushPool.clear();
                session->localMaskPrefixBuf = nil;
                brushPlan = GpuBrushPrefixFramePlan{};
                return true;
            }
            if (prevPrefix && prevPrefix.length > 0u && state.activeEnc && state.activeCmd) {
                [state.activeEnc endEncoding];
                id<MTLBlitCommandEncoder> blit = [state.activeCmd blitCommandEncoder];
                if (blit) {
                    [blit copyFromBuffer:prevPrefix sourceOffset:0 toBuffer:grown
                       destinationOffset:0 size:prevPrefix.length];
                    [blit endEncoding];
                }
                state.activeEnc = [state.activeCmd computeCommandEncoder];
                if (!state.activeEnc) {
                    return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError,
                        "Failed to resume Metal encoder after brush prefix pool resize");
                }
            }
            session->localMaskPrefixBuf = grown;
        }
        outPrefixBuf = session->localMaskPrefixBuf;
    }
    outPlanPtr = &brushPlan;
    if (brushPlan.buildDispatches.empty()) return true;
    const size_t buildDescBytes = brushPlan.buildDescWords.size() * sizeof(uint32_t);
    id<MTLBuffer> buildDescBuf = acquireMetalBuffer(
        context.device, session->localMaskBuildDescBuf, buildDescBytes, state.budget);
    if (!buildDescBuf) {
        return state.failWith(GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Failed to allocate Metal brush prefix build descriptor buffer");
    }
    std::memcpy(buildDescBuf.contents, brushPlan.buildDescWords.data(), buildDescBytes);
    id<MTLComputePipelineState> buildPl = context.localMasksBuildBrushPrefixPipeline;
    const NSUInteger tg = std::min<NSUInteger>(256u, buildPl.maxTotalThreadsPerThreadgroup);
    // 这里只是编码，GPU 要到提交才开工：中途取消省不下时间，却会丢掉已登记为可复用的驻留缓冲内容。
    for (const auto& d : brushPlan.buildDispatches) {
        LocalMaskDispatchParams bp{};
        bp.layerIndex = d.jobIndex;
        bp.rowOffset = d.pixelOffset;
        bp.totalPoints = d.pixelCount;
        [state.activeEnc setComputePipelineState:buildPl];
        [state.activeEnc setBytes:&bp length:sizeof(bp) atIndex:0];
        [state.activeEnc setBuffer:buildDescBuf offset:0 atIndex:1];
        [state.activeEnc setBuffer:outPrefixBuf offset:0 atIndex:2];
        const NSUInteger groups = (static_cast<NSUInteger>(d.pixelCount) + tg - 1u) / tg;
        [state.activeEnc dispatchThreadgroups:MTLSizeMake(groups, 1, 1)
                        threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
    }
    return true;
}

bool encodeMetalPostLookV5Masks(
    PhotoRenderState& state, id<MTLComputeCommandEncoder> encoder,
    uint32_t workWidth, uint32_t workHeight, uint32_t workRowOffset, uint32_t bandRows,
    bool allowAnchorSample, LocalMaskPostLookV5Kind kind, __strong id<MTLBuffer>& current, __strong id<MTLBuffer>& next,
    id<MTLBuffer> texFieldBuf, const LocalMaskDehazeV5GpuContext* texCtx
) {
    (void)allowAnchorSample;
    const RenderParams& renderParams = state.renderParams;
    const bool active = (kind == LocalMaskPostLookV5Kind::Texture) ? state.maskTextureV5Active
        : ((kind == LocalMaskPostLookV5Kind::Clarity) ? state.maskClarityV5Active
            : ((kind == LocalMaskPostLookV5Kind::Contrast) ? state.maskContrastV5Active : state.maskDehazeV5Active));
    if (!active) return true;
    MetalContext& context = *state.context;
    if (!context.localMasksExecutePipeline)
        return state.failWith(GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, "Metal local masks pipeline unavailable");
    float fullRoi[4]{0.0f, 0.0f, 1.0f, 1.0f}; fillRoiNormalizedRect(renderParams.roiMap, fullRoi);
    const float invH = 1.0f / static_cast<float>(std::max(1u, workHeight));
    float bandRoi[4]{fullRoi[0], fullRoi[1] + static_cast<float>(workRowOffset) * invH * fullRoi[3], fullRoi[2], fullRoi[3] * (static_cast<float>(bandRows) * invH)};
    const bool residentWeights = state.postLookMaskWeightBuf != nil && workRowOffset == 0u && bandRows == workHeight;
    const bool bandedWeights = !residentWeights && !state.savedMaskWeights.empty() && workRowOffset + bandRows <= static_cast<uint32_t>(state.savedMaskWeights.height);
    const TargetGamut tgtGamut = static_cast<TargetGamut>(state.workParams.targetGamut);
    LocalMaskDehazeV5GpuContext plCtx = ((kind == LocalMaskPostLookV5Kind::Texture || kind == LocalMaskPostLookV5Kind::Clarity) && texCtx != nullptr) ? *texCtx
        : ((kind == LocalMaskPostLookV5Kind::Contrast) ? LocalMaskDehazeV5GpuContext::makeContrast(tgtGamut, residentWeights || bandedWeights, bandedWeights)
            : LocalMaskDehazeV5GpuContext{state.dehazeParamsTemplate.flags[1], state.dehazeParamsTemplate.flags[2], tgtGamut,
                RGB(state.dehazeParamsTemplate.airlight[0], state.dehazeParamsTemplate.airlight[1], state.dehazeParamsTemplate.airlight[2]),
                state.dehazeParamsTemplate.airlight[3] < 0.0f, LocalMaskPostLookV5Kind::Dehaze, residentWeights || bandedWeights, bandedWeights});
    plCtx.useSavedWeights = residentWeights || bandedWeights; plCtx.bandedWeightSlot0 = bandedWeights;
    LocalMaskGpuPackResult lmPack;
    if (!packLocalMasksGpuDescriptor(renderParams.localMasks, renderParams.precomputedLocalMaskAnchors, static_cast<int>(workWidth), static_cast<int>(bandRows),
            bandRoi, lmPack, usesSceneGamutCompression(renderParams.processingVersion), nullptr, true, nullptr, &plCtx)) return true;
    id<MTLBuffer> descBuf = makeBuffer(context.device, lmPack.words.size() * sizeof(uint32_t));
    if (!descBuf) return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to allocate Metal post-look mask descriptor");
    std::memcpy(descBuf.contents, lmPack.words.data(), lmPack.words.size() * sizeof(uint32_t));
    id<MTLBuffer> fieldBuf = (kind == LocalMaskPostLookV5Kind::Texture || kind == LocalMaskPostLookV5Kind::Clarity) ? (texFieldBuf ? texFieldBuf : state.dummyFieldBuffer)
        : ((kind == LocalMaskPostLookV5Kind::Contrast) ? state.dummyFieldBuffer : state.dehazeFieldBuffer);
    if (!bandedWeights) {
        const char* err = encodeMetalLocalMaskLayers(encoder, context, lmPack, 0u, static_cast<uint32_t>(lmPack.layers.size()),
            workWidth, bandRows, descBuf, state.dummyFieldBuffer, fieldBuf, current, next, nil, nil, nil, residentWeights ? state.postLookMaskWeightBuf : nil, false);
        return err ? state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, err) : true;
    }
    const size_t bandPixels = static_cast<size_t>(workWidth) * bandRows;
    for (uint32_t li = 0u; li < static_cast<uint32_t>(lmPack.layers.size()); ++li) {
        id<MTLBuffer> layerWeightBuf = nil;
        const int wSlot = lmPack.layers[li].savedWeightSlot;
        if (wSlot >= 0 && wSlot < state.savedMaskWeights.layerCount) {
            layerWeightBuf = makeBuffer(context.device, bandPixels * sizeof(float));
            if (!layerWeightBuf) return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Failed to allocate Metal band mask weights");
            auto* dstF = static_cast<float*>(layerWeightBuf.contents);
            const uint16_t* srcQ = state.savedMaskWeights.plane(wSlot) + static_cast<size_t>(workRowOffset) * workWidth;
            for (size_t i = 0; i < bandPixels; ++i) dstF[i] = static_cast<float>(srcQ[i]) * (1.0f / 65535.0f);
        }
        const char* err = encodeMetalLocalMaskLayers(encoder, context, lmPack, li, li + 1u, workWidth, bandRows, descBuf, state.dummyFieldBuffer, fieldBuf, current, next, nil, nil, nil, layerWeightBuf, true);
        if (err) return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, err);
    }
    return true;
}

bool encodeResidentLocalMasks(PhotoRenderState& state) {
    const RenderParams& renderParams = state.renderParams;
    if (!localMasksHavePreLookWork(renderParams.processingVersion, renderParams.localMasks)) return true;
    MetalContext& context = *state.context;
    MetalPhotoSession* session = state.session;
    if (!context.localMasksExecutePipeline || !context.localMasksSampleAnchorsPipeline) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Metal local masks pipeline unavailable");
    }
    float lmRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    fillRoiNormalizedRect(renderParams.roiMap, lmRoiRect);
    GpuBrushPrefixFramePlan brushPlan;
    const GpuBrushPrefixFramePlan* brushPlanPtr = nullptr;
    id<MTLBuffer> lmPrefixBuf = state.dummyFieldBuffer;
    if (!prepareMetalBrushPrefixPool(state, lmRoiRect, brushPlan, brushPlanPtr, lmPrefixBuf)) {
        return false;
    }
    LocalMaskBasicV5GpuContext lmBasicCtx{};
    const LocalMaskBasicV5GpuContext* lmBasicCtxPtr = nullptr;
    if (localMasksNeedBasicV5Field(renderParams.processingVersion, renderParams.localMasks)) {
        if (state.buildBasicFieldOnGpu) {
            lmBasicCtx.fieldWidth = state.workParams.basicFieldWidth;
            lmBasicCtx.fieldHeight = state.workParams.basicFieldHeight;
        } else if (renderParams.basicToneField && !renderParams.basicToneField->empty()) {
            lmBasicCtx.fieldWidth = static_cast<uint32_t>(renderParams.basicToneField->width);
            lmBasicCtx.fieldHeight = static_cast<uint32_t>(renderParams.basicToneField->height);
        }
        lmBasicCtx.quantiles = state.resolvedBasicQuantiles;
        lmBasicCtx.displayInput = renderParams.displayInput;
        if (lmBasicCtx.hasField()) lmBasicCtxPtr = &lmBasicCtx;
    }
    LocalMaskGpuPackResult lmPack;
    if (!packLocalMasksGpuDescriptor(
            renderParams.localMasks, renderParams.precomputedLocalMaskAnchors,
            static_cast<int>(state.processingWidth), static_cast<int>(state.processingHeight),
            lmRoiRect, lmPack, usesSceneGamutCompression(renderParams.processingVersion), brushPlanPtr,
            usesBasicV5Controls(renderParams.processingVersion), lmBasicCtxPtr)) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Local masks descriptor packing failed for Metal");
    }
    const size_t descBytes = lmPack.words.size() * sizeof(uint32_t);
    const bool needAnchorSample = lmPack.anyAutoMask && (renderParams.precomputedLocalMaskAnchors == nullptr);
    id<MTLBuffer> lmDescBuf = session
        ? acquireMetalBuffer(context.device, session->localMaskDescBuf, descBytes, state.budget)
        : makeBuffer(context.device, descBytes);
    if (!lmDescBuf) return state.failWith(GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, "Failed to allocate Metal local masks descriptor buffer");
    const bool canReuseCachedDesc = session && !needAnchorSample &&
        !session->localMaskDescNeedsSample && session->localMaskDescHash == lmPack.descriptorHash &&
        lmDescBuf.length >= descBytes;
    if (!canReuseCachedDesc) {
        std::memcpy(lmDescBuf.contents, lmPack.words.data(), descBytes);
        if (session) {
            session->localMaskDescHash = lmPack.descriptorHash;
            session->localMaskDescNeedsSample = needAnchorSample;
        }
    }
    if (needAnchorSample && lmPack.totalPoints > 0u) {
        LocalMaskDispatchParams spAnchor{};
        spAnchor.width = state.processingWidth; spAnchor.height = state.processingHeight;
        spAnchor.rows = state.processingHeight; spAnchor.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::SampleAnchors);
        spAnchor.auxRows = state.processingHeight; spAnchor.srcRows = state.processingHeight;
        spAnchor.dstWidth = state.processingWidth; spAnchor.dstHeight = state.processingHeight;
        spAnchor.totalPoints = lmPack.totalPoints;
        id<MTLComputePipelineState> pl = context.localMasksSampleAnchorsPipeline;
        const NSUInteger tg = std::min<NSUInteger>(256u, pl ? pl.maxTotalThreadsPerThreadgroup : 0u);
        if (tg == 0u || !state.current || !lmDescBuf) {
            return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError,
                "Failed to encode Metal local masks anchor sampling pass");
        }
        [state.activeEnc setComputePipelineState:pl];
        [state.activeEnc setBytes:&spAnchor length:sizeof(spAnchor) atIndex:0];
        [state.activeEnc setBuffer:state.current offset:0 atIndex:1];
        [state.activeEnc setBuffer:lmDescBuf offset:0 atIndex:2];
        const NSUInteger groups = (static_cast<NSUInteger>(lmPack.totalPoints) + tg - 1u) / tg;
        [state.activeEnc dispatchThreadgroups:MTLSizeMake(groups, 1, 1) threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
    }
    id<MTLBuffer> lmWork0 = nil, lmWork1 = nil, lmAux = nil;
    if (lmPack.anySpatialOps) {
        lmWork0 = session ? acquireMetalBuffer(context.device, session->localMaskWork0Buf, state.workBytes, state.budget) : makeBuffer(context.device, state.workBytes);
        lmWork1 = session ? acquireMetalBuffer(context.device, session->localMaskWork1Buf, state.workBytes, state.budget) : makeBuffer(context.device, state.workBytes);
        lmAux = session ? acquireMetalBuffer(context.device, session->localMaskAuxBuf, state.workBytes, state.budget) : makeBuffer(context.device, state.workBytes);
        if (!lmWork0 || !lmWork1 || !lmAux) {
            return state.failWith(GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Failed to allocate Metal local masks spatial scratch buffers");
        }
    }
    if (lmPack.savedWeightLayerCount > 0u) {
        const size_t weightBytes = static_cast<size_t>(lmPack.savedWeightLayerCount) * state.processingCount * sizeof(float);
        state.postLookMaskWeightBuf = makeBuffer(context.device, weightBytes);
        if (!state.postLookMaskWeightBuf) {
            return state.failWith(GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Failed to allocate Metal local masks saved weight buffer");
        }
    }
    id<MTLBuffer> lmBasicFieldBuf = state.basicFieldBuffer ? state.basicFieldBuffer : state.dummyFieldBuffer;
    if (const char* lmError = encodeMetalLocalMaskLayers(state.activeEnc, context, lmPack, 0u,
            static_cast<uint32_t>(lmPack.layers.size()), state.processingWidth, state.processingHeight,
            lmDescBuf, lmPrefixBuf, lmBasicFieldBuf, state.current, state.next, lmWork0, lmWork1, lmAux,
            state.postLookMaskWeightBuf, false)) {
        return state.failWith(GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, lmError);
    }
    return true;
}

void runSpotHealBandedMetal(
    PhotoRenderState& state,
    ImageData& work,
    const std::vector<ResolvedSpotHealItem>& resolved
) {
    MetalContext& context = *state.context;
    if (!context.spotHealApplyPipeline) {
        throw GpuCapabilityLimitError("Metal spot heal pipeline unavailable");
    }
    const auto preLookLimits = buildPreLookBandLimits(state);
    id<MTLBuffer> bandSrc = nil;
    id<MTLBuffer> bandDst = nil;
    size_t bandCap = 0u;
    prelook_bands::runSpotHealBanded(work, resolved, state.renderParams, preLookLimits,
        [&](const prelook_bands::SpotHealBandJob& job) {
            @autoreleasepool {
                const size_t bandPixels = static_cast<size_t>(job.width) * job.bandRows;
                if (!bandSrc || bandCap < job.capacityPixels) {
                    bandSrc = nil;
                    bandDst = nil;
                    bandSrc = makePreLookBandBuffer(context.device, job.capacityPixels * sizeof(RGB));
                    bandDst = makePreLookBandBuffer(context.device, job.capacityPixels * sizeof(RGB));
                    bandCap = job.capacityPixels;
                }
                std::memcpy(bandSrc.contents, job.source, bandPixels * sizeof(RGB));
                const auto& packed = *job.packed;
                id<MTLBuffer> descBuf = makePreLookBandBuffer(context.device, packed.descWords.size() * sizeof(uint32_t));
                std::memcpy(descBuf.contents, packed.descWords.data(), packed.descWords.size() * sizeof(uint32_t));
                const bool hasAux = !packed.auxPixels.empty();
                id<MTLBuffer> auxBuf = state.dummyFieldBuffer;
                if (hasAux) {
                    auxBuf = makePreLookBandBuffer(context.device, packed.auxPixels.size() * sizeof(float));
                    std::memcpy(auxBuf.contents, packed.auxPixels.data(), packed.auxPixels.size() * sizeof(float));
                }
                SpatialGpuParams sp{};
                sp.width = job.width;
                sp.height = job.bandRows;
                sp.stage = 0u;
                sp.flags[0] = 3u;
                sp.flags[1] = hasAux ? 1u : 0u;
                sp.bandDims[0] = job.item->bboxX0;
                sp.bandDims[1] = job.item->bboxY0;
                sp.bandDims[2] = job.item->bboxX1;
                sp.bandDims[3] = job.item->bboxY1;
                const NSUInteger tg = std::min<NSUInteger>(256u, context.spotHealApplyPipeline.maxTotalThreadsPerThreadgroup);
                if (tg == 0u) throw std::runtime_error("Metal Spot Heal pipeline reported zero threadgroup width");
                id<MTLCommandBuffer> command = [context.queue commandBuffer];
                id<MTLComputeCommandEncoder> encoder = command ? [command computeCommandEncoder] : nil;
                if (!encoder) throw std::runtime_error("Failed to create Metal Spot Heal band encoder");
                const NSUInteger groups = (static_cast<NSUInteger>(bandPixels) + tg - 1u) / tg;
                const bool encoded = dispatchGroups(encoder, context.spotHealApplyPipeline, sp,
                    {bandSrc, bandDst, descBuf, auxBuf}, groups, tg);
                [encoder endEncoding];
                if (!encoded) throw std::runtime_error("Failed to encode Metal Spot Heal band pass");
                commitPreLookBandCommand(state, command);
                std::memcpy(job.out,
                    static_cast<const RGB*>(bandDst.contents) + static_cast<size_t>(job.outRowOffset) * job.width,
                    static_cast<size_t>(job.outRows) * job.width * sizeof(RGB));
            }
        });
}

void runLocalMasksBandedMetal(PhotoRenderState& state, ImageData& work) {
    MetalContext& context = *state.context;
    if (!context.localMasksExecutePipeline) {
        throw GpuCapabilityLimitError("Metal local masks pipeline unavailable");
    }
    const auto preLookLimits = buildPreLookBandLimits(state);
    LocalMaskBasicV5GpuContext lmBasicCtx{};
    const LocalMaskBasicV5GpuContext* lmBasicCtxPtr = nullptr;
    if (localMasksNeedBasicV5Field(state.renderParams.processingVersion, state.renderParams.localMasks)) {
        if (state.fallbackBasicFieldW > 0u && state.fallbackBasicFieldH > 0u) {
            lmBasicCtx.fieldWidth = state.fallbackBasicFieldW;
            lmBasicCtx.fieldHeight = state.fallbackBasicFieldH;
        } else if (state.renderParams.basicToneField && !state.renderParams.basicToneField->empty()) {
            lmBasicCtx.fieldWidth = static_cast<uint32_t>(state.renderParams.basicToneField->width);
            lmBasicCtx.fieldHeight = static_cast<uint32_t>(state.renderParams.basicToneField->height);
        }
        lmBasicCtx.quantiles = state.resolvedBasicQuantiles;
        lmBasicCtx.displayInput = state.renderParams.displayInput;
        if (lmBasicCtx.hasField()) lmBasicCtxPtr = &lmBasicCtx;
    }
    id<MTLBuffer> lmBasicFieldBuf = state.basicFieldBuffer ? state.basicFieldBuffer : state.dummyFieldBuffer;
    id<MTLBuffer> ping = nil, pong = nil, work0 = nil, work1 = nil, aux = nil, weightBuf = nil;
    size_t cap = 0u;
    prelook_bands::runLocalMasksBanded(work, state.renderParams, preLookLimits,
        [&](const prelook_bands::LocalMaskBandJob& job) {
            @autoreleasepool {
                const size_t bandPixels = static_cast<size_t>(job.width) * job.bandRows;
                if (!ping || cap < job.capacityPixels) {
                    ping = nil; pong = nil; work0 = nil; work1 = nil; aux = nil; weightBuf = nil;
                    ping = makePreLookBandBuffer(context.device, job.capacityPixels * sizeof(RGB));
                    pong = makePreLookBandBuffer(context.device, job.capacityPixels * sizeof(RGB));
                    cap = job.capacityPixels;
                }
                if (job.spatial && !work0) {
                    work0 = makePreLookBandBuffer(context.device, cap * sizeof(RGB));
                    work1 = makePreLookBandBuffer(context.device, cap * sizeof(RGB));
                    aux = makePreLookBandBuffer(context.device, cap * sizeof(RGB));
                } else if (!job.spatial && work0) { work0 = nil; work1 = nil; aux = nil; }
                if (job.savedWeightOut && !weightBuf) weightBuf = makePreLookBandBuffer(context.device, cap * sizeof(float));
                std::memcpy(ping.contents, job.source, bandPixels * sizeof(RGB));
                const auto& words = job.pack->words;
                id<MTLBuffer> descBuf = makePreLookBandBuffer(context.device, words.size() * sizeof(uint32_t));
                std::memcpy(descBuf.contents, words.data(), words.size() * sizeof(uint32_t));
                id<MTLCommandBuffer> command = [context.queue commandBuffer];
                id<MTLComputeCommandEncoder> encoder = command ? [command computeCommandEncoder] : nil;
                if (!encoder) throw std::runtime_error("Failed to create Metal local masks band encoder");
                id<MTLBuffer> current = ping, next = pong;
                const char* error = encodeMetalLocalMaskLayers(encoder, context, *job.pack, job.layerBegin,
                    job.layerEnd, job.width, job.bandRows, descBuf, state.dummyFieldBuffer, lmBasicFieldBuf,
                    current, next, work0, work1, aux, job.savedWeightOut ? weightBuf : nil, true);
                [encoder endEncoding];
                if (error) throw std::runtime_error(error);
                commitPreLookBandCommand(state, command);
                if (job.savedWeightOut && weightBuf) {
                    const auto* srcW = static_cast<const float*>(weightBuf.contents) + static_cast<size_t>(job.outRowOffset) * job.width;
                    const size_t n = static_cast<size_t>(job.outRows) * job.width;
                    for (size_t i = 0; i < n; ++i) {
                        job.savedWeightOut[i] = static_cast<uint16_t>(std::lround(std::clamp(srcW[i], 0.0f, 1.0f) * 65535.0f));
                    }
                }
                if (job.modifiesImage && job.out) {
                    std::memcpy(job.out,
                        static_cast<const RGB*>(current.contents) + static_cast<size_t>(job.outRowOffset) * job.width,
                        static_cast<size_t>(job.outRows) * job.width * sizeof(RGB));
                }
            }
        }, lmBasicCtxPtr, nullptr, &state.savedMaskWeights);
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
    const BasicToneV3Field cpuFallbackField = calibrateBeforeField
        ? buildBasicToneV3Field(fieldPixels, fieldW, fieldH, fieldMatrix, exposureWb,
            +[](const RGB& linear, const void* ctx) -> RGB {
                return applyCameraCalibrationPixel(
                    linear, *static_cast<const PreparedCameraCalibration*>(ctx));
            }, &prepCal, srcW, srcH, varianceEps, unrollLuma)
        : buildBasicToneV3Field(fieldPixels, fieldW, fieldH,
            fieldMatrix, exposureWb, srcW, srcH, varianceEps, unrollLuma);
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

bool runPreLookBanded(PhotoRenderState& state, ImageData& work) {
    const RenderParams& renderParams = state.renderParams;
    MetalContext& context = *state.context;
    if (state.session) {
        state.session->releasePreLookResidentOverlap();
        if (state.sourceRevision == 0 || state.sourceRevision != state.session->sourceRevision ||
            state.inputWidth != state.session->sourceWidth || state.inputHeight != state.session->sourceHeight) {
            state.session->releaseSourceCache();
        }
    }
    struct OverrideReset {
        const MatrixStageOverride*& ref;
        ~OverrideReset() { ref = nullptr; }
    } overrideReset{state.matrixStageOverride};
    MatrixStageOverride stageOverride;
    state.matrixStageOverride = &stageOverride;
    if (!runBands(state, state.inputSpan, work, state.earlyResize, kStageMatrixBasic)) return false;
    try {
        if (state.spotHealActive) {
            std::vector<ResolvedSpotHealItem> localResolved;
            const float expScale = std::exp2(renderParams.exposureEV) * renderParams.brightness;
            const RGB expWb(expScale * renderParams.relativeWB.r, expScale * renderParams.relativeWB.g,
                expScale * renderParams.relativeWB.b);
            const auto* resolvedPtr = prelook_bands::resolveSpotHealItems(
                state.inputSpan, state.toSRGB, expWb, renderParams, localResolved);
            if (resolvedPtr) runSpotHealBandedMetal(state, work, *resolvedPtr);
        }
        static const ColorConverter::Matrix3x3 identityMatrix{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
        const bool hasCalib = (state.csValues.csFlags[0] & 1u) != 0u;
        const bool basicToneOn = renderParams.basicV3 && renderParams.basicTone.active() &&
            (state.buildBasicFieldOnGpu ||
             (renderParams.basicToneField && !renderParams.basicToneField->empty()));
        ColorScienceGpuParams csNoCalib = state.csValues;
        csNoCalib.csFlags[0] = 0u;
        auto runMatrixPass = [&](bool basicTone, const ColorScienceGpuParams& cs) -> bool {
            stageOverride.identityMatrix = true;
            stageOverride.basicTone = basicTone;
            stageOverride.cs = cs;
            return runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageMatrixBasic);
        };
        if (renderParams.basicToneGpuAfterCalibration) {
            if (hasCalib && !runMatrixPass(false, state.csValues)) return false;
            if (state.buildBasicFieldOnGpu && !uploadCpuBasicField(state, work.pixels.data(), work.width, work.height,
                    identityMatrix, RGB(1.0f, 1.0f, 1.0f), false)) return false;
            if (basicToneOn && !runMatrixPass(true, csNoCalib)) return false;
        } else {
            if (state.buildBasicFieldOnGpu && !uploadCpuBasicField(state, work.pixels.data(), work.width, work.height,
                    identityMatrix, RGB(1.0f, 1.0f, 1.0f), false)) return false;
            if ((hasCalib || basicToneOn) && !runMatrixPass(true, state.csValues)) return false;
        }
        state.matrixStageOverride = nullptr;
        if (state.analogActive && renderParams.analog.diffusionEnabled) {
            id<MTLBuffer> analogLinear = makeBuffer(context.device, state.workBytes);
            if (!analogLinear) {
                return state.failWith(GpuFailureKind::OutOfMemory,
                    GpuBackendFault::DeviceError,
                    "Failed to allocate Metal RawLab Analog linear buffer");
            }
            std::memcpy(analogLinear.contents, work.pixels.data(), state.workBytes);
            const auto st = runAnalogDiffusionMetal(
                (__bridge void*)context.device, (__bridge void*)context.queue, (__bridge void*)analogLinear,
                work.width, work.height, state.diagSrcW, state.diagSrcH, renderParams.roiMap,
                renderParams.analog, renderParams.exifFocal35mm, renderParams.displayInput, state.analogPurpose);
            if (!mapAnalogGpuError(state, st, "Metal RawLab Analog diffusion failed")) return false;
            std::memcpy(work.pixels.data(), analogLinear.contents, state.workBytes);
        }
        if (state.defringeActive &&
            !runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageDefringe)) return false;
        if (localMasksHavePreLookWork(renderParams.processingVersion, renderParams.localMasks)) runLocalMasksBandedMetal(state, work);
    } catch (const GpuCapabilityLimitError& error) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability, error.what());
    }
    if (state.analogActive && renderParams.analog.filmEnabled) {
        id<MTLBuffer> analogLinear = makeBuffer(context.device, state.workBytes);
        id<MTLBuffer> analogDisplay = makeBuffer(context.device, state.workBytes);
        if (!analogLinear || !analogDisplay) {
            return state.failWith(GpuFailureKind::OutOfMemory,
                GpuBackendFault::DeviceError,
                "Failed to allocate Metal RawLab Analog film buffers");
        }
        std::memcpy(analogLinear.contents, work.pixels.data(), state.workBytes);
        const auto st = runAnalogFilmMetal(
            (__bridge void*)context.device, (__bridge void*)context.queue,
            (__bridge void*)analogLinear, (__bridge void*)analogDisplay,
            work.width, work.height, state.diagSrcW, state.diagSrcH, renderParams.roiMap,
            renderParams.analog, renderParams.displayInput, state.analogPurpose, 0u);
        if (!mapAnalogGpuError(state, st, "Metal RawLab Analog film emulation failed")) return false;
        std::memcpy(work.pixels.data(), analogDisplay.contents, state.workBytes);
        if (renderParams.exportColorSpace != ExportColorSpace::sRGB) {
            return runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageConvertDisplayTarget);
        }
        return true;
    }
    return runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageBaseLook);
}

}

#endif
