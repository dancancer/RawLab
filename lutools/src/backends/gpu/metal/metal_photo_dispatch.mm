#if defined(__APPLE__)

#include "backends/gpu/metal/metal_photo_internal.h"
#include "base/area_resample.h"
#include "backends/gpu/common/photo_bands.h"
#include "backends/gpu/common/denoise.h"
#include "domain/effects/chroma_denoise.h"
#include "base/processing_cancellation.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace sony2fuji::metal_photo {
namespace {

struct BandRunConfig {
    uint32_t srcWidth = 0;
    uint32_t srcHeight = 0;
    uint32_t dstWidth = 0;
    uint32_t dstHeight = 0;
    uint32_t workWidth = 0;
    uint32_t workHeight = 0;
    bool resizeFirst = false;
    bool needsOutputResize = false;
    bool inplace = false;
    uint32_t halo = 0;
    uint32_t stages = 0;
    size_t srcRowBytes = 0;
    size_t workRowBytes = 0;
    size_t dstRowBytes = 0;
    size_t bandBudget = 0;
    id<MTLBuffer> uploaded = nil;
    id<MTLBuffer> a = nil;
    id<MTLBuffer> b = nil;
    id<MTLBuffer> aux1 = nil;
    id<MTLBuffer> aux2 = nil;
    id<MTLBuffer> finalBuf = nil;
    id<MTLBuffer> filmOpticsGlow = nil;
    const FilmOpticsGpuParams* filmOpticsComp = nullptr;
};

std::pair<uint32_t, uint32_t> bandRowRange(uint32_t row, uint32_t rows, uint32_t src, uint32_t dst, uint32_t padding, bool areaDownscale = false) {
    if (src == dst) {
        return {row > padding ? row - padding : 0, std::min(src, row + rows + padding + 1)};
    }
    if (areaDownscale && src > dst) {
        const auto [first, last] = areaResizeSourceRowRange(row, rows, src, dst, padding);
        return {first, last + 1u};
    }
    const float scale = dst == 1 ? 0.f : float(src - 1) / float(dst - 1);
    const uint32_t first = uint32_t(float(row) * scale);
    const uint32_t last = uint32_t(float(row + rows - 1) * scale);
    return {first > padding + 1 ? first - padding - 1 : 0, std::min(src, last + padding + 3)};
}

bool prepareBandRunConfig(
    PhotoRenderState& state,
    const GpuSourceSpan& source,
    ImageData& destination,
    bool resizeFirst,
    uint32_t stages,
    uint32_t resultWidth,
    uint32_t resultHeight,
    id<MTLBuffer> filmOpticsGlow,
    const FilmOpticsGpuParams* filmOpticsComp,
    BandRunConfig& cfg
) {
    cfg.srcWidth = static_cast<uint32_t>(source.width);
    cfg.srcHeight = static_cast<uint32_t>(source.height);
    cfg.dstWidth = resultWidth ? resultWidth : static_cast<uint32_t>(destination.width);
    cfg.dstHeight = resultHeight ? resultHeight : static_cast<uint32_t>(destination.height);
    cfg.workWidth = resizeFirst ? cfg.dstWidth : cfg.srcWidth;
    cfg.workHeight = resizeFirst ? cfg.dstHeight : cfg.srcHeight;
    cfg.resizeFirst = resizeFirst;
    cfg.needsOutputResize = cfg.workWidth != cfg.dstWidth || cfg.workHeight != cfg.dstHeight;
    cfg.stages = stages;
    cfg.filmOpticsGlow = filmOpticsGlow;
    cfg.filmOpticsComp = filmOpticsComp;

    uint32_t halo = 0;
    if ((stages & kStageDefringe) && state.defringeActive) halo += 3u;
    if ((stages & kStageNoise) && state.renderParams.noiseReduction > 0.0f) halo += 1u;
    if ((stages & kStageTexture) && state.textureActive) halo += state.texRadius;
    if (stages & kStagePostOptics) {
        if (state.sharpenV2Active) halo += state.sharpMaskRadius + std::max(state.sharpRadius, 1u) + 1u;
        else if (state.renderParams.sharpening > 0.0f) halo += 1u;
    }
    cfg.halo = halo;
    cfg.srcRowBytes = size_t(cfg.srcWidth) * sizeof(RGB);
    cfg.workRowBytes = size_t(cfg.workWidth) * sizeof(RGB);
    cfg.dstRowBytes = size_t(cfg.dstWidth) * sizeof(RGB);
#if TARGET_OS_IPHONE
    const size_t rowCap = std::max(
        state.budget, static_cast<size_t>(std::min<uint64_t>(state.iosBudget.bandBudgetBytes, SIZE_MAX)));
#else
    const size_t rowCap = state.budget;
#endif
    if (cfg.srcRowBytes > rowCap || cfg.workRowBytes > rowCap || cfg.dstRowBytes > rowCap) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability, "Image row exceeds Metal buffer limit");
    }
    cfg.inplace = (source.pixels == destination.pixels.data());
    if (cfg.inplace && (resizeFirst || cfg.srcWidth < cfg.dstWidth || cfg.srcHeight < cfg.dstHeight)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError, "Invalid inplace Metal band configuration");
    }
    const bool needAux1 = ((stages & kStageTexture) && state.textureActive &&
            !usesBasicV5Controls(state.renderParams.processingVersion)) ||
        ((stages & kStagePostOptics) && state.sharpenV2Active);
    const bool needAux2 = (stages & kStagePostOptics) && state.sharpenV2Active;
