#include "backends/gpu/gles/gles_photo_internal.h"

namespace sony2fuji {
namespace {

using namespace gles_photo_detail;

bool validateRenderInputs(const GpuSourceSpan& input, const RenderParams& params,
                          uint32_t width, uint32_t height, bool analogActive,
                          bool useDcp, bool useLut, GpuRenderOutcome& outcome) {
    const bool suppressBaseLook = params.analog.filmEnabled;
    if (!suppressBaseLook && params.lut && params.lut->requiresCPU()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, "LUT requires CPU evaluation"};
        return false;
    }
    if (useDcp && useLut) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Cannot combine DCP look and 3D LUT in GLES pass"};
        return false;
    }
    if (!input.pixels || input.width <= 0 || input.height <= 0 || width == 0 || height == 0 ||
        width > INT32_MAX || height > INT32_MAX || uint64_t(width) * height > INT32_MAX ||
        input.pixelCount != size_t(input.width) * input.height ||
        !params.validForGpu()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Image dimensions or parameters exceed OpenGL ES limits"};
        return false;
    }
    if (analogActive && !analogSupportsGlesGpu()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "RawLab Analog OpenGL ES 3.1 backend is unavailable"};
        return false;
    }
    return true;
}

bool validateSurfaceDescriptor(const GlesPhotoContext& context, const RenderParams& params,
                               uint32_t width, uint32_t height, GpuRenderOutcome& outcome) {
    if (!params.gpuSurface) return true;
#if defined(__ANDROID__)
    const auto* gs = params.gpuSurface;
    if (gs->kind != GpuSurfaceKind::AndroidHardwareBuffer || !gs->nativeHandle ||
        gs->width != width || gs->height != height || gs->pixelFormat != 1u) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Target GPU surface descriptor is unsupported by GLES"};
        return false;
    }
    if (!context.hwExt.supported) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "GLES AHardwareBuffer EGLImage extensions unavailable"};
        return false;
    }
#elif defined(__linux__) && !defined(SONY2FUJI_FAKE_EGL_GLES)
    const auto* gs = params.gpuSurface;
    const bool exportMode = (gs->flags & kLinuxDmabufFlagExport) != 0u;
    if (gs->kind == GpuSurfaceKind::LinuxDmabuf && exportMode && gs->nativeHandle != nullptr) {
        *static_cast<LinuxDmabufExportSlot*>(gs->nativeHandle) = LinuxDmabufExportSlot{};
    }
    const bool validFmt = (gs->pixelFormat == 1u || gs->pixelFormat == 3u);
    const bool validFlags = (gs->flags & ~(kLinuxDmabufFlagModifier | kLinuxDmabufFlagExport)) == 0u &&
                            (gs->flags & (kLinuxDmabufFlagModifier | kLinuxDmabufFlagExport)) !=
                                (kLinuxDmabufFlagModifier | kLinuxDmabufFlagExport);
    if (gs->kind != GpuSurfaceKind::LinuxDmabuf || !gs->nativeHandle ||
        gs->width != width || gs->height != height || !validFmt || !validFlags) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Target GPU surface descriptor is unsupported by Linux GLES"};
        return false;
    }
    if (exportMode) {
        if (!context.hwExt.hasDmaBufExport) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "EGL_MESA_image_dma_buf_export unavailable"};
            return false;
        }
    } else {
        if (!context.hwExt.hasDmaBufImport) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "EGL_EXT_image_dma_buf_import unavailable"};
            return false;
        }
        const int32_t fd = *static_cast<const int32_t*>(gs->nativeHandle);
        if (!validateLinuxDmabufImportFd(fd, width, height, gs->strideBytes, gs->resourceOffset,
                                         context.hwExt.isSoftwareRenderer)) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Invalid Linux DMA-BUF surface fd, backing size, stride, or offset"};
            return false;
        }
        if ((gs->flags & kLinuxDmabufFlagModifier) != 0u && !context.hwExt.hasDmaBufImportModifiers) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "EGL_EXT_image_dma_buf_import_modifiers unavailable"};
            return false;
        }
    }
#else
    (void)context;
    (void)width;
    (void)height;
    outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
        "GLES surface output is unsupported on this platform"};
    return false;
#endif
#if defined(SONY2FUJI_GLES_HAS_SURFACE)
    if (context.tex2DLimit <= 0 || static_cast<GLint>(width) > context.tex2DLimit ||
        static_cast<GLint>(height) > context.tex2DLimit) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "GPU surface dimensions exceed GLES max texture size"};
        return false;
    }
    return true;
#endif
}

