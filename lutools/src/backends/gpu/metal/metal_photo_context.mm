#if defined(__APPLE__)

#include "backends/gpu/metal/metal_photo_internal.h"
#include "backends/gpu/common/metal_library_loader.h"
#include "backends/gpu/metal/photo_metal_shaders.h"
#include "backends/gpu/metal/metal_dcp_shader.h"
#include "backends/gpu/metal/metal_effects_shader.h"
#include "base/simulated_vram.h"
#include "domain/gpu_plan/gpu_execution_plan.h"
#include "domain/gpu_plan/photo_gpu_stages.h"
#include "domain/color/photo_lut.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace sony2fuji::metal_photo {
namespace {

const std::string& kShaderSource = photoCoreMetalShaderSource();
const std::string& kSpatialShaderSource = photoSpatialMetalShaderSource();

void populatePhotoCurvesAndGrading(PhotoParams& params, const RenderParams& renderParams, bool includeOptionalCurves) {
    if (includeOptionalCurves) {
        const auto custom = toneCurveGpuParameters(renderParams.customCurve);
        params.customCurveCount = custom.count;
        if (custom.count) {
            std::memcpy(params.curveRanges, custom.ranges, sizeof(custom.ranges));
            for (uint32_t i = 0; i < custom.count; ++i) {
                params.curveTangents[i][0] = custom.tangents[i][0];
                params.curveTangents[i][1] = custom.tangents[i][1];
            }
        }
        for (size_t ch = 0; ch < 3; ++ch) {
            const auto chParams = toneCurveGpuParameters(renderParams.channelCurves[ch]);
            params.channelCurveCount[ch] = chParams.count;
            if (chParams.count) {
                std::memcpy(params.channelCurveRanges[ch], chParams.ranges, sizeof(chParams.ranges));
                for (uint32_t i = 0; i < chParams.count; ++i) {
                    params.channelCurveTangents[ch][i][0] = chParams.tangents[i][0];
                    params.channelCurveTangents[ch][i][1] = chParams.tangents[i][1];
                }
            }
        }
        params.curveApplyToLuminosity = renderParams.curveApplyToLuminosity ? 1u : 0u;
        const auto parametric = toneCurveParametricGpuParameters(renderParams.parametricCurve);
        params.parametricActive = parametric.active;
        std::memcpy(params.parametricAmps, parametric.amps, sizeof(parametric.amps));
        std::memcpy(params.parametricSplits, parametric.splits, sizeof(parametric.splits));
        params.hslEnabled = renderParams.hsl.active();
        params.blackPoint = renderParams.toneControls.blackPoint;
        params.whitePoint = renderParams.toneControls.whitePoint;
        params.vibrance = renderParams.toneControls.vibrance;
        const auto grading = colorGradingParameters(renderParams.colorGrading);
        for (size_t zone = 0; zone < 4; ++zone) {
            params.colorGrading[zone * 3] = grading.coefficients[zone].r;
            params.colorGrading[zone * 3 + 1] = grading.coefficients[zone].g;
            params.colorGrading[zone * 3 + 2] = grading.coefficients[zone].b;
            params.colorGradingLuminance[zone] = grading.luminance[zone];
        }
        params.colorGradingBlending = grading.blending;
        params.colorGradingBalance = grading.balance;
        std::copy(renderParams.hsl.hue.begin(), renderParams.hsl.hue.end(), params.hslHue);
        std::copy(renderParams.hsl.saturation.begin(), renderParams.hsl.saturation.end(), params.hslSaturation);
        std::copy(renderParams.hsl.lightness.begin(), renderParams.hsl.lightness.end(), params.hslLightness);
    } else {
        const auto grading = colorGradingParameters(ColorGradingOptions{});
        for (size_t zone = 0; zone < 4; ++zone) {
            params.colorGrading[zone * 3] = grading.coefficients[zone].r;
            params.colorGrading[zone * 3 + 1] = grading.coefficients[zone].g;
            params.colorGrading[zone * 3 + 2] = grading.coefficients[zone].b;
            params.colorGradingLuminance[zone] = grading.luminance[zone];
        }
        params.colorGradingBlending = grading.blending;
        params.colorGradingBalance = grading.balance;
    }
}

void populatePhotoBasicToneField(PhotoParams& params, uint32_t srcWidth, uint32_t srcHeight,
                                 const RenderParams& renderParams,
                                 const BasicToneGuideQuantiles* basicQuantiles) {
    params.basicV3 = renderParams.basicV3 ? 1u : 0u;
    const bool hasCpuField = renderParams.basicToneField && !renderParams.basicToneField->empty();
    const bool needField = renderParamsNeedBasicToneField(renderParams) &&
        (hasCpuField || renderParams.computeBasicToneFieldOnGpu);
    const bool bt = renderParams.basicV3 && renderParams.basicTone.active() &&
        (hasCpuField || renderParams.computeBasicToneFieldOnGpu);
    params.basicToneActive = bt ? 1u : 0u;
    if (needField && hasCpuField) {
        params.basicFieldWidth = static_cast<uint32_t>(renderParams.basicToneField->width);
        params.basicFieldHeight = static_cast<uint32_t>(renderParams.basicToneField->height);
    } else if (needField) {
        const int diagW = renderParams.atmosphereSourceWidth > 0
            ? renderParams.atmosphereSourceWidth : static_cast<int>(srcWidth);
        const int diagH = renderParams.atmosphereSourceHeight > 0
            ? renderParams.atmosphereSourceHeight : static_cast<int>(srcHeight);
        const double scale = std::min(1.0, 768.0 / std::max(1, std::max(diagW, diagH)));
        params.basicFieldWidth = static_cast<uint32_t>(
            std::max(1, std::min(static_cast<int>(srcWidth), static_cast<int>(std::lround(diagW * scale)))));
        params.basicFieldHeight = static_cast<uint32_t>(
            std::max(1, std::min(static_cast<int>(srcHeight), static_cast<int>(std::lround(diagH * scale)))));
    } else {
        params.basicFieldWidth = 1u;
        params.basicFieldHeight = 1u;
    }
    params.fullWorkHeight = srcHeight;
    params.basicHighlights = bt ? std::clamp(renderParams.basicTone.highlights, -1.0f, 1.0f) : 0.0f;
    params.basicShadows = bt ? std::clamp(renderParams.basicTone.shadows, -1.0f, 1.0f) : 0.0f;
    const BasicToneGuideQuantiles q = basicQuantiles ? *basicQuantiles : BasicToneGuideQuantiles{};
    const auto btV5 = resolveGpuBasicToneV5GainParams(renderParams, q);
    params.basicToneV5[0] = btV5.sLo;
    params.basicToneV5[1] = btV5.sSpan;
    params.basicToneV5[2] = btV5.sCoeff;
    params.basicToneV5[3] = btV5.hLo;
    params.basicToneV5[4] = btV5.hSpan;
    params.basicToneV5[5] = btV5.hCoeff;
    params.basicToneV5[6] = btV5.displayMix;
}

}