#if TARGET_OS_IPHONE
    cfg.bandBudget = static_cast<size_t>(std::min<uint64_t>(state.iosBudget.bandBudgetBytes, SIZE_MAX));
    if (cfg.bandBudget == 0 || cfg.srcRowBytes > cfg.bandBudget ||
        cfg.workRowBytes > cfg.bandBudget || cfg.dstRowBytes > cfg.bandBudget) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability, "Image row exceeds iOS Metal band memory budget");
    }
#else
    const bool areaDown = usesBasicV5Controls(state.renderParams.processingVersion);
    size_t bandBudget = metalSdrBandBytes(
        state.budget, std::max({cfg.srcRowBytes, cfg.workRowBytes, cfg.dstRowBytes}), halo);
    if ((resizeFirst && cfg.workHeight > 0 && cfg.srcHeight > cfg.workHeight) ||
        (cfg.needsOutputResize && cfg.dstHeight > 0 && cfg.workHeight > cfg.dstHeight)) {
        const auto minWork = bandRowRange(0, 1, cfg.workHeight, cfg.dstHeight, halo, areaDown);
        const auto minUpload = resizeFirst ? bandRowRange(minWork.first, minWork.second - minWork.first, cfg.srcHeight, cfg.workHeight, 0, areaDown) : minWork;
        const size_t minUploadBytes = (cfg.srcRowBytes > 0 && size_t(minUpload.second - minUpload.first) > state.budget / cfg.srcRowBytes)
            ? state.budget : size_t(minUpload.second - minUpload.first) * cfg.srcRowBytes;
        const size_t minWorkBytes = (cfg.workRowBytes > 0 && size_t(minWork.second - minWork.first) > state.budget / cfg.workRowBytes)
            ? state.budget : size_t(minWork.second - minWork.first) * cfg.workRowBytes;
        bandBudget = std::min(state.budget, std::max({bandBudget, minUploadBytes, minWorkBytes}));
    }
    cfg.bandBudget = bandBudget;
#endif
    id<MTLDevice> dev = state.context->device;
    cfg.uploaded = makeBuffer(dev, std::min(cfg.bandBudget, size_t(cfg.srcHeight) * cfg.srcRowBytes));
    cfg.a = makeBuffer(dev, std::min(cfg.bandBudget, size_t(cfg.workHeight) * cfg.workRowBytes));
    cfg.b = resizeFirst ? makeBuffer(dev, std::min(cfg.bandBudget, size_t(cfg.workHeight) * cfg.workRowBytes)) : cfg.uploaded;
    cfg.aux1 = needAux1 ? makeBuffer(dev, std::min(cfg.bandBudget, size_t(cfg.workHeight) * cfg.workRowBytes)) : nil;
    cfg.aux2 = needAux2 ? makeBuffer(dev, std::min(cfg.bandBudget, size_t(cfg.workHeight) * cfg.workRowBytes)) : nil;
    cfg.finalBuf = cfg.needsOutputResize ? makeBuffer(dev, std::min(cfg.bandBudget, size_t(cfg.dstHeight) * cfg.dstRowBytes)) : nil;
    if (!cfg.uploaded || !cfg.a || !cfg.b || (cfg.needsOutputResize && !cfg.finalBuf) ||
        (needAux1 && !cfg.aux1) || (needAux2 && !cfg.aux2)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError, "Failed to allocate Metal working buffers");
    }
    return true;
}