GpuExecutionPlan planGlesStagesForTarget(
    GpuStageSet stages,
    const GpuPlanSize& planSize,
    const GpuMemoryBudget& glesBudget,
    bool canBandSurface
) noexcept {
    GpuExecutionPlan plan = planGpuExecution(stages, planSize, glesBudget);
#if defined(__linux__) && !defined(__ANDROID__)
    if (plan.tier == GpuExecutionTier::Unsupported && canBandSurface) {
        GpuStageSet bandedStages = stages;
        bandedStages.bits &= ~(uint64_t(1) << static_cast<unsigned>(GpuStage::SurfaceOutput));
        bandedStages.add(GpuStage::DirectUint8Output);
        GpuExecutionPlan fb = planGpuExecution(bandedStages, planSize, glesBudget, GpuExecutionTier::Banded);
        const uint64_t outBytes = static_cast<uint64_t>(planSize.outputWidth) *
            static_cast<uint64_t>(planSize.outputHeight) * (sizeof(RGB) * 2u + sizeof(uint32_t) * 3u);
        if (fb.tier == GpuExecutionTier::Banded &&
            fb.bandedDeviceBytes + outBytes <= glesBudget.residentBudgetBytes) {
            fb.plannedPeakBytes += outBytes;
            return fb;
        }
    }
#else
    (void)canBandSurface;
#endif
    return plan;
}

bool planGlesExecution(GlesPhotoContext& context, PhotoRenderSetup& setup,
                       GpuExecutionReport& lastReport, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    const GpuMemoryBudget glesBudget = resolveAndroidGlesMemoryBudget(context.blockLimit, kPhotoTileBytes);
    const bool hasMobileBudget = isMobileBudgetSource(glesBudget.source);
    const size_t maxResBytes = static_cast<size_t>(
        std::min<uint64_t>(glesBudget.legacyResidentBufferBytes, context.blockLimit));
    const size_t bandLimitBytes = static_cast<size_t>(
        std::min<uint64_t>(glesBudget.bandBudgetBytes, context.blockLimit));
    const size_t maxBufBytes = static_cast<size_t>(
        std::min<uint64_t>(glesBudget.maxBufferBytes, context.blockLimit));
    context.activeResidentLimit = maxResBytes;
    context.activeBandLimit = bandLimitBytes > 0u ? bandLimitBytes : std::min(kPhotoTileBytes, context.blockLimit);
    context.activeMaxBufferLimit = maxBufBytes > 0u ? maxBufBytes : context.blockLimit;

    if (setup.analogActive) {
        constexpr uint64_t kAnalogGlesMaxRgbBytes = 192ull * 1024ull * 1024ull;
        const uint64_t analogBudget = hasMobileBudget
            ? std::min<uint64_t>(kAnalogGlesMaxRgbBytes, glesBudget.residentBudgetBytes / 3u)
            : kAnalogGlesMaxRgbBytes;
        const uint64_t analogBytes = static_cast<uint64_t>(setup.upw) * static_cast<uint64_t>(setup.uph) * sizeof(RGB);
        if ((context.maxTexture2D > 0 && (setup.pw > context.maxTexture2D || setup.ph > context.maxTexture2D)) ||
            analogBytes > analogBudget) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Image exceeds OpenGL ES RawLab Analog texture or memory budget"};
            return false;
        }
    }

    const size_t srcPixels = setup.input.pixelCount;
    const size_t srcBytes = srcPixels * sizeof(RGB);
    const size_t dstPixels = static_cast<size_t>(setup.width) * setup.height;
    const size_t dstBytes = dstPixels * sizeof(RGB);
    uint32_t geomOutW = setup.upw, geomOutH = setup.uph;
    if (setup.doGeom) {
        const auto geomSize = geometryOutputSize(setup.pw, setup.ph, params.geometry);
        if (geomSize.first <= 0 || geomSize.second <= 0) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Invalid geometry output dimensions"};
            return false;
        }
        geomOutW = static_cast<uint32_t>(geomSize.first);
        geomOutH = static_cast<uint32_t>(geomSize.second);
    }
    const size_t geomPixels = static_cast<size_t>(geomOutW) * geomOutH;
    const size_t geomBytes = geomPixels * sizeof(RGB);
    const size_t directBytes = (setup.doDirect || setup.doSurface) ? dstPixels * setup.directChannels : 0u;
    const size_t directWords = (directBytes + 3u) >> 2u;
    const bool surfaceDstFits =
        dstBytes <= maxResBytes && dstPixels <= context.dispatchLimit &&
        directWords * sizeof(uint32_t) <= maxResBytes && directWords <= context.dispatchLimit;

    const uint32_t savedWeightLayers = countSavedWeightLayersV5(params.processingVersion, params.localMasks);
    const size_t savedWeightBytes = savedWeightLayers > 0u
        ? (static_cast<size_t>(savedWeightLayers) * static_cast<size_t>(setup.upw) * setup.uph * sizeof(float)) : 0u;
    bool plannedResidentAllowed = true;
    uint32_t plannedBandRows = 0;
    uint32_t plannedHaloRows = 0;
    if (hasMobileBudget) {
        const bool needsResizeStage = (geomOutW != setup.width || geomOutH != setup.height);
        const GpuStageSet stages = photoGpuStages(params, needsResizeStage);
        const GpuPlanSize planSize{
            setup.upw, setup.uph, setup.upw, setup.uph, geomOutW, geomOutH, setup.width, setup.height,
            static_cast<uint32_t>(params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : 0),
            static_cast<uint32_t>(params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : 0),
            savedWeightLayers,
            usesBasicV5Controls(params.processingVersion) &&
                (setup.width < geomOutW || setup.height < geomOutH || setup.width < setup.upw || setup.height < setup.uph)
        };
        const GpuExecutionPlan glesPlan = planGlesStagesForTarget(
            stages, planSize, glesBudget, setup.doSurface && !setup.doGeom && surfaceDstFits);
        lastReport.planned = true;
        lastReport.plannedTier = glesPlan.tier;
        lastReport.retries = 0;
        lastReport.workWidth = glesPlan.workWidth;
        lastReport.workHeight = glesPlan.workHeight;
        lastReport.plannedPeakBytes = glesPlan.plannedPeakBytes;
        lastReport.budgetBytes = glesBudget.residentBudgetBytes;
        plannedBandRows = glesPlan.bandRows;
        plannedHaloRows = glesPlan.haloRows;
        if (glesPlan.tier == GpuExecutionTier::Unsupported || bandLimitBytes == 0u) {
            if (context.cachedMode != GlesPhotoContext::CacheMode::None) {
                context.releaseSourceCache();
            }
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Image exceeds GLES GPU memory budget"};
            return false;
        }
        plannedResidentAllowed = (glesPlan.tier == GpuExecutionTier::Resident);
    }

    const bool fullResident = plannedResidentAllowed &&
        srcBytes <= maxResBytes && dstBytes <= maxResBytes && savedWeightBytes <= maxResBytes &&
        srcPixels <= context.dispatchLimit && dstPixels <= context.dispatchLimit &&
        (!setup.doGeom || (geomBytes <= maxResBytes && geomPixels <= context.dispatchLimit)) &&
        (!(setup.doDirect || setup.doSurface) ||
         (directWords * sizeof(uint32_t) <= maxResBytes && directWords <= context.dispatchLimit));
    if (!hasMobileBudget) {
        lastReport.planned = true;
        lastReport.plannedTier = fullResident ? GpuExecutionTier::Resident : GpuExecutionTier::Banded;
        lastReport.retries = 0;
        lastReport.workWidth = setup.upw;
        lastReport.workHeight = setup.uph;
        lastReport.plannedPeakBytes = fullResident
            ? static_cast<uint64_t>(srcBytes + dstBytes)
            : static_cast<uint64_t>(context.activeBandLimit);
        lastReport.budgetBytes = static_cast<uint64_t>(maxResBytes);
    }
    if (!fullResident && hasMobileBudget && context.cachedMode != GlesPhotoContext::CacheMode::None) {
        context.releaseSourceCache();
    }