bool validateAndInitPipelines(PhotoRenderState& state) {
    if (!state.inputSpan.valid() || state.targetWidth == 0 || state.targetHeight == 0 ||
        !state.renderParams.validForGpu()) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Image dimensions or parameters invalid for Metal");
    }
    if (!checkedCount(static_cast<uint32_t>(state.inputSpan.width),
                      static_cast<uint32_t>(state.inputSpan.height), &state.inputCount) ||
        !checkedCount(state.targetWidth, state.targetHeight, &state.targetCount)) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Image pixel count exceeds Metal 32-bit limit");
    }

    MetalContext& context = metalContext();
    state.context = &context;
    if (!context.device) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::NoAdapter,
            "No Metal GPU device available");
    }
    if (!context.ready) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Metal shader or pipeline initialization failed");
    }
    if (state.renderParams.effects.active() && !ensureMetalEffectsPipeline(context)) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Metal photo effects pipeline unavailable");
    }
    if (state.renderParams.filmOptics.active() && !ensureMetalFilmOpticsPipelines(context)) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Metal film optics pipeline unavailable");
    }
    const bool needsSpatial = state.renderParams.spotHeal.active() ||
        state.renderParams.localMasks.active() ||
        state.renderParams.defringe.active() ||
        state.renderParams.atmosphere.active() ||
        (state.renderParams.sharpening > 0.0f && state.renderParams.sharpenV2.luminanceV2) ||
        state.renderParams.chromaDenoise != 0;
    if (needsSpatial && !ensureMetalSpatialPipelines(context)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Metal spatial shader or pipeline initialization failed");
    }
    state.analogActive = state.renderParams.analog.active();
    if (state.analogActive && !analogSupportsMetalGpu()) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "RawLab Analog Metal GPU backend is unavailable");
    }
    state.suppressBaseLook = state.renderParams.analog.filmEnabled;
    state.lutStrength = std::max(0.0f, std::min(2.0f, state.renderParams.lutStrength));
    state.useLUT = !state.suppressBaseLook && state.renderParams.lut && state.lutStrength > 0.0f;
    if (state.useLUT && state.renderParams.lut->requiresCPU()) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "LUT requires CPU evaluation");
    }
    state.useDcp = !state.suppressBaseLook && state.renderParams.dcp && state.lutStrength > 0.0f;
    if (state.useDcp && state.useLUT) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Cannot combine DCP look and 3D LUT in Metal pass");
    }
    if (state.useDcp && !ensureMetalDcpPipeline(context)) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Metal DCP look pipeline unavailable");
    }
    return true;
}