bool encodeBandCoreAndLookStages(
    PhotoRenderState& state,
    const BandRunConfig& cfg,
    id<MTLComputeCommandEncoder> encoder,
    const PhotoParams& params,
    uint32_t workRowOffset,
    uint32_t bandRows,
    __strong id<MTLBuffer>& current,
    __strong id<MTLBuffer>& next
) {
    MetalContext& context = *state.context;
    const RenderParams& renderParams = state.renderParams;
    const size_t bandCount = size_t(cfg.workWidth) * bandRows;
    auto run = [&](id<MTLComputePipelineState> pipeline, id<MTLTexture> texture,
                   const CachedDcp* stagesDcp = nullptr, id<MTLBuffer> extraBuffer = nil,
                   const void* extraBytes = nullptr, size_t extraBytesLen = 0) {
        if (!dispatchPhotoKernel(encoder, pipeline, params, current, next, texture,
                bandCount, stagesDcp, stagesDcp ? state.invalid : nil, extraBuffer, extraBytes, extraBytesLen)) {
            return false;
        }
        std::swap(current, next);
        return true;
    };
    if ((cfg.stages & kStageMatrixBasic) && state.matrixStageOverride != nullptr) {
        PhotoParams stageParams = params;
        if (state.matrixStageOverride->identityMatrix) {
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) stageParams.matrix[r * 3 + c] = (r == c) ? 1.0f : 0.0f;
            }
            stageParams.exposureScale = 1.0f;
            stageParams.wbR = 1.0f;
            stageParams.wbG = 1.0f;
            stageParams.wbB = 1.0f;
            stageParams.displayV5ExpActive = 0u;
        }
        if (!state.matrixStageOverride->basicTone) stageParams.basicToneActive = 0u;
        if (!dispatchPhotoKernel(encoder, context.matrixExposurePipeline, stageParams, current, next, nil,
                bandCount, nullptr, nil, state.basicFieldBuffer ? state.basicFieldBuffer : state.dummyFieldBuffer,
                &state.matrixStageOverride->cs, sizeof(state.matrixStageOverride->cs))) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to encode Metal pre-look matrix/exposure pass");
        }
        std::swap(current, next);
    } else if (cfg.stages & kStageMatrixBasic) {
        if (!run(context.matrixExposurePipeline, nil, nullptr, state.basicFieldBuffer,
                &state.csValues, sizeof(state.csValues))) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to encode Metal matrix/exposure pass");
        }
    }
    if ((cfg.stages & kStageDefringe) && state.defringeActive) {
        SpatialGpuParams sp{};
        sp.width = cfg.workWidth; sp.height = cfg.workHeight;
        sp.rowOffset = workRowOffset; sp.rows = bandRows;
        sp.srcRowOffset = workRowOffset; sp.auxRowOffset = workRowOffset;
        sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
        fillSpatialDefringeParams(renderParams.defringe, sp);
        if (!dispatchSpatialKernel(encoder, context.defringePipeline, sp,
                current, next, current, state.dummyFieldBuffer)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to encode Metal defringe pass");
        }
        std::swap(current, next);
    }
    if (cfg.stages & kStageBaseLook) {
        if (!run(state.useDcp ? context.baseDcpPipeline : context.baseLutPipeline,
                 state.useLUT ? state.cachedLUT.texture : nil, state.useDcp ? &state.cachedDcp : nullptr)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to encode Metal look pass");
        }
    }
    if ((cfg.stages & kStageConvertDisplayTarget) && params.targetGamut != 0u) {
        if (!run(context.convertDisplayTargetPipeline, nil)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to encode Metal display-to-target gamut conversion pass");
        }
    }
    return true;
}

bool encodeBandAtmosphereAndToneStages(
    PhotoRenderState& state,
    const BandRunConfig& cfg,
    id<MTLComputeCommandEncoder> encoder,
    const PhotoParams& params,
    uint32_t workRowOffset,
    uint32_t bandRows,
    __strong id<MTLBuffer>& current,
    __strong id<MTLBuffer>& next
) {
    MetalContext& context = *state.context;
    const RenderParams& renderParams = state.renderParams;
    const size_t bandCount = size_t(cfg.workWidth) * bandRows;
    auto initBandSp = [&](SpatialGpuParams& sp) {
        sp.width = cfg.workWidth; sp.height = cfg.workHeight;
        sp.rowOffset = workRowOffset; sp.rows = bandRows;
        sp.srcRowOffset = workRowOffset; sp.auxRowOffset = workRowOffset;
        sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
    };
    if ((cfg.stages & kStageDehaze) && state.dehazeActive) {
        if (renderParams.atmosphere.dehaze != 0.0f) {
            auto sp = state.dehazeParamsTemplate;
            initBandSp(sp);
            fillSpatialDehazeV5Params(renderParams.atmosphere.dehaze,
                static_cast<TargetGamut>(state.workParams.targetGamut), sp);
            fillRoiNormalizedRect(renderParams.roiMap, sp.roiRect);
            if (!dispatchSpatialKernel(encoder, context.dehazePipeline, sp,
                    current, next, current, state.dehazeFieldBuffer)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError, "Failed to encode Metal dehaze pass");
            }
            std::swap(current, next);
        }
        if (state.maskDehazeV5Active) {
            if (!encodeMetalPostLookV5Masks(state, encoder, cfg.workWidth, cfg.workHeight,
                    workRowOffset, bandRows, false, LocalMaskPostLookV5Kind::Dehaze, current, next)) return false;
        }
    }
    if (cfg.stages & kStageTone) {
        if (!encodeMetalToneAndContrastMasks(state, encoder, params, cfg.workWidth, cfg.workHeight,
                workRowOffset, bandRows, false, current, next)) return false;
    }
    if ((cfg.stages & kStageNoise) && renderParams.noiseReduction > 0.0f) {
        if (!dispatchPhotoKernel(encoder, context.noisePipeline, params, current, next, nil, bandCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to encode Metal noise reduction pass");
        }
        std::swap(current, next);
    }
    if ((cfg.stages & kStageClarity) && renderParams.atmosphere.clarity != 0.0f) {
        auto sp = state.clarityParamsTemplate;
        initBandSp(sp);
        fillSpatialClarityV5Params(renderParams.atmosphere.clarity,
            static_cast<TargetGamut>(state.workParams.targetGamut), sp);
        fillRoiNormalizedRect(renderParams.roiMap, sp.roiRect);
        if (!dispatchSpatialKernel(encoder, context.clarityPipeline, sp,
                current, next, current, state.clarityFieldBuffer)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to encode Metal clarity pass");
        }
        std::swap(current, next);
    }
    if ((cfg.stages & kStageMaskClarity) && state.maskClarityV5Active) {
        id<MTLBuffer> mBuf = (renderParams.atmosphere.clarity != 0.0f) ? state.maskClarityFieldBuffer : state.clarityFieldBuffer;
        const auto& mP = (renderParams.atmosphere.clarity != 0.0f) ? state.maskClarityParamsTemplate : state.clarityParamsTemplate;
        const LocalMaskDehazeV5GpuContext clCtx = LocalMaskDehazeV5GpuContext::makeClarity(
            mP.flags[1], mP.flags[2], static_cast<TargetGamut>(state.workParams.targetGamut), false, false);
        if (!encodeMetalPostLookV5Masks(state, encoder, cfg.workWidth, cfg.workHeight,
                workRowOffset, bandRows, false, LocalMaskPostLookV5Kind::Clarity, current, next, mBuf, &clCtx)) return false;
    }
    if ((cfg.stages & kStageTexture) && state.textureActive) {
        if (usesBasicV5Controls(renderParams.processingVersion)) {
            if (!encodeMetalTextureV5Stage(state, encoder, cfg.workWidth, cfg.workHeight,
                    workRowOffset, bandRows, false, current, next)) return false;
        } else {
            SpatialGpuParams sp{};
            initBandSp(sp);
            sp.strength = renderParams.atmosphere.texture;
            fillSpatialGaussianWeights(state.texSigma, 12, sp);
            if (!dispatchSpatialKernel(encoder, context.textureBlurHPipeline, sp,
                    current, cfg.aux1, current, state.dummyFieldBuffer) ||
                !dispatchSpatialKernel(encoder, context.textureApplyVPipeline, sp,
                    current, next, cfg.aux1, state.dummyFieldBuffer)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError, "Failed to encode Metal texture pass");
            }
            std::swap(current, next);
        }
    }
    if ((cfg.stages & kStageFilmOptics) && renderParams.filmOptics.active() &&
        cfg.filmOpticsGlow != nil && cfg.filmOpticsComp != nullptr) {
        auto comp = *cfg.filmOpticsComp;
        comp.width = cfg.workWidth; comp.height = cfg.workHeight;
        comp.rowOffset = workRowOffset; comp.rows = bandRows;
        if (usesSceneGamutCompression(renderParams.processingVersion)) comp.passFlags |= 2u;
        fillRoiNormalizedRect(renderParams.roiMap, comp.roiRect);
        if (!dispatchFilmOpticsKernel(encoder, context.filmOpticsCompositePipeline, comp,
                current, 0, next, 0, cfg.filmOpticsGlow, 0, bandCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to encode Metal film optics composite pass");
        }
        std::swap(current, next);
    }
    return true;
}