#if defined(__linux__) && !defined(__ANDROID__)
    const bool allowBandedSurface = true;
#else
    const bool allowBandedSurface = !hasMobileBudget;
#endif
    if (setup.doSurface && !(surfaceDstFits && (fullResident || (allowBandedSurface && !setup.doGeom)))) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "GLES GPU surface output exceeds resident SSBO capacity"};
        return false;
    }

    setup.hasMobileBudget = hasMobileBudget;
    setup.maxResBytes = maxResBytes;
    setup.srcBytes = srcBytes;
    setup.dstBytes = dstBytes;
    setup.dstPixels = dstPixels;
    setup.directWords = directWords;
    setup.plannedResidentAllowed = plannedResidentAllowed;
    setup.fullResident = fullResident;
    setup.plannedBandRows = plannedBandRows;
    setup.plannedHaloRows = plannedHaloRows;
    return true;
}

void prepareSourceAndUniforms(GlesPhotoContext& context, PhotoRenderSetup& setup) {
    const auto& params = setup.params;
    const bool cpuFallbackBasicField = !setup.fullResident && !setup.hasPreLook &&
        params.computeBasicToneFieldOnGpu && renderParamsNeedBasicToneField(params);
    if (cpuFallbackBasicField) {
        const RGB expWB(
            params.basicToneGpuUnitWB.r * params.basicToneGpuScalarExposure,
            params.basicToneGpuUnitWB.g * params.basicToneGpuScalarExposure,
            params.basicToneGpuUnitWB.b * params.basicToneGpuScalarExposure);
        const int diagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : setup.pw;
        const int diagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : setup.ph;
        const PreparedCameraCalibration prepCal = prepareCameraCalibration(params.calibration);
        const float varianceEps = basicToneFieldVarianceEps(params.processingVersion);
        const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(params.processingVersion, !params.displayInput);
        setup.fallbackBasicFieldPtr = std::make_shared<BasicToneV3Field>(
            (params.basicToneGpuAfterCalibration && prepCal.active)
                ? buildBasicToneV3Field(setup.input.pixels, setup.pw, setup.ph, setup.toSrgb, expWB,
                    +[](const RGB& linear, const void* ctx) -> RGB {
                        return applyCameraCalibrationPixel(
                            linear, *static_cast<const PreparedCameraCalibration*>(ctx));
                    }, &prepCal, diagW, diagH, varianceEps, unrollLuma)
                : buildBasicToneV3Field(setup.input.pixels, setup.pw, setup.ph, setup.toSrgb, expWB,
                    diagW, diagH, varianceEps, unrollLuma));
        setup.effectiveParams.basicToneField = setup.fallbackBasicFieldPtr;
        if (params.basicToneFieldBuildCounter) ++(*params.basicToneFieldBuildCounter);
    }

    const bool areaFinalShrink = (params.intent != RenderIntent::Preview) &&
        usesBasicV5Controls(params.processingVersion) && (setup.width < setup.upw || setup.height < setup.uph);
    if (setup.fullResident && (setup.nativeFilters || setup.doGeom || setup.doOutSharpen ||
                               setup.doDirect || setup.doSurface || setup.useGpuBasicField || setup.hasPreLook || areaFinalShrink)) {
        if (setup.revision == 0 || context.cachedMode != GlesPhotoContext::CacheMode::RawSource ||
            context.cachedRevision != setup.revision || context.cachedWidth != setup.upw ||
            context.cachedHeight != setup.uph) {
            context.cachedMode = GlesPhotoContext::CacheMode::None;
            context.cachedRevision = 0;
            context.allocate(1, setup.srcBytes);
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(setup.srcBytes), setup.input.pixels);
            checkGL();
            ++context.sourceUploads;
            if (setup.revision != 0) {
                context.cachedMode = GlesPhotoContext::CacheMode::RawSource;
                context.cachedRevision = setup.revision;
                context.cachedWidth = setup.upw;
                context.cachedHeight = setup.uph;
            }
        }
    }

    glUseProgram(context.program);
    context.matrixUniform("toSrgb", setup.toSrgb);
    context.matrixUniform("toFGamut", photoLUTInputMatrix(params.lut ? params.lut->inputTransfer() : LUTTransfer::FLog2));
    glUniform3f(context.uniform("exposureWB"),
        setup.exposure * params.relativeWB.r,
        setup.exposure * params.relativeWB.g,
        setup.exposure * params.relativeWB.b);
    glUniform1f(context.uniform("strength"), params.lutStrength);
    glUniform4f(context.uniform("tone"), std::clamp(params.contrast, 0.f, 2.f), std::clamp(params.saturation, 0.f, 2.f),
        std::clamp(params.highlights, -1.f, 1.f), std::clamp(params.shadows, -1.f, 1.f));
    glUniform1f(context.uniform("curve"), params.toneCurve);

    CurveUbo ubo{};
    const auto custom = toneCurveGpuParameters(params.customCurve);
    ubo.curveCounts[0] = custom.count;
    if (custom.count) {
        std::memcpy(&ubo.curveRanges[0], custom.ranges, sizeof(custom.ranges));
        std::memcpy(&ubo.curveTangents[0], custom.tangents, sizeof(custom.tangents));
    }
    for (size_t ch = 0; ch < 3; ++ch) {
        const auto chParams = toneCurveGpuParameters(params.channelCurves[ch]);
        ubo.curveCounts[ch + 1] = chParams.count;
        if (chParams.count) {
            const size_t base = (ch + 1) * 32;
            std::memcpy(&ubo.curveRanges[base], chParams.ranges, sizeof(chParams.ranges));
            std::memcpy(&ubo.curveTangents[base], chParams.tangents, sizeof(chParams.tangents));
        }
    }
    ubo.curveFlags[0] = params.curveApplyToLuminosity ? 1u : 0u;
    const auto parametric = toneCurveParametricGpuParameters(params.parametricCurve);
    ubo.curveFlags[1] = parametric.active;
    ubo.curveFlags[2] = params.displayInput ? 1u : 0u;
    ubo.curveFlags[3] = (usesSceneGamutCompression(params.processingVersion) ? 1u : 0u) |
                        ((setup.targetGamut & 3u) << 1u);
    std::memcpy(ubo.parametricAmps, parametric.amps, sizeof(parametric.amps));
    std::memcpy(ubo.parametricSplits, parametric.splits, sizeof(parametric.splits));
    glBindBuffer(GL_UNIFORM_BUFFER, context.curveUbo);
    setup.anyCurve = ubo.curveCounts[0] || ubo.curveCounts[1] || ubo.curveCounts[2] || ubo.curveCounts[3];
    glBufferSubData(GL_UNIFORM_BUFFER, 0, setup.anyCurve ? sizeof(CurveUbo) : 64, &ubo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, context.curveUbo);

    setup.csUbo = colorScienceGpuParameters(params);
    glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &setup.csUbo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 2, context.colorScienceUbo);

    glUniform1i(context.uniform("hslActive"), params.hsl.active());
    glUniform3f(context.uniform("toneControls"),
        params.toneControls.blackPoint, params.toneControls.whitePoint, params.toneControls.vibrance);
    fillRoiNormalizedRect(params.roiMap, setup.roiRect);
    const auto grading = colorGradingParameters(params.colorGrading);
    const float coefficients[16] = {
        grading.coefficients[0].r, grading.coefficients[0].g, grading.coefficients[0].b, grading.luminance[0],
        grading.coefficients[1].r, grading.coefficients[1].g, grading.coefficients[1].b, grading.luminance[1],
        grading.coefficients[2].r, grading.coefficients[2].g, grading.coefficients[2].b, grading.luminance[2],
        grading.coefficients[3].r, grading.coefficients[3].g, grading.coefficients[3].b, grading.luminance[3]
    };
    glUniform4fv(context.uniform("colorGrading[0]"), 4, coefficients);
    glUniform4f(context.uniform("colorGradingMix"), grading.blending, grading.balance, setup.roiRect[2], setup.roiRect[3]);
    glUniform4fv(context.uniform("hslHue[0]"), 2, params.hsl.hue.data());
    glUniform4fv(context.uniform("hslSaturation[0]"), 2, params.hsl.saturation.data());
    glUniform4fv(context.uniform("hslLightness[0]"), 2, params.hsl.lightness.data());

    if (setup.useGpuBasicField && !glesDeferGpuBasicField(setup)) {
        context.computeBasicToneFieldGpu(params, 1, setup.upw, setup.uph, setup.toSrgb, setup.sourceFingerprint,
                                         setup.gpuFieldW, setup.gpuFieldH);
        glUseProgram(context.program);
        context.setAuxFromGpuBasicField(params, setup.useDcp, setup.gpuFieldW, setup.gpuFieldH);
        setup.bt = params.basicV3 && params.basicTone.active();
    } else {
        const auto& bf = setup.effectiveParams.basicToneField;
        const bool hasCpuField = bf && !bf->empty();
        const bool needField = renderParamsNeedBasicToneField(setup.effectiveParams) && hasCpuField;
        setup.bt = setup.effectiveParams.basicV3 && setup.effectiveParams.basicTone.active() && hasCpuField;
        setup.gpuFieldW = needField ? static_cast<uint32_t>(bf->width) : 1u;
        setup.gpuFieldH = needField ? static_cast<uint32_t>(bf->height) : 1u;
        context.setAuxAndDcp(setup.effectiveParams, setup.useDcp);
    }
    glUniform1i(context.uniform("basicV3"), params.basicV3 ? 1 : 0);
    const bool isBasicV5 = usesBasicV5Controls(params.processingVersion);
    const auto cv5 = isBasicV5 ? basicContrastV5Params(std::clamp(params.contrast, 0.0f, 2.0f) - 1.0f) : BasicContrastV5Params{};
    setup.resolvedBasicQuantiles = resolveGpuBasicToneGuideQuantilesForParams(setup.effectiveParams, setup.input, setup.toSrgb,
        setup.revision, &context.basicQuantilesKey, &context.basicQuantiles);
    const auto btV5 = resolveGpuBasicToneV5GainParams(params, setup.resolvedBasicQuantiles);
    glUniform3f(context.uniform("contrastV5"), isBasicV5 ? 1.0f : 0.0f, cv5.exponent, cv5.pivotScale);
    glUniform3f(context.uniform("basicToneV5S"), btV5.sLo, btV5.sSpan, btV5.sCoeff);
    glUniform4f(context.uniform("basicToneV5H"), btV5.hLo, btV5.hSpan, btV5.hCoeff, btV5.displayMix);
    const auto vv5 = isBasicV5 ? basicVibranceV5Params(params.toneControls.vibrance) : BasicVibranceV5Params{};
    glUniform4fv(context.uniform("vibranceV5A"), 1, vv5.coeffA);
    glUniform4fv(context.uniform("vibranceV5B"), 1, vv5.coeffB);
    glUniform1i(context.uniform("basicToneActive"), setup.bt ? 1 : 0);
    glUniform2ui(context.uniform("basicFieldSize"), setup.gpuFieldW, setup.gpuFieldH);
    glUniform4f(context.uniform("basicTone"),
        setup.bt ? std::clamp(params.basicTone.highlights, -1.0f, 1.0f) : 0.0f,
        setup.bt ? std::clamp(params.basicTone.shadows, -1.0f, 1.0f) : 0.0f,
        setup.roiRect[0], setup.roiRect[1]);
    context.setLut(setup.useLut ? params.lut : nullptr);
}