bool setupBudgetAndLookBuffers(PhotoRenderState& state) {
    MetalContext& context = *state.context;
    const RenderParams& renderParams = state.renderParams;
#if TARGET_OS_IPHONE
    state.iosBudget = currentIosMetalMemoryBudget(context.device);
    state.budget = static_cast<size_t>(std::min<uint64_t>(state.iosBudget.legacyResidentBufferBytes, SIZE_MAX));
    state.smallBufferBudget = static_cast<size_t>(std::min<uint64_t>(state.iosBudget.maxBufferBytes, SIZE_MAX));
    const uint32_t preInputW = static_cast<uint32_t>(state.inputSpan.width);
    const uint32_t preInputH = static_cast<uint32_t>(state.inputSpan.height);
    const bool preEarlyResize = metalCanEarlyResize(
        renderParams, preInputW, preInputH, state.targetWidth, state.targetHeight);
    const uint32_t preWorkW = preEarlyResize ? state.targetWidth : preInputW;
    const uint32_t preWorkH = preEarlyResize ? state.targetHeight : preInputH;
    uint32_t preGeomW = preWorkW;
    uint32_t preGeomH = preWorkH;
    if (renderParams.applyGeometryOnGpu && renderParams.geometry.active()) {
        const MetalGeomCanvas preMc = buildMetalGeomCanvas(preWorkW, preWorkH, renderParams.geometry);
        preGeomW = preMc.outWidth;
        preGeomH = preMc.outHeight;
    }
    const GpuStageSet iosStages = photoGpuStages(renderParams, preGeomW != state.targetWidth || preGeomH != state.targetHeight);
    const GpuPlanSize iosPlanSize{
        preInputW, preInputH, preWorkW, preWorkH, preGeomW, preGeomH, state.targetWidth, state.targetHeight,
        static_cast<uint32_t>(renderParams.atmosphereSourceWidth > 0 ? renderParams.atmosphereSourceWidth : 0),
        static_cast<uint32_t>(renderParams.atmosphereSourceHeight > 0 ? renderParams.atmosphereSourceHeight : 0),
        countSavedWeightLayersV5(renderParams.processingVersion, renderParams.localMasks, renderParams.displayInput),
        usesBasicV5Controls(renderParams.processingVersion) &&
            (state.targetWidth < preGeomW || state.targetHeight < preGeomH ||
             state.targetWidth < preInputW || state.targetHeight < preInputH)
    };
    const GpuExecutionPlan iosPlan = planGpuExecution(iosStages, iosPlanSize, state.iosBudget);
    state.localReport.planned = true;
    state.localReport.plannedTier = iosPlan.tier;
    state.localReport.retries = 0;
    state.localReport.workWidth = iosPlan.workWidth;
    state.localReport.workHeight = iosPlan.workHeight;
    state.localReport.plannedPeakBytes = iosPlan.plannedPeakBytes;
    state.localReport.budgetBytes = state.iosBudget.residentBudgetBytes;
    if (state.iosBudget.residentBudgetBytes == 0u || state.iosBudget.bandBudgetBytes == 0u ||
        iosPlan.tier == GpuExecutionTier::Unsupported) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Image exceeds iOS Metal memory budget");
    }
#else
    state.budget = metalBandBudget(context.device);
    state.smallBufferBudget = state.budget;
#endif
    if (state.useDcp) {
        if (!getCachedDcp(context, renderParams.dcp, state.cachedDcp)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to upload DCP look buffers to Metal");
        }
        state.invalid = state.session
            ? acquireMetalBuffer(context.device, state.session->dcpInvalidBuf, sizeof(uint32_t), state.smallBufferBudget)
            : makeBuffer(context.device, sizeof(uint32_t));
        if (!state.invalid) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to allocate Metal DCP validation buffer");
        }
        *static_cast<uint32_t*>(state.invalid.contents) = 0;
    }
    if (state.useLUT && !getCachedLUT(context, renderParams.lut, &state.cachedLUT)) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to upload 3D LUT texture to Metal");
    }
    return true;
}