bool encodeBandPostOpticsAndResize(
    PhotoRenderState& state,
    const BandRunConfig& cfg,
    id<MTLComputeCommandEncoder> encoder,
    const PhotoParams& params,
    uint32_t row,
    uint32_t rows,
    uint32_t workRowOffset,
    uint32_t bandRows,
    __strong id<MTLBuffer>& current,
    __strong id<MTLBuffer>& next
) {
    MetalContext& context = *state.context;
    const RenderParams& renderParams = state.renderParams;
    const size_t bandCount = size_t(cfg.workWidth) * bandRows;
    if (cfg.stages & kStagePostOptics) {
        if (state.sharpenV2Active) {
            SpatialGpuParams spSharp{};
            spSharp.width = cfg.workWidth; spSharp.height = cfg.workHeight;
            spSharp.rowOffset = workRowOffset; spSharp.rows = bandRows;
            spSharp.srcRowOffset = workRowOffset; spSharp.auxRowOffset = workRowOffset;
            spSharp.bandDims[0] = bandRows; spSharp.bandDims[1] = bandRows;
            fillSpatialSharpenV2Params(renderParams.sharpening, renderParams.sharpenV2, spSharp,
                usesSceneGamutCompression(renderParams.processingVersion));
            fillSpatialGaussianWeights(state.sharpSigma, 9, spSharp);
            if (!dispatchSpatialKernel(encoder, context.sharpenPrepHPipeline, spSharp,
                    current, cfg.aux1, current, state.dummyFieldBuffer) ||
                !dispatchSpatialKernel(encoder, context.sharpenPrepVPipeline, spSharp,
                    cfg.aux1, cfg.aux2, cfg.aux1, state.dummyFieldBuffer)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError, "Failed to encode Metal sharpen v2 prep pass");
            }
            id<MTLBuffer> sharpenAux = cfg.aux2;
            auto spApply = spSharp;
            if (state.sharpMaskRadius > 0u) {
                auto spMask = spSharp;
                fillSpatialGaussianWeights(0.5f * state.sharpSigma, 5, spMask);
                if (!dispatchSpatialKernel(encoder, context.sharpenMaskHPipeline, spMask,
                        cfg.aux2, cfg.aux1, cfg.aux2, state.dummyFieldBuffer)) {
                    return state.failWith(GpuFailureKind::ProcessingError,
                        GpuBackendFault::DeviceError, "Failed to encode Metal sharpen v2 mask pass");
                }
                sharpenAux = cfg.aux1;
                spApply = spMask;
            }
            if (!dispatchSpatialKernel(encoder, context.sharpenApplyPipeline, spApply,
                    current, next, sharpenAux, state.dummyFieldBuffer)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError, "Failed to encode Metal sharpen v2 apply pass");
            }
            std::swap(current, next);
        } else if (renderParams.sharpening > 0.0f) {
            if (!dispatchPhotoKernel(encoder, context.sharpenPipeline, params, current, next, nil, bandCount)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError, "Failed to encode Metal sharpen pass");
            }
            std::swap(current, next);
        }
        if (renderParams.effects.active()) {
            float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
            fillRoiNormalizedRect(renderParams.roiMap, roiRect);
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
                cfg.workWidth, cfg.workHeight, fxOpts, workRowOffset, bandRows,
                effFullW, effFullH, roiRect[0], roiRect[1], roiRect[2], roiRect[3]
            };
            if (!dispatchEffectsKernel(encoder, context.effectsPipeline, values, current, next, bandCount)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError, "Failed to encode Metal photo effects pass");
            }
            std::swap(current, next);
        }
    }
    if (cfg.needsOutputResize) {
        auto resize = makeParams(cfg.workWidth, cfg.workHeight, cfg.dstWidth, cfg.dstHeight,
            state.toSRGB, state.toFGamut, renderParams, nullptr, state.lutStrength, false);
        resize.srcRowOffset = workRowOffset; resize.dstRowOffset = row;
        resize.srcRows = bandRows; resize.dstRows = rows;
        if (!dispatchPhotoKernel(encoder, context.resizePipeline, resize,
                current, cfg.finalBuf, nil, size_t(cfg.dstWidth) * rows)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to encode Metal output resize pass");
        }
    }
    return true;
}