PhotoRenderSetup buildPhotoRenderSetup(
    const GpuSourceSpan& input, ColorSpace inputSpace, const RenderParams& params,
    uint32_t width, uint32_t height, uint64_t revision,
    bool analogActive, bool suppressBaseLook, bool useDcp, bool useLut) {
    const int pw = input.width;
    const int ph = input.height;
    const uint32_t upw = static_cast<uint32_t>(pw);
    const uint32_t uph = static_cast<uint32_t>(ph);
    const bool defringeActive = params.defringe.active();
    const bool maskDehazeV5Active = localMasksNeedBasicV5Dehaze(params.processingVersion, params.localMasks);
    const bool maskContrastV5Active = localMasksNeedBasicV5Contrast(params.processingVersion, params.localMasks);
    const bool maskClarityV5Active = localMasksNeedBasicV5Clarity(params.processingVersion, params.localMasks);
    const bool maskTextureV5Active = localMasksNeedBasicV5Texture(params.processingVersion, params.localMasks);
    const bool postLookMaskReadsColor = localMasksPostLookV5ReadsColor(params.processingVersion, params.localMasks);
    const bool dehazeActive = (params.atmosphere.dehaze != 0.0f) || maskDehazeV5Active;
    const bool clarityActive = (params.atmosphere.clarity != 0.0f) || maskClarityV5Active;
    const bool textureActive = (params.atmosphere.texture != 0.0f) || maskTextureV5Active;
    const bool sharpenV2Active = params.sharpening > 0.0f && params.sharpenV2.luminanceV2;
    const bool doGeom = params.applyGeometryOnGpu && params.geometry.active();
    const bool doOutSharpen = params.applyOutputSharpeningOnGpu && params.outputSharpening != OutputSharpening::Off;
    const bool doSurface = params.gpuSurface != nullptr;
    const bool doDirect = !doSurface && params.directOutBuffer != nullptr;
    const bool maskPostLookV5Active = localMasksNeedBasicV5PostLook(params.processingVersion, params.localMasks);
    const bool otherNativeFilters = defringeActive || params.atmosphere.active() || maskPostLookV5Active || sharpenV2Active ||
        params.effects.active() || params.filmOptics.active() || params.chromaDenoise != 0 ||
        params.noiseReduction > 0 || params.sharpening > 0 || params.preserveSourceResolution ||
        params.roiMap.active();

    return PhotoRenderSetup{
        input, inputSpace, params, width, height, revision, upw, uph, pw, ph,
        params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : pw,
        params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : ph,
        params.hasCustomToSrgb
            ? params.customToSrgb
            : (inputSpace == ColorSpace::sRGB
                ? ColorConverter::Matrix3x3{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}}
                : ColorConverter::getConversionMatrix(inputSpace, ColorSpace::sRGB)),
        std::exp2(params.exposureEV) * params.brightness,
        analogActive, suppressBaseLook, useDcp, useLut, defringeActive, dehazeActive, maskDehazeV5Active,
        maskContrastV5Active, maskClarityV5Active, maskTextureV5Active, postLookMaskReadsColor,
        clarityActive, textureActive, sharpenV2Active, doGeom, doOutSharpen, doSurface, doDirect,
        (doSurface || params.outputFormat == RenderOutputFormat::RGBA8) ? 4u : 3u,
        otherNativeFilters || analogActive, otherNativeFilters, params.hasPreLookLinearStages(),
        false, true, false, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
        static_cast<uint32_t>(targetGamutFromExportColorSpace(params.exportColorSpace)),
        false, false, 1u, 1u, false, {0.0f, 0.0f, 1.0f, 1.0f}, {}, params, nullptr,
    };
}