bool setupColorMatricesAndBasicField(PhotoRenderState& state) {
    const RenderParams& renderParams = state.renderParams;
    MetalContext& context = *state.context;
    try {
        if (renderParams.hasCustomToSrgb) {
            state.toSRGB = renderParams.customToSrgb;
        } else if (state.inputSpace == ColorSpace::sRGB) {
            state.toSRGB = ColorConverter::Matrix3x3{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
        } else {
            state.toSRGB = ColorConverter::getConversionMatrix(state.inputSpace, ColorSpace::sRGB);
        }
        if (state.useLUT && renderParams.lut->inputTransfer() == LUTTransfer::SRGB) {
            state.toFGamut = ColorConverter::Matrix3x3{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        } else {
            state.toFGamut = photoLUTInputMatrix(state.useLUT ? renderParams.lut->inputTransfer() : LUTTransfer::FLog2);
        }
    } catch (const std::exception& error) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            error.what());
    }

    if (renderParamsNeedBasicToneField(renderParams)) {
        if (!renderParams.computeBasicToneFieldOnGpu && renderParams.basicToneField && !renderParams.basicToneField->empty()) {
            const size_t fieldCount = renderParams.basicToneField->slope.size();
            const size_t fieldBytes = fieldCount * 2 * sizeof(float);
            if (state.session && state.session->basicFieldBuf != nil &&
                state.session->basicFieldBuf.length >= fieldBytes &&
                state.session->basicFieldOwner.lock() == renderParams.basicToneField) {
                state.basicFieldBuffer = state.session->basicFieldBuf;
            } else {
                state.basicFieldBuffer = state.session
                    ? acquireMetalBuffer(context.device, state.session->basicFieldBuf, fieldBytes, state.smallBufferBudget)
                    : makeBuffer(context.device, fieldBytes);
                if (!state.basicFieldBuffer) {
                    return state.failWith(GpuFailureKind::ProcessingError,
                        GpuBackendFault::DeviceError,
                        "Failed to allocate Metal BasicToneV3 field buffer");
                }
                auto* dstField = static_cast<float*>(state.basicFieldBuffer.contents);
                for (size_t i = 0; i < fieldCount; ++i) {
                    dstField[i * 2] = renderParams.basicToneField->slope[i];
                    dstField[i * 2 + 1] = renderParams.basicToneField->intercept[i];
                }
                if (state.session) state.session->basicFieldOwner = renderParams.basicToneField;
            }
        } else {
            state.buildBasicFieldOnGpu = true;
            const int diagW = renderParams.atmosphereSourceWidth > 0
                ? renderParams.atmosphereSourceWidth : state.inputSpan.width;
            const int diagH = renderParams.atmosphereSourceHeight > 0
                ? renderParams.atmosphereSourceHeight : state.inputSpan.height;
            const double scale = std::min(1.0, 768.0 / std::max(1, std::max(diagW, diagH)));
            state.gpuBasicFieldW = static_cast<uint32_t>(
                std::max(1, std::min(state.inputSpan.width, static_cast<int>(std::lround(diagW * scale)))));
            state.gpuBasicFieldH = static_cast<uint32_t>(
                std::max(1, std::min(state.inputSpan.height, static_cast<int>(std::lround(diagH * scale)))));
        }
    } else {
        state.basicFieldBuffer = state.session
            ? acquireMetalBuffer(context.device, state.session->basicFieldBuf, 2 * sizeof(float), state.smallBufferBudget)
            : makeBuffer(context.device, 2 * sizeof(float));
        if (!state.basicFieldBuffer) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to allocate Metal BasicToneV3 dummy field buffer");
        }
        if (state.session) state.session->basicFieldOwner.reset();
        std::memset(state.basicFieldBuffer.contents, 0, 2 * sizeof(float));
    }

    state.resolvedBasicQuantiles = resolveGpuBasicToneGuideQuantilesForParams(
        renderParams, state.inputSpan, state.toSRGB, state.sourceRevision,
        state.session ? &state.session->basicQuantilesKey : nullptr,
        state.session ? &state.session->basicQuantiles : nullptr);
    static_assert(sizeof(ColorScienceGpuParams) <= 4096,
                  "ColorScienceGpuParams must fit in Metal setBytes limit");
    state.csValues = colorScienceGpuParameters(renderParams);
    return true;
}

MetalContext& metalContext() {
    static auto* const contextPtr = new MetalContext();
    MetalContext& context = *contextPtr;
    static std::once_flag once;
    std::call_once(once, [&] {
        @autoreleasepool {
            context.device = MTLCreateSystemDefaultDevice();
            if (!context.device) return;
            context.queue = [context.device newCommandQueue];
            if (!context.queue) return;
            NSString* source = [NSString stringWithUTF8String:kShaderSource.c_str()];
            NSError* error = nil;
            MTLCompileOptions* coreOptions = createSafeMetalCompileOptions(true);
            auto coreLoaded = loadMetalLibraryForName(context.device, "photo_core", source, coreOptions, &error);
            if (!coreLoaded.library) {
                NSLog(@"RawLab core Metal compilation failed: %@", error);
                return;
            }
            context.resizePipeline = makeMetalComputePipeline(context.device, coreLoaded, @"resizeBilinear");
            context.matrixExposurePipeline = makeMetalComputePipeline(context.device, coreLoaded, @"matrixExposure");
            context.baseLutPipeline = makeMetalComputePipeline(context.device, coreLoaded, @"baseAndLUT");
            context.convertDisplayTargetPipeline = makeMetalComputePipeline(context.device, coreLoaded, @"convertDisplaySrgbToTargetKernel");
            context.tonePipeline = makeMetalComputePipeline(context.device, coreLoaded, @"toneAdjustments");
            context.noisePipeline = makeMetalComputePipeline(context.device, coreLoaded, @"noiseReduction");
            context.sharpenPipeline = makeMetalComputePipeline(context.device, coreLoaded, @"sharpen");
            context.basicFieldGuidePipeline = makeMetalComputePipeline(context.device, coreLoaded, @"basicFieldGuide");
            context.boxMean2HPipeline = makeMetalComputePipeline(context.device, coreLoaded, @"boxMean2H");
            context.boxMean2VToSlopeInterceptPipeline = makeMetalComputePipeline(context.device, coreLoaded, @"boxMean2VToSlopeIntercept");
            context.boxMean2VOutPipeline = makeMetalComputePipeline(context.device, coreLoaded, @"boxMean2VOut");
            context.basicFieldDeriveExposurePipeline = makeMetalComputePipeline(context.device, coreLoaded, @"basicFieldDeriveExposure");
            context.geometryTransformPipeline = makeMetalComputePipeline(context.device, coreLoaded, @"geometryTransform");
            context.outputSharpen3x3Pipeline = makeMetalComputePipeline(context.device, coreLoaded, @"outputSharpen3x3");
            context.quantizeTpdfUint8Pipeline = makeMetalComputePipeline(context.device, coreLoaded, @"quantizeTpdfUint8");
            context.quantizeTpdfTexturePipeline = makeMetalComputePipeline(context.device, coreLoaded, @"quantizeTpdfTexture");
            commitMetalBinaryArchive(coreLoaded);
            context.ready = context.resizePipeline && context.matrixExposurePipeline &&
                context.baseLutPipeline && context.convertDisplayTargetPipeline && context.tonePipeline && context.noisePipeline &&
                context.sharpenPipeline &&
                context.geometryTransformPipeline && context.outputSharpen3x3Pipeline &&
                context.quantizeTpdfUint8Pipeline && context.quantizeTpdfTexturePipeline &&
                context.basicFieldGuidePipeline && context.boxMean2HPipeline &&
                context.boxMean2VToSlopeInterceptPipeline && context.boxMean2VOutPipeline &&
                context.basicFieldDeriveExposurePipeline;
            context.usedPrecompiledLibrary = coreLoaded.usedPrecompiled;
            context.loadedLibraries.fetch_or(kMetalLibCore, std::memory_order_release);
        }
    });
    return context;
}