bool executeSingleBand(
    PhotoRenderState& state,
    const BandRunConfig& cfg,
    const GpuSourceSpan& source,
    ImageData& destination,
    std::vector<RGB>& previousRows,
    uint32_t& previousFirst,
    uint32_t& previousEnd,
    uint32_t& row
) {
    const bool areaDown = usesBasicV5Controls(state.renderParams.processingVersion);
    uint32_t rows = std::min<size_t>(cfg.dstHeight - row, cfg.bandBudget / cfg.dstRowBytes);
    auto work = bandRowRange(row, rows, cfg.workHeight, cfg.dstHeight, cfg.halo, areaDown);
    auto upload = cfg.resizeFirst ? bandRowRange(work.first, work.second - work.first, cfg.srcHeight, cfg.workHeight, 0, areaDown) : work;
    while (rows > 1 && (size_t(work.second - work.first) * cfg.workRowBytes > cfg.bandBudget ||
           size_t(upload.second - upload.first) * cfg.srcRowBytes > cfg.bandBudget)) {
        rows = (rows + 1) / 2;
        work = bandRowRange(row, rows, cfg.workHeight, cfg.dstHeight, cfg.halo, areaDown);
        upload = cfg.resizeFirst ? bandRowRange(work.first, work.second - work.first, cfg.srcHeight, cfg.workHeight, 0, areaDown) : work;
    }
    const size_t uploadBytes = size_t(upload.second - upload.first) * cfg.srcRowBytes;
    const size_t workBytesLocal = size_t(work.second - work.first) * cfg.workRowBytes;
    const size_t destinationBytes = size_t(rows) * cfg.dstRowBytes;
    if (state.localReport.bandRows == 0u) {
        state.localReport.bandRows = rows;
        state.localReport.haloRows = cfg.halo;
    }
    if (uploadBytes > cfg.bandBudget || workBytesLocal > cfg.bandBudget) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability, "Image band exceeds Metal buffer limit");
    }
    std::memcpy(cfg.uploaded.contents, source.pixels + size_t(upload.first) * cfg.srcWidth, uploadBytes);
    if (cfg.inplace && upload.first < previousEnd) {
        if (upload.first < previousFirst) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Invalid inplace Metal overlap");
        }
        const size_t count = size_t(previousEnd - upload.first) * cfg.srcWidth;
        std::memcpy(cfg.uploaded.contents, previousRows.data() + size_t(upload.first - previousFirst) * cfg.srcWidth,
            count * sizeof(RGB));
    }
    if (cfg.inplace) {
        previousEnd = upload.second;
        previousFirst = row + rows < cfg.dstHeight ?
            bandRowRange(row + rows, 1, cfg.srcHeight, cfg.dstHeight, cfg.halo, areaDown).first : previousEnd;
        previousFirst = std::min(previousFirst, previousEnd);
        const auto* original = static_cast<const RGB*>(cfg.uploaded.contents);
        previousRows.assign(original + size_t(previousFirst - upload.first) * cfg.srcWidth,
            original + size_t(previousEnd - upload.first) * cfg.srcWidth);
    }

    MetalContext& context = *state.context;
    id<MTLCommandBuffer> command = [context.queue commandBuffer];
    id<MTLComputeCommandEncoder> encoder = command ? [command computeCommandEncoder] : nil;
    if (!encoder) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError, "Failed to create Metal command encoder");
    }
    struct BandEncoderGuard {
        id<MTLComputeCommandEncoder> __strong& enc;
        ~BandEncoderGuard() { if (enc) { [enc endEncoding]; enc = nil; } }
    } bandEncoderGuard{encoder};

    if (state.useDcp) *static_cast<uint32_t*>(state.invalid.contents) = 0;
    id<MTLBuffer> current = cfg.uploaded;
    id<MTLBuffer> next = cfg.a;
    if (cfg.resizeFirst) {
        auto rParams = makeParams(cfg.srcWidth, cfg.srcHeight, cfg.workWidth, cfg.workHeight,
            state.toSRGB, state.toFGamut, state.renderParams, nullptr, state.lutStrength, false);
        rParams.srcRowOffset = upload.first; rParams.dstRowOffset = work.first;
        rParams.srcRows = upload.second - upload.first; rParams.dstRows = work.second - work.first;
        if (!dispatchPhotoKernel(encoder, context.resizePipeline, rParams, current, cfg.a, nil,
                size_t(cfg.workWidth) * rParams.dstRows)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to encode Metal resize pass");
        }
        current = cfg.a;
        next = cfg.b;
    }
    const uint32_t bandRows = work.second - work.first;
    auto params = makeParams(cfg.workWidth, bandRows, cfg.dstWidth, cfg.dstHeight,
        state.toSRGB, state.toFGamut, state.renderParams, state.useLUT ? &state.cachedLUT : nullptr, state.lutStrength,
        true, &state.resolvedBasicQuantiles);
    if (state.buildBasicFieldOnGpu && state.fallbackBasicFieldW > 0 && state.fallbackBasicFieldH > 0) {
        params.basicFieldWidth = state.fallbackBasicFieldW;
        params.basicFieldHeight = state.fallbackBasicFieldH;
        params.basicToneActive = (state.renderParams.basicV3 && state.renderParams.basicTone.active()) ? 1u : 0u;
    }
    params.srcRowOffset = work.first;
    params.fullWorkHeight = cfg.workHeight;

    if (!encodeBandCoreAndLookStages(state, cfg, encoder, params, work.first, bandRows, current, next) ||
        !encodeBandAtmosphereAndToneStages(state, cfg, encoder, params, work.first, bandRows, current, next) ||
        !encodeBandPostOpticsAndResize(state, cfg, encoder, params, row, rows, work.first, bandRows, current, next)) {
        return false;
    }
    [encoder endEncoding];
    encoder = nil;
    [command commit];
    [command waitUntilCompleted];
    if (state.session) ++state.session->commandBuffers;
    if (command.status != MTLCommandBufferStatusCompleted ||
        (state.useDcp && *static_cast<const uint32_t*>(state.invalid.contents) != 0)) {
        const char* detail = command.error ? command.error.localizedDescription.UTF8String : nullptr;
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            detail && *detail ? detail : "Metal command buffer execution failed");
    }
    if (cfg.needsOutputResize) {
        std::memcpy(destination.pixels.data() + size_t(row) * cfg.dstWidth, cfg.finalBuf.contents, destinationBytes);
    } else {
        const RGB* bandOut = static_cast<const RGB*>(current.contents) + size_t(row - work.first) * cfg.dstWidth;
        std::memcpy(destination.pixels.data() + size_t(row) * cfg.dstWidth, bandOut, destinationBytes);
    }
    row += rows;
    return true;
}