uint64_t computeSourceFingerprint(
    uint64_t revision, const GpuSourceSpan& input, size_t inputCount,
    bool buildBasicFieldOnGpu, bool dehazeActive, bool clarityActive, bool textureActive) noexcept {
    uint64_t fp = revision;
    if (fp == 0 && (buildBasicFieldOnGpu || dehazeActive || clarityActive || textureActive)) {
        fp = 14695981039346656037ull;
        fp = fnvHashVal(fp, input.width);
        fp = fnvHashVal(fp, input.height);
        const size_t step = inputCount <= 65536u ? 1u : std::max<size_t>(1u, inputCount / 4096u);
        for (size_t i = 0; i < inputCount; i += step) {
            fp = fnvHashVal(fp, input.pixels[i]);
        }
        if (inputCount > 0) {
            fp = fnvHashVal(fp, input.pixels[inputCount - 1u]);
        }
        if (fp == 0) fp = 1u;
    }
    return fp;
}

}

GlesPhotoRenderer::GlesPhotoRenderer() = default;
GlesPhotoRenderer::~GlesPhotoRenderer() = default;

GpuRenderOutcome GlesPhotoRenderer::renderWithOutcome(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    GpuRenderOutcome outcome;
    for (int attempt = 0; attempt < 2; ++attempt) {
        outcome = {};
        try {
            (void)renderImpl(input, inputSpace, params, width, height, revision, output, outcome);
        } catch (const std::bad_alloc& error) {
            outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, error.what()};
        }
        if (outcome.failure != GpuFailureKind::OutOfMemory || attempt > 0 || !requestGpuMemoryYield()) break;
    }
    return outcome;
}