bool ensureMetalSpatialPipelines(MetalContext& context) {
    if (!context.device || !context.ready) return false;
    std::call_once(context.spatialOnce, [&] {
        @autoreleasepool {
            NSString* spatialSource = [NSString stringWithUTF8String:kSpatialShaderSource.c_str()];
            MTLCompileOptions* spatialOptions = createSafeMetalCompileOptions(true);
            NSError* spatialError = nil;
            auto spatialLoaded = loadMetalLibraryForName(
                context.device, "photo_spatial", spatialSource, spatialOptions, &spatialError);
            if (spatialLoaded.library) {
                context.defringePipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spatialDefringe");
                context.dehazePipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spatialDehaze");
                context.clarityPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spatialClarity");
                context.textureBlurHPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spatialTextureBlurH");
                context.textureApplyVPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spatialTextureApplyV");
                context.textureV5ApplyPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spatialTextureV5Apply");
                context.sharpenPrepHPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spatialSharpenPrepH");
                context.sharpenPrepVPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spatialSharpenPrepV");
                context.sharpenMaskHPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spatialSharpenMaskH");
                context.sharpenApplyPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spatialSharpenApply");
                context.atmoAnalysisImagePipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoAnalysisImage");
                context.atmoMinHPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoMinH");
                context.atmoMinVPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoMinV");
                context.atmoDarkHistogramPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoDarkHistogram");
                context.atmoFindAirlightThresholdPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoFindAirlightThreshold");
                context.atmoSumAirlightPartialsPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoSumAirlightPartials");
                context.atmoFinalizeAirlightPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoFinalizeAirlight");
                context.atmoDehazeNormDarkPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoDehazeNormDark");
                context.atmoDehazeTransmissionPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoDehazeTransmission");
                context.atmoBoxMean4HPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean4H");
                context.atmoBoxMean4VCoeffPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean4VCoeff");
                context.atmoBoxMean4HVecPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean4HVec");
                context.atmoBoxMean4VPackDehazePipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean4VPackDehaze");
                context.atmoBoxMean1HPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean1H");
                context.atmoBoxMean1VPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean1V");
                context.atmoSelfGuidedCoeffPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoSelfGuidedCoeff");
                context.atmoSelfGuidedVCoeffPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoSelfGuidedVCoeff");
                context.atmoPackClarityFieldPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoPackClarityField");
                context.atmoTexV5DownsamplePipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoTexV5Downsample");
                context.atmoTexV5BoxHPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoTexV5BoxH");
                context.atmoTexV5VarPrepVPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoTexV5VarPrepV");
                context.atmoTexV5FinalHPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoTexV5FinalH");
                context.atmoTexV5FinalVPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"atmoTexV5FinalV");
                context.chromaRgbToLabPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaRgbToLab");
                context.chromaLabToRgbPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaLabToRgb");
                context.chromaEstimatePatchPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaEstimatePatch");
                context.chromaBuildProfilePipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaBuildProfile");
                context.chromaExtractAndBlurGuideHPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaExtractAndBlurGuideH");
                context.chromaBlurGuideHPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaBlurGuideH");
                context.chromaBlurGuideVPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaBlurGuideV");
                context.chromaGuideProductsPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGuideProducts");
                context.chromaGuideMeanRowsPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGuideMeanRows");
                context.chromaGuideMeanColsPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGuideMeanCols");
                context.chromaGuideCoefficientsPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGuideCoefficients");
                context.chromaGuideReconstructDeltaPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGuideReconstructDelta");
                context.chromaGaussBlur2HPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGaussBlur2H");
                context.chromaGaussBlur2VSubPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGaussBlur2VSub");
                context.chromaHighPassPowerAndSmoothLHPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaHighPassPowerAndSmoothLH");
                context.chromaApplyFineUpdatePipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaApplyFineUpdate");
                context.chromaCoarseDownsampleAreaPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaCoarseDownsampleArea");
                context.chromaCoarseUpsampleAddPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaCoarseUpsampleAdd");
                context.chromaCoarseFinalizePipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"chromaCoarseFinalize");
                context.spotHealCopyPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spotHealCopy");
                context.spotHealApplyPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"spotHealApply");
                context.localMasksExecutePipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"localMasksExecute");
                context.localMasksSampleAnchorsPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"localMasksSampleAnchors");
                context.localMasksBuildBrushPrefixPipeline = makeMetalComputePipeline(context.device, spatialLoaded, @"localMasksBuildBrushPrefix");
                commitMetalBinaryArchive(spatialLoaded);
                const bool ok = context.defringePipeline && context.dehazePipeline &&
                    context.clarityPipeline && context.textureBlurHPipeline &&
                    context.textureApplyVPipeline && context.textureV5ApplyPipeline &&
                    context.atmoTexV5DownsamplePipeline && context.atmoTexV5BoxHPipeline &&
                    context.atmoTexV5VarPrepVPipeline && context.atmoTexV5FinalHPipeline &&
                    context.atmoTexV5FinalVPipeline && context.sharpenPrepHPipeline &&
                    context.sharpenPrepVPipeline && context.sharpenMaskHPipeline &&
                    context.sharpenApplyPipeline &&
                    context.spotHealCopyPipeline && context.spotHealApplyPipeline;
                context.spatialReady.store(ok, std::memory_order_release);
                if (ok) context.loadedLibraries.fetch_or(kMetalLibSpatial, std::memory_order_release);
            } else {
                NSLog(@"RawLab spatial Metal compilation failed: %@", spatialError);
            }
            context.spatialAttempted.store(true, std::memory_order_release);
        }
    });
    return context.spatialReady.load(std::memory_order_acquire);
}