bool runBandedPostWorkStages(
    PhotoRenderState& state,
    ImageData& work,
    ImageData& result,
    uint32_t bandOutW,
    uint32_t bandOutH,
    bool preLookDone
) {
    const RenderParams& renderParams = state.renderParams;
    if (state.needDehazeAnalysis) {
        if (!preLookDone && !runBands(state, state.inputSpan, work, state.earlyResize, kStagePreLook)) {
            return false;
        }
        DehazeAnalysis localDehaze;
        const auto& dehazeState = resolveDehazeAnalysis(
            work, renderParams.dehazeCache, state.diagSrcW, state.diagSrcH, renderParams.processingVersion,
            localDehaze, static_cast<TargetGamut>(state.workParams.targetGamut));
        std::vector<float> dehazeData;
        packDehazeAnalysisBuffer(dehazeState, dehazeData, state.dehazeParamsTemplate);
        if (state.session) state.session->dehazeGpuKey = 0;
        state.dehazeFieldBuffer = acquireFloatBuffer(
            state.context->device, state.session ? &state.session->dehazeFieldBuf : nullptr, dehazeData, state.budget);
        if (!state.dehazeFieldBuffer) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to upload Metal dehaze field buffer");
        }
        if (renderParams.chromaDenoise == 0 && !state.needClarityAnalysis && !state.needFilmOpticsBuild) {
            result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
            return runBands(state, GpuSourceSpan::fromImageData(work), result, false,
                kStageDehaze | kStageTone | kStageNoise | kStageClarity | kStagePostClarity,
                0, 0, state.preFilmOpticsGlow, state.hasPreFilmOptics ? &state.preFilmOpticsComp : nullptr);
        }
        if (!runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageDehaze | kStageTone)) return false;
    } else {
        const uint32_t preStage = preLookDone ? 0u : kStagePreLook;
        const uint32_t earlyStages = (renderParams.chromaDenoise == 0 && !state.needClarityAnalysis)
            ? (preStage | kStageDehaze | kStageTone | kStageNoise | kStageClarity | kStageMaskClarity | kStageTexture)
            : (preStage | kStageDehaze | kStageTone);
        if (!runBands(state, preLookDone ? GpuSourceSpan::fromImageData(work) : state.inputSpan, work,
                preLookDone ? false : state.earlyResize, earlyStages)) return false;
    }

    if (!runBandedChromaStage(state, work)) return false;

    if (state.needClarityAnalysis) {
        if (renderParams.noiseReduction > 0.0f &&
            !runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageNoise)) return false;
        ClarityField localClarity;
        const TargetGamut gamut = static_cast<TargetGamut>(state.workParams.targetGamut);
        const auto& clarityState = resolveClarityField(
            work, renderParams.clarityCache, state.diagSrcW, state.diagSrcH, renderParams.processingVersion, localClarity, gamut);
        std::vector<float> clarityData;
        packClarityFieldBuffer(clarityState, clarityData, state.clarityParamsTemplate);
        if (state.session) state.session->clarityGpuKey = 0;
        state.clarityFieldBuffer = acquireFloatBuffer(
            state.context->device, state.session ? &state.session->clarityFieldBuf : nullptr, clarityData, state.budget);
        if (!state.clarityFieldBuffer) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError, "Failed to upload Metal clarity field buffer");
        }
        if (state.needMaskClarityAnalysis) {
            if (!runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageClarity)) return false;
            ClarityField localMaskClarity;
            const auto& maskCl = resolveClarityField(
                work, renderParams.maskClarityCache, state.diagSrcW, state.diagSrcH, renderParams.processingVersion, localMaskClarity, gamut);
            std::vector<float> mData;
            packClarityFieldBuffer(maskCl, mData, state.maskClarityParamsTemplate);
            if (state.session) state.session->maskClarityGpuKey = 0;
            state.maskClarityFieldBuffer = acquireFloatBuffer(
                state.context->device, state.session ? &state.session->maskClarityFieldBuf : nullptr, mData, state.budget);
            if (!state.maskClarityFieldBuffer) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError, "Failed to upload Metal mask clarity field buffer");
            }
            if (!state.needFilmOpticsBuild) {
                result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
                return runBands(state, GpuSourceSpan::fromImageData(work), result, false, kStageMaskClarity | kStagePostClarity,
                    0, 0, state.preFilmOpticsGlow, state.hasPreFilmOptics ? &state.preFilmOpticsComp : nullptr);
            }
            if (!runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageMaskClarity | kStageTexture)) return false;
        } else if (!state.needFilmOpticsBuild) {
            result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
            return runBands(state, GpuSourceSpan::fromImageData(work), result, false, kStageClarity | kStageMaskClarity | kStagePostClarity,
                0, 0, state.preFilmOpticsGlow, state.hasPreFilmOptics ? &state.preFilmOpticsComp : nullptr);
        } else {
            if (!runBands(state, GpuSourceSpan::fromImageData(work), work, false, kStageClarity | kStageMaskClarity | kStageTexture)) return false;
        }
    } else if (!state.needFilmOpticsBuild) {
        result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
        return runBands(state, GpuSourceSpan::fromImageData(work), result, false,
            kStageNoise | kStageClarity | kStageMaskClarity | kStagePostClarity,
            0, 0, state.preFilmOpticsGlow, state.hasPreFilmOptics ? &state.preFilmOpticsComp : nullptr);
    } else if (state.needDehazeAnalysis || renderParams.chromaDenoise != 0) {
        if ((renderParams.noiseReduction > 0.0f || state.clarityActive || state.textureActive) &&
            !runBands(state, GpuSourceSpan::fromImageData(work), work, false,
                kStageNoise | kStageClarity | kStageMaskClarity | kStageTexture)) return false;
    }

    id<MTLBuffer> filmOpticsGlow = nil;
    FilmOpticsGpuParams filmOpticsComp{};
    if (!buildMetalFilmOpticsGlow(state, work, renderParams.filmOptics, filmOpticsGlow, filmOpticsComp)) {
        return false;
    }
    result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
    return runBands(state, GpuSourceSpan::fromImageData(work), result, false,
        kStageFilmOptics | kStagePostOptics, 0, 0, filmOpticsGlow, &filmOpticsComp);
}