GpuRenderOutcome GlesPhotoRenderer::renderToSurface(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, const GpuSurfaceDesc& surface, GpuRenderStatsRequest* stats,
    uint64_t decodeRevision) {
    lastReport_ = {};
#if defined(__ANDROID__)
    const bool validKind = (surface.kind == GpuSurfaceKind::AndroidHardwareBuffer && surface.pixelFormat == 1u);
#elif defined(__linux__) && !defined(SONY2FUJI_FAKE_EGL_GLES)
    if (surface.kind == GpuSurfaceKind::LinuxDmabuf &&
        (surface.flags & kLinuxDmabufFlagExport) != 0u && surface.nativeHandle != nullptr) {
        *static_cast<LinuxDmabufExportSlot*>(surface.nativeHandle) = LinuxDmabufExportSlot{};
    }
    const bool validKind = (surface.kind == GpuSurfaceKind::LinuxDmabuf &&
                            (surface.pixelFormat == 1u || surface.pixelFormat == 3u));
#else
    const bool validKind = false;
#endif
    if (!validKind || !surface.nativeHandle || surface.width == 0u || surface.height == 0u) {
        return {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Target GPU surface is unsupported by GLES"};
    }
    RenderParams effective = params;
    effective.gpuSurface = &surface;
    effective.gpuStats = stats;
    effective.directOutBuffer = nullptr;
    effective.outputTarget = RenderOutputTarget::GpuSurface;
    effective.outputFormat = RenderOutputFormat::RGBA8;
    ImageData unused;
    return renderWithOutcome(input, inputSpace, effective, surface.width, surface.height, decodeRevision, unused);
}

GpuRenderOutcome GlesPhotoRenderer::renderWithOutcome(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    return renderWithOutcome(GpuSourceSpan::fromImageData(input), inputSpace, params, width, height, revision, output);
}

bool GlesPhotoRenderer::render(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    GpuRenderOutcome outcome;
    return renderImpl(GpuSourceSpan::fromImageData(input), inputSpace, params, width, height, revision, output, outcome);
}

bool GlesPhotoRenderer::fitsDefaultResidentBudget(uint32_t width, uint32_t height) noexcept {
    if (width == 0u || height == 0u || width > INT32_MAX || height > INT32_MAX) {
        return false;
    }
    const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (pixels > static_cast<uint64_t>(INT32_MAX)) {
        return false;
    }
    const GpuMemoryBudget budget = resolveAndroidGlesMemoryBudget(0u, kPhotoTileBytes);
    const uint64_t rgbBytes = pixels * sizeof(RGB);
    if (isMobileBudgetSource(budget.source)) {
        return budget.residentBudgetBytes > 0u &&
            rgbBytes <= budget.legacyResidentBufferBytes &&
            rgbBytes * 3u <= budget.residentBudgetBytes;
    }
    return rgbBytes <= kCacheBytes;
}

bool GlesPhotoRenderer::fitsResidentBudget(uint32_t width, uint32_t height) const noexcept {
    if (!fitsDefaultResidentBudget(width, height)) {
        return false;
    }
    if (!impl_) return true;
    const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    const GpuMemoryBudget budget = resolveAndroidGlesMemoryBudget(impl_->blockLimit, kPhotoTileBytes);
    const size_t maxResBytes = static_cast<size_t>(
        std::min<uint64_t>(budget.legacyResidentBufferBytes, impl_->blockLimit));
    const uint64_t rgbBytes = pixels * sizeof(RGB);
    if (isMobileBudgetSource(budget.source) &&
        (budget.residentBudgetBytes == 0u || rgbBytes * 3u > budget.residentBudgetBytes)) {
        return false;
    }
    return pixels <= impl_->dispatchLimit && rgbBytes <= maxResBytes;
}

bool GlesPhotoRenderer::isReadyForQuery() const noexcept {
    return impl_ != nullptr || (!initUnavailable_ && retry_.ready(glesRetryNow()));
}

int GlesPhotoRenderer::maxTextureDimension() const noexcept {
    return impl_ ? static_cast<int>(impl_->maxTexture2D) : 0;
}

void* GlesPhotoRenderer::glesDisplayHandle() const noexcept {
    return (impl_ && impl_->display != EGL_NO_DISPLAY) ? static_cast<void*>(impl_->display) : nullptr;
}

void* GlesPhotoRenderer::glesContextHandle() const noexcept {
    return (impl_ && impl_->context != EGL_NO_CONTEXT) ? static_cast<void*>(impl_->context) : nullptr;
}

void* GlesPhotoRenderer::glesSurfaceHandle() const noexcept {
    return (impl_ && impl_->surface != EGL_NO_SURFACE) ? static_cast<void*>(impl_->surface) : nullptr;
}

void GlesPhotoRenderer::releaseSourceCache() noexcept {
    if (impl_) {
        try {
            impl_->releaseSourceCache();
        } catch (...) {
            impl_->cachedMode = Impl::CacheMode::None;
            impl_->cachedRevision = 0;
        }
    }
}

void GlesPhotoRenderer::releaseWorkspace() noexcept {
    if (impl_) {
        try {
            impl_->releaseWorkspace();
        } catch (...) {
        }
    }
}

uint64_t GlesPhotoRenderer::sourceUploadCount() const noexcept {
    return impl_ ? impl_->sourceUploads : 0u;
}

uint64_t GlesPhotoRenderer::readbackCount() const noexcept {
    return impl_ ? impl_->readbacks : 0u;
}

uint64_t GlesPhotoRenderer::textureV5FieldBuilds() const noexcept {
    return impl_ ? impl_->texV5FieldBuilds : 0u;
}

bool GlesPhotoRenderer::lastRenderResident() const noexcept {
    return impl_ ? impl_->lastResident : false;
}

GpuExecutionReport GlesPhotoRenderer::lastExecutionReport() const noexcept {
    return lastReport_;
}

size_t GlesPhotoRenderer::sourceCacheBytes() const noexcept {
    return impl_ ? impl_->sourceCacheBytes() : 0u;
}

size_t GlesPhotoRenderer::workspaceBytes() const noexcept {
    return impl_ ? impl_->workspaceBytes() : 0u;
}

uint64_t GlesPhotoRenderer::programBinaryCacheHits() const noexcept {
    return impl_ ? impl_->programCacheStats.hits : 0u;
}

uint64_t GlesPhotoRenderer::programBinaryCacheMisses() const noexcept {
    return impl_ ? impl_->programCacheStats.misses : 0u;
}

uint64_t GlesPhotoRenderer::programBinaryCacheWrites() const noexcept {
    return impl_ ? impl_->programCacheStats.writes : 0u;
}

uint64_t GlesPhotoRenderer::programBinaryCacheFallbacks() const noexcept {
    return impl_ ? impl_->programCacheStats.fallbacks : 0u;
}

void GlesPhotoRenderer::resetProgramBinaryCacheStats() noexcept {
    if (impl_) {
        impl_->programCacheStats = {};
    }
}

bool GlesPhotoRenderer::renderImpl(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output,
    GpuRenderOutcome& outcome) {
    outcome = {};
    lastReport_ = {};
    const bool analogActive = params.analog.active();
    const bool suppressBaseLook = params.analog.filmEnabled;
    const bool useDcp = !suppressBaseLook && params.dcp && params.lutStrength > 0.0f;
    const bool useLut = !suppressBaseLook && params.lut && params.lutStrength > 0.0f;
    if (!validateRenderInputs(input, params, width, height, analogActive, useDcp, useLut, outcome)) {
        return false;
    }
    if (!impl_ && !retry_.ready(glesRetryNow())) {
        if (initUnavailable_) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::Cooldown,
                lastInitError_.empty() ? "OpenGL ES 3.1 unavailable (retry cooldown)" : lastInitError_};
        } else {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::Cooldown,
                lastInitError_.empty() ? "OpenGL ES device recovery cooldown" : lastInitError_};
        }
        return false;
    }
    bool initializing = !impl_;
    try {
        if (!impl_) { impl_ = std::make_unique<Impl>(); impl_->initialize(); }
        initializing = false;
        auto& context = *impl_;
        EglContextBinding binding(context.display, context.surface, context.context);
        if (!binding.bound) throw EglFailure(binding.error);
        checkProcessingCancellation();
        if (!validateSurfaceDescriptor(context, params, width, height, outcome)) {
            return false;
        }

        PhotoRenderSetup setup = buildPhotoRenderSetup(
            input, inputSpace, params, width, height, revision,
            analogActive, suppressBaseLook, useDcp, useLut);

        if (!planGlesExecution(context, setup, lastReport_, outcome)) {
            return false;
        }
        setup.useGpuBasicField = setup.fullResident && params.computeBasicToneFieldOnGpu &&
            renderParamsNeedBasicToneField(params);
        setup.sourceFingerprint = computeSourceFingerprint(
            setup.revision, setup.input, setup.input.pixelCount,
            setup.useGpuBasicField, setup.dehazeActive, setup.clarityActive, setup.textureActive);
        prepareSourceAndUniforms(context, setup);

        context.lastResident = false;
        bool ok = false;
        const bool areaFinalShrink = (setup.params.intent != RenderIntent::Preview) &&
            usesBasicV5Controls(setup.params.processingVersion) && (setup.width < setup.upw || setup.height < setup.uph);
        if (setup.nativeFilters || setup.doGeom || setup.doOutSharpen || setup.doDirect ||
            setup.doSurface || setup.hasPreLook || (setup.fullResident && areaFinalShrink)) {
            ok = setup.fullResident
                ? executeResidentPipeline(context, setup, output, outcome, lastReport_)
                : executeBandedPipeline(context, setup, output, outcome, lastReport_);
        } else {
            ok = executeSimplePipeline(context, setup, output, outcome, lastReport_);
        }
        if (!ok) {
            context.lmBrushPool.discardUnconfirmedFrame();
            return false;
        }
        context.lmBrushPool.confirmFrame();
        retry_.succeeded();
        initUnavailable_ = false;
        lastInitError_.clear();
        return true;
    } catch (const ProcessingCancelled&) {
        if (impl_) {
            impl_->lmBrushPool.discardUnconfirmedFrame();
            impl_->clearStickyErrors();
        }
        throw;
    } catch (const std::bad_alloc&) {
        if (impl_) {
            impl_->lmBrushPool.discardUnconfirmedFrame();
            impl_->clearStickyErrors();
        }
        throw;
    } catch (const GpuUnavailableError& error) {
        glesLogWarn("%s; falling back when Auto is selected", error.what());
        initUnavailable_ = true;
        lastInitError_ = error.what();
        retry_.failed(glesRetryNow());
        impl_.reset();
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::NoAdapter, error.what()};
        return false;
    } catch (const GpuCapabilityLimitError& error) {
        glesLogWarn("%s; falling back when Auto is selected", error.what());
        if (impl_) {
            impl_->lmBrushPool.discardUnconfirmedFrame();
            impl_->clearStickyErrors();
        }
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, error.what()};
        return false;
    } catch (const std::exception& error) {
        glesLogWarn("%s; falling back when Auto is selected", error.what());
        if (initializing || glesLostDevice(error)) {
            initUnavailable_ = false;
            lastInitError_ = error.what();
            retry_.failed(glesRetryNow());
            impl_.reset();
        } else if (impl_) {
            impl_->lmBrushPool.discardUnconfirmedFrame();
            impl_->clearStickyErrors();
        }
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, error.what()};
        return false;
    }
}

}