bool ensureMetalEffectsPipeline(MetalContext& context) {
    if (!context.device || !context.ready) return false;
    std::call_once(context.effectsOnce, [&] {
        @autoreleasepool {
            MTLCompileOptions* options = createSafeMetalCompileOptions(true);
            const std::string effectsStdSource = metalEffectsCombinedShaderSource();
            NSString* effectsSource = [NSString stringWithUTF8String:effectsStdSource.c_str()];
            NSError* error = nil;
            auto effectsLoaded = loadMetalLibraryForName(context.device, "photo_effects", effectsSource, options, &error);
            if (effectsLoaded.library) {
                context.effectsPipeline = makeMetalComputePipeline(context.device, effectsLoaded, @"photoEffects");
                commitMetalBinaryArchive(effectsLoaded);
                if (context.effectsPipeline) {
                    context.loadedLibraries.fetch_or(kMetalLibEffects, std::memory_order_release);
                }
            } else {
                NSLog(@"RawLab effects Metal compilation failed: %@", error);
            }
            context.effectsAttempted.store(true, std::memory_order_release);
        }
    });
    return context.effectsPipeline != nil;
}

bool ensureMetalDcpPipeline(MetalContext& context) {
    if (!context.device || !context.ready) return false;
    std::call_once(context.dcpOnce, [&] {
        @autoreleasepool {
            MTLCompileOptions* options = createSafeMetalCompileOptions(true);
            NSString* source = [NSString stringWithUTF8String:kShaderSource.c_str()];
            NSString* dcpSource = [source stringByAppendingString:[NSString stringWithUTF8String:metalDcpShaderSource().c_str()]];
            NSError* error = nil;
            auto dcpLoaded = loadMetalLibraryForName(context.device, "photo_dcp", dcpSource, options, &error);
            if (dcpLoaded.library) {
                context.baseDcpPipeline = makeMetalComputePipeline(context.device, dcpLoaded, @"baseAndDcp");
                commitMetalBinaryArchive(dcpLoaded);
                if (context.baseDcpPipeline) {
                    context.loadedLibraries.fetch_or(kMetalLibDcp, std::memory_order_release);
                }
            } else {
                NSLog(@"RawLab DCP Metal compilation failed: %@", error);
            }
            context.dcpAttempted.store(true, std::memory_order_release);
        }
    });
    return context.baseDcpPipeline != nil;
}

bool ensureMetalFilmOpticsPipelines(MetalContext& context) {
    if (!context.device || !context.ready) return false;
    std::call_once(context.filmOpticsOnce, [&] {
        @autoreleasepool {
            MTLCompileOptions* foOptions = createSafeMetalCompileOptions(true);
            const std::string foStdSource = std::string(kMetalFilmOpticsKernelSource) +
                kFilmOpticsSharedShaderBody + kMetalFilmOpticsKernelsTail;
            NSString* foSource = [NSString stringWithUTF8String:foStdSource.c_str()];
            NSError* error = nil;
            auto foLoaded = loadMetalLibraryForName(context.device, "photo_film_optics", foSource, foOptions, &error);
            if (foLoaded.library) {
                context.filmOpticsDownsamplePipeline = makeMetalComputePipeline(context.device, foLoaded, @"filmOpticsDownsample");
                context.filmOpticsBlurHPipeline = makeMetalComputePipeline(context.device, foLoaded, @"filmOpticsBlurH");
                context.filmOpticsBlurVPipeline = makeMetalComputePipeline(context.device, foLoaded, @"filmOpticsBlurV");
                context.filmOpticsCompositePipeline = makeMetalComputePipeline(context.device, foLoaded, @"filmOpticsComposite");
                commitMetalBinaryArchive(foLoaded);
                context.filmOpticsDummyBuffer = [context.device newBufferWithLength:sizeof(float) * 4u
                                                                           options:MTLResourceStorageModeShared];
                const bool ok = context.filmOpticsDownsamplePipeline && context.filmOpticsBlurHPipeline &&
                    context.filmOpticsBlurVPipeline && context.filmOpticsCompositePipeline &&
                    context.filmOpticsDummyBuffer;
                context.filmOpticsReady.store(ok, std::memory_order_release);
                if (ok) {
                    context.loadedLibraries.fetch_or(kMetalLibFilmOptics, std::memory_order_release);
                }
            } else {
                NSLog(@"RawLab film optics Metal compilation failed: %@", error);
            }
            context.filmOpticsAttempted.store(true, std::memory_order_release);
        }
    });
    return context.filmOpticsReady.load(std::memory_order_acquire);
}