bool executeBandedRender(PhotoRenderState& state, ImageData& output) {
    const RenderParams& renderParams = state.renderParams;
    if (state.buildBasicFieldOnGpu && !state.hasPreLookLinearStages) {
        const RGB unitWb = renderParams.basicToneGpuUnitWB;
        const float scalarExp = renderParams.basicToneGpuScalarExposure;
        if (!uploadCpuBasicField(state, state.inputSpan.pixels, state.inputSpan.width, state.inputSpan.height,
                state.toSRGB, RGB(scalarExp * unitWb.r, scalarExp * unitWb.g, scalarExp * unitWb.b),
                renderParams.basicToneGpuAfterCalibration)) {
            return false;
        }
    }
    const uint32_t bandOutW = state.doGeom ? state.inputWidth : state.targetWidth;
    const uint32_t bandOutH = state.doGeom ? state.inputHeight : state.targetHeight;
    ImageData result;
    const bool preLookDone = state.analogActive || state.hasPreLookLinearStages;
    if (!state.needDehazeAnalysis && renderParams.chromaDenoise == 0 &&
        !state.needClarityAnalysis && !state.needFilmOpticsBuild && !preLookDone) {
        result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
        if (!runBands(state, state.inputSpan, result, state.earlyResize,
                kStagePreLook | kStageDehaze | kStageTone | kStageNoise | kStageClarity | kStageMaskClarity | kStagePostClarity,
                0, 0, state.preFilmOpticsGlow, state.hasPreFilmOptics ? &state.preFilmOpticsComp : nullptr)) {
            return false;
        }
    } else {
        ImageData work(static_cast<int>(state.processingWidth), static_cast<int>(state.processingHeight));
        if (state.hasPreLookLinearStages) {
            if (!runPreLookBanded(state, work)) return false;
            if (!state.needDehazeAnalysis && renderParams.chromaDenoise == 0 &&
                !state.needClarityAnalysis && !state.needFilmOpticsBuild) {
                result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
                if (!runBands(state, GpuSourceSpan::fromImageData(work), result, false,
                        kStageDehaze | kStageTone | kStageNoise | kStageClarity | kStageMaskClarity | kStagePostClarity,
                        0, 0, state.preFilmOpticsGlow, state.hasPreFilmOptics ? &state.preFilmOpticsComp : nullptr)) {
                    return false;
                }
                checkProcessingCancellation();
                output = std::move(result);
                state.executedTier = GpuExecutionTier::Banded;
                return true;
            }
        } else if (state.analogActive) {
            if (!runBandedAnalogPath(state, work)) return false;
            if (!state.needDehazeAnalysis && renderParams.chromaDenoise == 0 &&
                !state.needClarityAnalysis && !state.needFilmOpticsBuild) {
                result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
                if (!runBands(state, GpuSourceSpan::fromImageData(work), result, false,
                        kStageDehaze | kStageTone | kStageNoise | kStageClarity | kStageMaskClarity | kStagePostClarity,
                        0, 0, state.preFilmOpticsGlow, state.hasPreFilmOptics ? &state.preFilmOpticsComp : nullptr)) {
                    return false;
                }
                checkProcessingCancellation();
                output = std::move(result);
                state.executedTier = GpuExecutionTier::Banded;
                return true;
            }
        }
        if (!runBandedPostWorkStages(state, work, result, bandOutW, bandOutH, preLookDone)) {
            return false;
        }
    }
    checkProcessingCancellation();
    output = std::move(result);
    state.executedTier = GpuExecutionTier::Banded;
    return true;
}

}

bool runBands(
    PhotoRenderState& state,
    const GpuSourceSpan& source,
    ImageData& destination,
    bool resizeFirst,
    uint32_t stages,
    uint32_t resultWidth,
    uint32_t resultHeight,
    id<MTLBuffer> filmOpticsGlow,
    const FilmOpticsGpuParams* filmOpticsComp
) {
    BandRunConfig cfg;
    if (!prepareBandRunConfig(state, source, destination, resizeFirst, stages,
            resultWidth, resultHeight, filmOpticsGlow, filmOpticsComp, cfg)) {
        return false;
    }
    std::vector<RGB> previousRows;
    uint32_t previousFirst = 0, previousEnd = 0;
    for (uint32_t row = 0; row < cfg.dstHeight;) {
        checkProcessingCancellation();
        @autoreleasepool {
            if (!executeSingleBand(state, cfg, source, destination, previousRows, previousFirst, previousEnd, row)) {
                return false;
            }
        }
    }
    destination.width = cfg.dstWidth;
    destination.height = cfg.dstHeight;
    destination.pixels.resize(size_t(cfg.dstWidth) * cfg.dstHeight);
    return true;
}

bool renderPhotoMetalImpl(
    const GpuSourceSpan& inputSpan,
    ColorSpace inputSpace,
    const RenderParams& renderParams,
    uint32_t targetWidth,
    uint32_t targetHeight,
    ImageData& output,
    GpuRenderOutcome& outcome,
    MetalPhotoSession* session,
    uint64_t sourceRevision,
    GpuExecutionReport* reportOut
) {
    outcome = {};
    if (reportOut) *reportOut = {};
    PhotoRenderState state{inputSpan, inputSpace, renderParams, targetWidth, targetHeight, outcome, session, sourceRevision};
    struct MetalReportGuard {
        GpuExecutionReport* out;
        GpuExecutionReport& report;
        GpuExecutionTier& actualTier;
        ~MetalReportGuard() {
            if (!out) return;
            report.tier = actualTier;
            if (actualTier != GpuExecutionTier::PartialResident &&
                actualTier != GpuExecutionTier::Banded) {
                report.bandRows = 0;
                report.haloRows = 0;
            }
            *out = report;
        }
    } reportGuard{reportOut, state.localReport, state.executedTier};
    if (session) {
        session->lastResident = false;
        session->lastSourceZeroCopy = false;
    }
    if (!preparePhotoRenderState(state)) return false;
    if (state.fullResident) return executeResidentRender(state, output);
    return executeBandedRender(state, output);
}

}

#endif