bool checkedCount(uint32_t width, uint32_t height, size_t* count) {
    if (!count || width == 0 || height == 0) return false;
    const uint64_t value = static_cast<uint64_t>(width) * height;
    if (value > std::numeric_limits<size_t>::max() || value > UINT32_MAX) return false;
    *count = static_cast<size_t>(value);
    return true;
}

#if TARGET_OS_IPHONE
GpuMemoryBudget currentIosMetalMemoryBudget(id<MTLDevice> device) {
    IosMetalMemoryInput input;
    input.procAvailableBytes = iosProcessAvailableMemoryBytes();
    input.physicalMemoryBytes = static_cast<uint64_t>(NSProcessInfo.processInfo.physicalMemory);
    input.isSimulator = (TARGET_OS_SIMULATOR != 0);
    if (device && [device respondsToSelector:@selector(recommendedMaxWorkingSetSize)]) {
        input.recommendedMaxWorkingSetBytes = static_cast<uint64_t>(device.recommendedMaxWorkingSetSize);
    }
    input.maxBufferLength = device ? static_cast<uint64_t>(device.maxBufferLength) : 0u;
    input.simulatedVramBytes = simulatedVramBytes();
    input.defaultBandBytes = 16u * 1024u * 1024u;
    return iosMetalMemoryBudget(input);
}
#else
size_t metalBandBudget(id<MTLDevice> device) {
    const size_t maxLen = static_cast<size_t>(device.maxBufferLength);
    size_t target = 1024u * 1024u * 1024u;
    constexpr uint64_t kRecDivisor = 12u;
    const uint64_t rec = capVramBytes(
        static_cast<uint64_t>(device.recommendedMaxWorkingSetSize), simulatedVramBytes());
    if (rec > 0) {
        const size_t recShare = static_cast<size_t>(std::min<uint64_t>(rec / kRecDivisor, target));
        target = std::max<size_t>(16u * 1024u * 1024u, recShare);
    }
    return std::min<size_t>(target, maxLen);
}
#endif

MetalGeomCanvas buildMetalGeomCanvas(uint32_t srcW, uint32_t srcH, const GeometryOptions& opt) noexcept {
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    const int rotW = (opt.quarter_turns % 2) ? static_cast<int>(srcH) : static_cast<int>(srcW);
    const int rotH = (opt.quarter_turns % 2) ? static_cast<int>(srcW) : static_cast<int>(srcH);
    const double cosine = std::cos(static_cast<double>(opt.straighten_degrees) * kRad);
    const double sine = std::sin(static_cast<double>(opt.straighten_degrees) * kRad);
    const double absSin = std::abs(sine);
    const double perspScale = 1.0 / (1.0 + 0.25 * std::abs(opt.perspective_horizontal) +
        0.25 * std::abs(opt.perspective_vertical));
    const double w = std::max(1, static_cast<int>(std::floor(rotW * perspScale)));
    const double h = std::max(1, static_cast<int>(std::floor(rotH * perspScale)));
    const double scale = std::min(w / (w * cosine + h * absSin), h / (w * absSin + h * cosine));
    const int cw = std::max(1, static_cast<int>(std::floor(w * scale)));
    const int ch = std::max(1, static_cast<int>(std::floor(h * scale)));
    const int left = static_cast<int>(std::floor(static_cast<double>(opt.crop_x) * cw));
    const int top = static_cast<int>(std::floor(static_cast<double>(opt.crop_y) * ch));
    const int right = std::min(cw, std::max(left + 1,
        static_cast<int>(std::ceil(std::min(1.0, static_cast<double>(opt.crop_x) + opt.crop_width) * cw))));
    const int bottom = std::min(ch, std::max(top + 1,
        static_cast<int>(std::ceil(std::min(1.0, static_cast<double>(opt.crop_y) + opt.crop_height) * ch))));

    MetalGeomCanvas res;
    res.outWidth = static_cast<uint32_t>(right - left);
    res.outHeight = static_cast<uint32_t>(bottom - top);
    res.params.srcWidth = srcW;
    res.params.srcHeight = srcH;
    res.params.outWidth = res.outWidth;
    res.params.outHeight = res.outHeight;
    res.params.canvasLeft = left;
    res.params.canvasTop = top;
    res.params.canvasWidth = cw;
    res.params.canvasHeight = ch;
    res.params.rotatedWidth = rotW;
    res.params.rotatedHeight = rotH;
    res.params.quarterTurns = static_cast<uint32_t>(opt.quarter_turns);
    res.params.flipH = opt.flip_horizontal ? 1u : 0u;
    res.params.flipV = opt.flip_vertical ? 1u : 0u;
    res.params.linearExact = (opt.straighten_degrees == 0.0f &&
        opt.perspective_horizontal == 0.0f && opt.perspective_vertical == 0.0f) ? 1u : 0u;
    res.params.cosHi = static_cast<float>(cosine);
    res.params.cosLo = static_cast<float>(cosine - static_cast<double>(res.params.cosHi));
    res.params.sinHi = static_cast<float>(sine);
    res.params.sinLo = static_cast<float>(sine - static_cast<double>(res.params.sinHi));
    res.params.perspH = opt.perspective_horizontal;
    res.params.perspV = opt.perspective_vertical;
    return res;
}

PhotoParams makeParams(
    uint32_t srcWidth, uint32_t srcHeight, uint32_t dstWidth, uint32_t dstHeight,
    ColorConverter::Matrix3x3 matrix, ColorConverter::Matrix3x3 lutMatrix,
    const RenderParams& renderParams, const CachedLUT* cachedLUT, float lutStrength,
    bool includeOptionalCurves, const BasicToneGuideQuantiles* basicQuantiles
) {
    PhotoParams params{};
    params.srcWidth = srcWidth;
    params.srcHeight = srcHeight;
    params.dstWidth = dstWidth;
    params.dstHeight = dstHeight;
    params.srcRows = srcHeight;
    params.dstRows = dstHeight;
    params.lutSize = cachedLUT ? static_cast<uint32_t>(cachedLUT->size) : 0;
    params.useLut = cachedLUT ? 1u : 0u;
    params.toneEnabled = renderParams.needsToneAdjustments();
    size_t matrixOffset = 0;
    for (const auto& row : matrix) {
        for (float value : row) params.matrix[matrixOffset++] = value;
    }
    matrixOffset = 0;
    for (const auto& row : lutMatrix) {
        for (float value : row) params.lutMatrix[matrixOffset++] = value;
    }
    params.exposureScale = std::exp2(renderParams.exposureEV) * renderParams.brightness;
    params.wbR = renderParams.relativeWB.r;
    params.wbG = renderParams.relativeWB.g;
    params.wbB = renderParams.relativeWB.b;
    params.displayV5ExpActive = renderParams.displayV5ExpWb.active ? 1u : 0u;
    std::memcpy(params.displayV5Mat, renderParams.displayV5ExpWb.proPhotoMatrix.data(), sizeof(params.displayV5Mat));
    params.lutStrength = lutStrength;
    params.contrast = renderParams.contrast;
    params.saturation = renderParams.saturation;
    params.highlights = renderParams.highlights;
    params.shadows = renderParams.shadows;
    params.toneCurve = renderParams.toneCurve;
    populatePhotoCurvesAndGrading(params, renderParams, includeOptionalCurves);
    if (includeOptionalCurves) {
        populatePhotoBasicToneField(params, srcWidth, srcHeight, renderParams, basicQuantiles);
    }
    params.displayInput = renderParams.displayInput ? 1u : 0u;
    params.sceneGamutCompress = usesSceneGamutCompression(renderParams.processingVersion) ? 1u : 0u;
    params.targetGamut = static_cast<uint32_t>(targetGamutFromExportColorSpace(renderParams.exportColorSpace));
    params.convertSrgbDisplayToTarget = 0u;
    const bool isBasicV5 = usesBasicV5Controls(renderParams.processingVersion);
    const auto cv5 = isBasicV5
        ? basicContrastV5Params(std::clamp(renderParams.contrast, 0.0f, 2.0f) - 1.0f)
        : BasicContrastV5Params{};
    params.basicV5 = isBasicV5 ? 1u : 0u;
    params.contrastV5Exponent = cv5.exponent;
    params.contrastV5PivotScale = cv5.pivotScale;
    const auto vv5 = isBasicV5 ? basicVibranceV5Params(renderParams.toneControls.vibrance) : BasicVibranceV5Params{};
    std::memcpy(params.vibranceV5A, vv5.coeffA, sizeof(params.vibranceV5A));
    std::memcpy(params.vibranceV5B, vv5.coeffB, sizeof(params.vibranceV5B));
    float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    fillRoiNormalizedRect(renderParams.roiMap, roiRect);
    params.roiOffsetX = roiRect[0];
    params.roiOffsetY = roiRect[1];
    params.roiScaleX = roiRect[2];
    params.roiScaleY = roiRect[3];
    params.noiseReduction = renderParams.noiseReduction;
    params.sharpening = renderParams.sharpening;
    if (cachedLUT) {
        params.inputIsSRGB = cachedLUT->owner->inputTransfer() == LUTTransfer::SRGB;
        params.inputIsFLog = cachedLUT->owner->inputTransfer() == LUTTransfer::FLog;
        params.outputIsLog = cachedLUT->owner->outputTransfer() != LUTTransfer::Display;
        params.outputIsFLog = cachedLUT->owner->outputTransfer() == LUTTransfer::FLog;
        params.domainMin[0] = cachedLUT->domainMin.r;
        params.domainMin[1] = cachedLUT->domainMin.g;
        params.domainMin[2] = cachedLUT->domainMin.b;
        params.domainMax[0] = cachedLUT->domainMax.r;
        params.domainMax[1] = cachedLUT->domainMax.g;
        params.domainMax[2] = cachedLUT->domainMax.b;
    }
    return params;
}

}

#endif
