#include "backends/gpu/gles/gles_photo_internal.h"
#include "backends/gpu/common/photo_bands.h"

namespace sony2fuji::gles_photo_detail {
namespace {

void restoreBandedPhotoProgramState(GlesPhotoContext& context) {
    glUseProgram(context.program);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, context.curveUbo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, context.dcpUbo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 2, context.colorScienceUbo);
}

void applyDehazeBanded(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                       ImageData& native, uint32_t curW, uint32_t curH) {
    const auto& params = setup.params;
    const auto tgtGamut = static_cast<TargetGamut>(setup.targetGamut);
    const bool hasPre = params.precomputedDehaze && !params.precomputedDehaze->slope.empty();
    DehazeAnalysis localDehaze;
    const DehazeAnalysis& dehazeState = hasPre
        ? *params.precomputedDehaze
        : resolveDehazeAnalysis(native, params.dehazeCache, setup.diagSrcW, setup.diagSrcH,
                                params.processingVersion, localDehaze, tgtGamut);
    std::vector<float> dehazeData;
    SpatialGpuParams spDehaze{};
    spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
    spDehaze.strength = params.atmosphere.dehaze;
    packDehazeAnalysisBuffer(dehazeState, dehazeData, spDehaze);
    if (params.atmosphere.dehaze != 0.0f) {
        fillSpatialDehazeV5Params(params.atmosphere.dehaze, tgtGamut, spDehaze);
        fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
        ImageData dehazed(static_cast<int>(curW), static_cast<int>(curH));
        context.spatialBands(native, dehazed, spDehaze, 0u, &dehazeData);
        native = std::move(dehazed);
    }
    if (setup.maskDehazeV5Active) {
        context.uploadField(&dehazeData);
        const LocalMaskSavedWeights* wHost = setup.savedMaskWeights.empty() ? nullptr : &setup.savedMaskWeights;
        LocalMaskDehazeV5GpuContext dzCtx{static_cast<uint32_t>(dehazeState.width),
            static_cast<uint32_t>(dehazeState.height), tgtGamut, dehazeState.airlight, false,
            LocalMaskPostLookV5Kind::Dehaze, wHost != nullptr, true};
        context.runLocalMasksBanded(native, params, nullptr, context.buffers[3], &dzCtx, nullptr, wHost);
    }
}

void runToneAndContrastMasksBanded(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                                   ImageData& native, uint32_t curW, uint32_t curH) {
    const auto& params = setup.params;
    restoreBandedPhotoProgramState(context);
    context.setAuxAndDcp(setup.effectiveParams, false);
    if (!setup.maskContrastV5Active) {
        ImageData toned(static_cast<int>(curW), static_cast<int>(curH));
        context.bands(native, curW, curH, 2, &toned, 3);
        native = std::move(toned);
        return;
    }
    const bool hasPre = (setup.csUbo.csFlags[1] != 0u) || params.toneControls.blackPoint != 0.0f ||
        params.toneControls.whitePoint != 0.0f || setup.anyCurve || params.parametricCurve.active() ||
        params.toneCurve != 0.0f || std::clamp(params.contrast, 0.f, 2.f) != 1.0f;
    const bool hasPost = std::clamp(params.saturation, 0.f, 2.f) != 1.0f || params.toneControls.vibrance != 0.0f ||
        params.hsl.active() || params.colorGrading.active() ||
        (setup.csUbo.csFlags[2] != 0u) || ((setup.csUbo.csFlags[3] & 1u) != 0u);
    auto restoreToneUniforms = [&]() {
        glUseProgram(context.program);
        glUniform4f(context.uniform("tone"), std::clamp(params.contrast, 0.f, 2.f), std::clamp(params.saturation, 0.f, 2.f),
            std::clamp(params.highlights, -1.f, 1.f), std::clamp(params.shadows, -1.f, 1.f));
        glUniform3f(context.uniform("toneControls"), params.toneControls.blackPoint, params.toneControls.whitePoint, params.toneControls.vibrance);
        glUniform1i(context.uniform("hslActive"), params.hsl.active());
        const auto cv5 = basicContrastV5Params(std::clamp(params.contrast, 0.0f, 2.0f) - 1.0f);
        glUniform3f(context.uniform("contrastV5"), 1.0f, cv5.exponent, cv5.pivotScale);
        const auto grading = colorGradingParameters(params.colorGrading);
        const float coeffs[16] = {
            grading.coefficients[0].r, grading.coefficients[0].g, grading.coefficients[0].b, grading.luminance[0],
            grading.coefficients[1].r, grading.coefficients[1].g, grading.coefficients[1].b, grading.luminance[1],
            grading.coefficients[2].r, grading.coefficients[2].g, grading.coefficients[2].b, grading.luminance[2],
            grading.coefficients[3].r, grading.coefficients[3].g, grading.coefficients[3].b, grading.luminance[3]};
        glUniform4fv(context.uniform("colorGrading[0]"), 4, coeffs);
        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &setup.csUbo);
    };
    if (hasPre) {
        glUseProgram(context.program);
        glUniform4f(context.uniform("tone"), std::clamp(params.contrast, 0.f, 2.f), 1.0f, 0.0f, 0.0f);
        glUniform3f(context.uniform("toneControls"), params.toneControls.blackPoint, params.toneControls.whitePoint, 0.0f);
        glUniform1i(context.uniform("hslActive"), 0);
        const float zeros[16]{};
        glUniform4fv(context.uniform("colorGrading[0]"), 4, zeros);
        ColorScienceGpuParams csPre = setup.csUbo; csPre.csFlags[2] = 0u; csPre.csFlags[3] &= 4u;
        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csPre);
        ImageData toned(static_cast<int>(curW), static_cast<int>(curH));
        context.bands(native, curW, curH, 2, &toned, 3);
        native = std::move(toned);
    }
    const LocalMaskSavedWeights* wHost = setup.savedMaskWeights.empty() ? nullptr : &setup.savedMaskWeights;
    const auto cCtx = LocalMaskDehazeV5GpuContext::makeContrast(static_cast<TargetGamut>(setup.targetGamut), wHost != nullptr, true);
    context.runLocalMasksBanded(native, params, nullptr, 0u, &cCtx, nullptr, wHost);
    if (hasPost) {
        restoreBandedPhotoProgramState(context);
        context.setAuxAndDcp(setup.effectiveParams, false);
        restoreToneUniforms();
        glUniform4f(context.uniform("tone"), 1.0f, std::clamp(params.saturation, 0.f, 2.f), 0.0f, 0.0f);
        glUniform3f(context.uniform("toneControls"), 0.0f, 0.0f, params.toneControls.vibrance);
        glUniform1f(context.uniform("curve"), 0.0f);
        glUniform3f(context.uniform("contrastV5"), 1.0f, 1.0f, 1.0f);
        uint32_t zeroCurve[8]{}; zeroCurve[6] = params.displayInput ? 1u : 0u;
        zeroCurve[7] = (usesSceneGamutCompression(params.processingVersion) ? 1u : 0u) | ((setup.targetGamut & 3u) << 1u);
        glBindBuffer(GL_UNIFORM_BUFFER, context.curveUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(zeroCurve), zeroCurve);
        ColorScienceGpuParams csPost = setup.csUbo; csPost.csFlags[1] = 0u;
        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csPost);
        ImageData toned(static_cast<int>(curW), static_cast<int>(curH));
        context.bands(native, curW, curH, 2, &toned, 3);
        native = std::move(toned);
    }
    restoreToneUniforms();
}

void runBandedPreLookCalibrationAndTone(GlesPhotoContext& context, PhotoRenderSetup& setup,
                                        ImageData& native, uint32_t curW, uint32_t curH) {
    static const ColorConverter::Matrix3x3 idMat{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
    const auto& params = setup.params;
    restoreBandedPhotoProgramState(context);
    context.matrixUniform("toSrgb", idMat);
    glUniform3f(context.uniform("exposureWB"), 1.0f, 1.0f, 1.0f);
    glUniform1i(context.uniform("displayV5ExpActive"), 0);
    const bool hasCalib = (setup.csUbo.csFlags[0] & 1u) != 0u;
    ColorScienceGpuParams csNoCalib = setup.csUbo;
    csNoCalib.csFlags[0] = 0u;

    auto buildDeferredBasicField = [&]() {
        if (!(params.computeBasicToneFieldOnGpu && renderParamsNeedBasicToneField(params))) return;
        const int fieldDiagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(curW);
        const int fieldDiagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(curH);
        setup.fallbackBasicFieldPtr = std::make_shared<BasicToneV3Field>(
            buildBasicToneV3Field(native.pixels.data(), static_cast<int>(curW), static_cast<int>(curH),
                idMat, RGB{1.0f, 1.0f, 1.0f}, fieldDiagW, fieldDiagH,
                basicToneFieldVarianceEps(params.processingVersion),
                basicToneV5UnrollsDisplayShoulder(params.processingVersion, !params.displayInput)));
        setup.effectiveParams.basicToneField = setup.fallbackBasicFieldPtr;
        if (params.basicToneFieldBuildCounter) ++(*params.basicToneFieldBuildCounter);
        const bool hasField = !setup.fallbackBasicFieldPtr->empty();
        setup.bt = params.basicV3 && params.basicTone.active() && hasField;
        setup.gpuFieldW = hasField ? static_cast<uint32_t>(setup.fallbackBasicFieldPtr->width) : 1u;
        setup.gpuFieldH = hasField ? static_cast<uint32_t>(setup.fallbackBasicFieldPtr->height) : 1u;
        if (setup.fallbackBasicFieldPtr->guideQuantiles.valid) {
            setup.resolvedBasicQuantiles = setup.fallbackBasicFieldPtr->guideQuantiles;
        }
        restoreBandedPhotoProgramState(context);
        context.setAuxAndDcp(setup.effectiveParams, setup.useDcp);
    };
    auto setBasicUniforms = [&](bool active) {
        glUseProgram(context.program);
        glUniform1i(context.uniform("basicToneActive"), active ? 1 : 0);
        glUniform2ui(context.uniform("basicFieldSize"), setup.gpuFieldW, setup.gpuFieldH);
        glUniform4f(context.uniform("basicTone"),
            active ? std::clamp(params.basicTone.highlights, -1.0f, 1.0f) : 0.0f,
            active ? std::clamp(params.basicTone.shadows, -1.0f, 1.0f) : 0.0f,
            setup.roiRect[0], setup.roiRect[1]);
        if (active && setup.fallbackBasicFieldPtr && setup.fallbackBasicFieldPtr->guideQuantiles.valid &&
            usesBasicV5Controls(params.processingVersion)) {
            const auto cv5 = basicContrastV5Params(std::clamp(params.contrast, 0.0f, 2.0f) - 1.0f);
            const auto btV5 = resolveGpuBasicToneV5GainParams(params, setup.fallbackBasicFieldPtr->guideQuantiles);
            glUniform3f(context.uniform("contrastV5"), 1.0f, cv5.exponent, cv5.pivotScale);
            glUniform3f(context.uniform("basicToneV5S"), btV5.sLo, btV5.sSpan, btV5.sCoeff);
            glUniform4f(context.uniform("basicToneV5H"), btV5.hLo, btV5.hSpan, btV5.hCoeff, btV5.displayMix);
        }
    };

    if (params.basicToneGpuAfterCalibration) {
        if (hasCalib) {
            glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &setup.csUbo);
            setBasicUniforms(false);
            ImageData calibrated(static_cast<int>(curW), static_cast<int>(curH));
            context.bands(native, curW, curH, 2, &calibrated, 1);
            native = std::move(calibrated);
        }
        buildDeferredBasicField();
        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csNoCalib);
        if (setup.bt) {
            setBasicUniforms(true);
            ImageData toned(static_cast<int>(curW), static_cast<int>(curH));
            context.bands(native, curW, curH, 2, &toned, 1);
            native = std::move(toned);
        }
    } else {
        buildDeferredBasicField();
        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &setup.csUbo);
        if (hasCalib || setup.bt) {
            setBasicUniforms(setup.bt);
            ImageData preDst(static_cast<int>(curW), static_cast<int>(curH));
            context.bands(native, curW, curH, 2, &preDst, 1);
            native = std::move(preDst);
        }
        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csNoCalib);
    }
    setBasicUniforms(false);
}

bool runBandedPreLookPipeline(GlesPhotoContext& context, PhotoRenderSetup& setup,
                              ImageData& native, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    context.shrinkSsbo(context.buffers[1], context.capacities[1]);
    const bool resizeNow = params.intent == RenderIntent::Preview &&
        !setup.nativeFilters && !setup.doGeom && (setup.upw != setup.width || setup.uph != setup.height);
    const uint32_t curW = resizeNow ? setup.width : setup.upw;
    const uint32_t curH = resizeNow ? setup.height : setup.uph;
    const int stage2Kind = resizeNow ? 3 : 2;
    native = ImageData(static_cast<int>(curW), static_cast<int>(curH));

    ColorScienceGpuParams csZero = setup.csUbo;
    csZero.csFlags[0] = 0u;
    glUseProgram(context.program);
    glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csZero);
    glUniform1i(context.uniform("basicToneActive"), 0);
    const bool areaPre = usesBasicV5Controls(params.processingVersion) && (curW < setup.upw || curH < setup.uph);
    context.bands(setup.input, curW, curH, stage2Kind, &native, 1, areaPre);

    if (params.spotHeal.active()) {
        const RGB expWb(setup.exposure * params.relativeWB.r,
                        setup.exposure * params.relativeWB.g,
                        setup.exposure * params.relativeWB.b);
        context.runSpotHealBanded(native, setup.input, setup.toSrgb, expWb, params);
    }

    runBandedPreLookCalibrationAndTone(context, setup, native, curW, curH);

    const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
    if (setup.analogActive && params.analog.diffusionEnabled) {
        ScopedGlTexture linearTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
        context.uploadAnalogTexture(linearTex.id, native);
        checkProcessingCancellation();
        const auto st = runAnalogDiffusionGles(
            linearTex.id, static_cast<int>(curW), static_cast<int>(curH), setup.diagSrcW, setup.diagSrcH,
            params.roiMap, params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
        if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog diffusion failed", outcome)) return false;
        context.readAnalogTexture(linearTex.id, native);
    }
    if (setup.defringeActive) {
        SpatialGpuParams spDefringe{};
        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
        fillSpatialDefringeParams(params.defringe, spDefringe);
        ImageData defringed(static_cast<int>(curW), static_cast<int>(curH));
        context.spatialBands(native, defringed, spDefringe, 3u, nullptr);
        native = std::move(defringed);
    }
    if (localMasksHavePreLookWork(params.processingVersion, params.localMasks)) {
        LocalMaskBasicV5GpuContext lmBasicCtx{};
        const LocalMaskBasicV5GpuContext* lmBasicCtxPtr = nullptr;
        GLuint lmFieldBuf = 0u;
        if (localMasksNeedBasicV5Field(params.processingVersion, params.localMasks) &&
            setup.effectiveParams.basicToneField && !setup.effectiveParams.basicToneField->empty()) {
            lmBasicCtx.fieldWidth = static_cast<uint32_t>(setup.effectiveParams.basicToneField->width);
            lmBasicCtx.fieldHeight = static_cast<uint32_t>(setup.effectiveParams.basicToneField->height);
            lmBasicCtx.quantiles = setup.resolvedBasicQuantiles;
            lmBasicCtx.displayInput = params.displayInput;
            if (setup.defringeActive) context.setAuxAndDcp(setup.effectiveParams, false);
            lmBasicCtxPtr = &lmBasicCtx;
            lmFieldBuf = context.buffers[3];
        }
        context.runLocalMasksBanded(native, params, lmBasicCtxPtr, lmFieldBuf, nullptr,
            setup.postLookMaskReadsColor ? &setup.savedMaskWeights : nullptr, nullptr);
    }

    if (setup.analogActive && params.analog.filmEnabled) {
        {
            ScopedGlTexture linearTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
            context.uploadAnalogTexture(linearTex.id, native);
            ScopedGlTexture displayTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
            checkProcessingCancellation();
            const auto st = runAnalogFilmGles(
                linearTex.id, displayTex.id, static_cast<int>(curW), static_cast<int>(curH),
                setup.diagSrcW, setup.diagSrcH, params.roiMap, params.analog, params.displayInput,
                analogPurpose, 0u);
            if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog film emulation failed", outcome)) return false;
            context.readAnalogTexture(displayTex.id, native);
        }
        if (setup.targetGamut != 0u) {
            restoreBandedPhotoProgramState(context);
            ImageData converted(static_cast<int>(curW), static_cast<int>(curH));
            context.bands(native, curW, curH, 2, &converted, 6);
            native = std::move(converted);
        }
        if (setup.dehazeActive) applyDehazeBanded(context, setup, native, curW, curH);
        runToneAndContrastMasksBanded(context, setup, native, curW, curH);
        if (!setup.maskClarityV5Active && !setup.maskTextureV5Active) setup.savedMaskWeights = {};
        return true;
    }

    restoreBandedPhotoProgramState(context);
    context.setLut(setup.useLut ? params.lut : nullptr);
    context.setAuxAndDcp(setup.effectiveParams, setup.useDcp);
    if (setup.dehazeActive || localMasksNeedBasicV5PostLook(params.processingVersion, params.localMasks)) {
        ImageData baseOut(static_cast<int>(curW), static_cast<int>(curH));
        context.bands(native, curW, curH, 2, &baseOut, 2);
        if (setup.useDcp && context.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            return false;
        }
        native = std::move(baseOut);
        if (setup.dehazeActive) applyDehazeBanded(context, setup, native, curW, curH);
        runToneAndContrastMasksBanded(context, setup, native, curW, curH);
        if (!setup.maskClarityV5Active && !setup.maskTextureV5Active) setup.savedMaskWeights = {};
    } else {
        ImageData postLook(static_cast<int>(curW), static_cast<int>(curH));
        context.bands(native, curW, curH, 2, &postLook, 5);
        if (setup.useDcp && context.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            return false;
        }
        native = std::move(postLook);
    }
    return true;
}

bool runBandedAnalogPipeline(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                             ImageData& native, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    const uint32_t upw = setup.upw;
    const uint32_t uph = setup.uph;
    context.bands(setup.input, upw, uph, 2, &native, 1);
    const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
    {
        ScopedGlTexture linearTex(context.createAnalogTexture(setup.pw, setup.ph));
        context.uploadAnalogTexture(linearTex.id, native);
        if (params.analog.diffusionEnabled) {
            checkProcessingCancellation();
            const auto st = runAnalogDiffusionGles(
                linearTex.id, setup.pw, setup.ph, setup.diagSrcW, setup.diagSrcH, params.roiMap,
                params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
            if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog diffusion failed", outcome)) return false;
            if (setup.defringeActive || !params.analog.filmEnabled) {
                context.readAnalogTexture(linearTex.id, native);
            }
        }
        if (setup.defringeActive) {
            SpatialGpuParams spDefringe{};
            spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
            fillSpatialDefringeParams(params.defringe, spDefringe);
            ImageData defringed(setup.pw, setup.ph);
            context.spatialBands(native, defringed, spDefringe, 3u, nullptr);
            native = std::move(defringed);
            if (params.analog.filmEnabled) {
                context.uploadAnalogTexture(linearTex.id, native);
            }
        }
        if (params.analog.filmEnabled) {
            ScopedGlTexture displayTex(context.createAnalogTexture(setup.pw, setup.ph));
            checkProcessingCancellation();
            const auto st = runAnalogFilmGles(
                linearTex.id, displayTex.id, setup.pw, setup.ph, setup.diagSrcW, setup.diagSrcH,
                params.roiMap, params.analog, params.displayInput, analogPurpose, 0u);
            if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog film emulation failed", outcome)) return false;
            context.readAnalogTexture(displayTex.id, native);
            displayTex.reset();
            if (setup.targetGamut != 0u) {
                restoreBandedPhotoProgramState(context);
                ImageData converted(setup.pw, setup.ph);
                context.bands(native, upw, uph, 2, &converted, 6);
                native = std::move(converted);
            }
        } else {
            linearTex.reset();
            restoreBandedPhotoProgramState(context);
            context.setLut(setup.useLut ? params.lut : nullptr);
            context.setAuxAndDcp(setup.effectiveParams, setup.useDcp);
            ImageData baseOut(setup.pw, setup.ph);
            context.bands(native, upw, uph, 2, &baseOut, 2);
            if (setup.useDcp && context.hasDcpInvalid()) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                return false;
            }
            native = std::move(baseOut);
        }
    }
    if (setup.dehazeActive) {
        applyDehazeBanded(context, setup, native, upw, uph);
    }
    restoreBandedPhotoProgramState(context);
    context.setAuxAndDcp(setup.effectiveParams, false);
    ImageData toned(setup.pw, setup.ph);
    context.bands(native, upw, uph, 2, &toned, 3);
    native = std::move(toned);
    return true;
}

bool runBandedStandardLookPipeline(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                                   ImageData& native, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    const uint32_t upw = setup.upw;
    const uint32_t uph = setup.uph;
    if (setup.defringeActive) {
        context.bands(setup.input, upw, uph, 2, &native, 1);
        SpatialGpuParams spDefringe{};
        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
        fillSpatialDefringeParams(params.defringe, spDefringe);
        ImageData defringed(setup.pw, setup.ph);
        context.spatialBands(native, defringed, spDefringe, 3u, nullptr);
        context.setAuxAndDcp(setup.effectiveParams, setup.useDcp);
        context.bands(defringed, upw, uph, 2, &native, 2);
        if (setup.useDcp && context.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            return false;
        }
        if (setup.dehazeActive) {
            applyDehazeBanded(context, setup, native, upw, uph);
        }
        context.setAuxAndDcp(setup.effectiveParams, false);
        ImageData toned(setup.pw, setup.ph);
        context.bands(native, upw, uph, 2, &toned, 3);
        native = std::move(toned);
        return true;
    }
    if (setup.dehazeActive) {
        context.bands(setup.input, upw, uph, 2, &native, 4);
        if (setup.useDcp && context.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            return false;
        }
        applyDehazeBanded(context, setup, native, upw, uph);
        context.setAuxAndDcp(setup.effectiveParams, false);
        ImageData toned(setup.pw, setup.ph);
        context.bands(native, upw, uph, 2, &toned, 3);
        native = std::move(toned);
        return true;
    }
    context.bands(setup.input, upw, uph, 2, &native, 0);
    if (setup.useDcp && context.hasDcpInvalid()) {
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
        return false;
    }
    return true;
}

bool runBandedPostFiltersAndOutput(GlesPhotoContext& context, PhotoRenderSetup& setup,
                                   ImageData& native, ImageData& output, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    if (params.chromaDenoise != 0) {
        lastGpuFilterOutcome() = {};
        const bool allowUnboundedChroma =
            usesSceneGamutCompression(params.processingVersion) || (setup.targetGamut != 0u);
        const auto chromaErr = applyChromaDenoiseWorking(
            native, params.chromaDenoise, nullptr, GpuMode::Force, params.exportColorSpace, allowUnboundedChroma);
        if (chromaErr != ErrorCode::Success) {
            return failGpuFilter("GLES chroma denoise failed", outcome, chromaErr);
        }
    }
    if (params.noiseReduction > 0) {
        lastGpuFilterOutcome() = {};
        if (!gpuDetailFilter(native, params.noiseReduction, 0.0f)) {
            return failGpuFilter("GLES detail filter failed", outcome);
        }
    }
    if (setup.clarityActive) {
        const TargetGamut gamut = static_cast<TargetGamut>(setup.targetGamut);
        const bool hasPre = params.precomputedClarity && !params.precomputedClarity->empty();
        ClarityField localClarity;
        const ClarityField& clarityState = hasPre ? *params.precomputedClarity
            : resolveClarityField(native, params.clarityCache, setup.diagSrcW, setup.diagSrcH,
                params.processingVersion, localClarity, gamut);
        std::vector<float> clarityData;
        SpatialGpuParams spClarity{};
        spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
        packClarityFieldBuffer(clarityState, clarityData, spClarity);
        fillSpatialClarityV5Params(params.atmosphere.clarity, gamut, spClarity);
        fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
        if (params.atmosphere.clarity != 0.0f) {
            ImageData clarified(setup.pw, setup.ph);
            context.spatialBands(native, clarified, spClarity, 0u, &clarityData);
            native = std::move(clarified);
        }
        if (setup.maskClarityV5Active) {
            std::vector<float> maskData;
            SpatialGpuParams spMask = spClarity;
            if (params.atmosphere.clarity != 0.0f) {
                const bool hasPreM = params.precomputedMaskClarity && !params.precomputedMaskClarity->empty();
                ClarityField localM;
                const ClarityField& mRef = hasPreM ? *params.precomputedMaskClarity
                    : resolveClarityField(native, params.maskClarityCache, setup.diagSrcW, setup.diagSrcH,
                        params.processingVersion, localM, gamut);
                packClarityFieldBuffer(mRef, maskData, spMask);
            }
            const auto& activeData = maskData.empty() ? clarityData : maskData;
            context.uploadField(&activeData);
            const LocalMaskSavedWeights* wHost = setup.savedMaskWeights.empty() ? nullptr : &setup.savedMaskWeights;
            const LocalMaskDehazeV5GpuContext clCtx = LocalMaskDehazeV5GpuContext::makeClarity(
                spMask.flags[1], spMask.flags[2], gamut, wHost != nullptr, wHost != nullptr);
            context.runLocalMasksBanded(native, params, nullptr, context.buffers[3], &clCtx, nullptr, wHost);
        }
    }
    if (setup.textureActive) {
        ImageData textured(setup.pw, setup.ph);
        if (usesBasicV5Controls(params.processingVersion)) {
            const LocalMaskSavedWeights* wHost = setup.savedMaskWeights.empty() ? nullptr : &setup.savedMaskWeights;
            context.spatialTextureV5Bands(native, textured, params, setup.targetGamut, setup.maskTextureV5Active, wHost);
        } else {
            const auto [texDiagW, texDiagH] = resolveTextureSourceSize(setup.pw, setup.ph, params.roiMap);
            const float texSigma = textureBlurSigma(texDiagW, texDiagH);
            context.spatialTextureBands(native, textured, texSigma, params.atmosphere.texture);
        }
        native = std::move(textured);
    }
    setup.savedMaskWeights = {};
    const bool unboundedTail = usesSceneGamutCompression(params.processingVersion);
    if (params.filmOptics.active()) {
        lastGpuFilterOutcome() = {};
        if (!gpuFilmOptics(native, params.filmOptics, params.precomputedFilmOptics.get(), params.roiMap, unboundedTail)) {
            return failGpuFilter("GLES film optics filter failed", outcome);
        }
    }
    if (setup.sharpenV2Active) {
        ImageData sharpened(setup.pw, setup.ph);
        context.spatialSharpenV2Bands(native, sharpened, params.sharpening, params.sharpenV2, unboundedTail);
        native = std::move(sharpened);
    } else if (params.sharpening > 0) {
        lastGpuFilterOutcome() = {};
        if (!gpuDetailFilter(native, 0.0f, params.sharpening, unboundedTail)) {
            return failGpuFilter("GLES detail filter failed", outcome);
        }
    }
    if (params.effects.active()) {
        lastGpuFilterOutcome() = {};
        if (!gpuPhotoEffects(native, params.effects, params.roiMap, unboundedTail)) {
            return failGpuFilter("GLES photo effects failed", outcome);
        }
    }
    if (setup.width != static_cast<uint32_t>(native.width) || setup.height != static_cast<uint32_t>(native.height)) {
        glUseProgram(context.program);
        glUniform1i(context.uniform("evalPhase"), 0);
        ImageData resized(static_cast<int>(setup.width), static_cast<int>(setup.height));
        const bool areaOut = usesBasicV5Controls(params.processingVersion) &&
            (setup.width < static_cast<uint32_t>(native.width) || setup.height < static_cast<uint32_t>(native.height));
        context.bands(native, setup.width, setup.height, 4, &resized, 0, areaOut);
        native = std::move(resized);
    }
    if ((setup.doOutSharpen || setup.doDirect || setup.doSurface) && setup.dstBytes <= setup.maxResBytes &&
        setup.dstPixels <= context.dispatchLimit &&
        (!(setup.doDirect || setup.doSurface) ||
         (setup.directWords * sizeof(uint32_t) <= setup.maxResBytes &&
          setup.directWords <= context.dispatchLimit))) {
        int cur = 0;
        context.allocate(0, setup.dstBytes);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(setup.dstBytes), native.pixels.data());
        checkGL();
        if (setup.doOutSharpen) {
            context.runOutputSharpenResident(0, 2, setup.width, setup.height, params.outputSharpening,
                                             unboundedTail, setup.targetGamut);
            cur = 2;
            outcome.appliedOutputSharpening = true;
        } else if (params.applyOutputSharpeningOnGpu) {
            outcome.appliedOutputSharpening = true;
        }
        if (setup.doSurface) {
            context.writeSurfaceRgba8FromSsbo(cur, setup.width, setup.height, *params.gpuSurface, params.gpuStats, setup.targetGamut);
            outcome.wroteDirectBuffer = true;
        } else if (setup.doDirect) {
            context.runQuantizeTpdfResident(cur, setup.width, setup.height, setup.directChannels,
                                            *params.directOutBuffer, setup.targetGamut);
            outcome.wroteDirectBuffer = true;
        } else {
            context.readBuffer(cur, native.pixels.data(), setup.dstBytes);
            output = std::move(native);
        }
    } else {
        if (setup.doSurface) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "GLES GPU surface output exceeds resident SSBO capacity"};
            return false;
        }
        output = std::move(native);
    }
    return true;
}

}

bool executeBandedPipeline(GlesPhotoContext& context, PhotoRenderSetup& setup,
                           ImageData& output, GpuRenderOutcome& outcome,
                           GpuExecutionReport& lastReport) {
    if (setup.doGeom) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Geometry transform exceeds resident GPU SSBO capacity"};
        return false;
    }
    context.cachedMode = GlesPhotoContext::CacheMode::None;
    context.cachedRevision = 0;
    ImageData native(setup.pw, setup.ph);
    if (setup.hasPreLook) {
        if (!runBandedPreLookPipeline(context, setup, native, outcome)) return false;
    } else if (!setup.nativeFilters) {
        const bool areaShrink = usesBasicV5Controls(setup.params.processingVersion) &&
            (setup.width < setup.upw || setup.height < setup.uph);
        if (areaShrink && setup.params.intent != RenderIntent::Preview) {
            context.bands(setup.input, setup.upw, setup.uph, 2, &native, 0);
            if (setup.useDcp && context.hasDcpInvalid()) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                return false;
            }
        } else {
            ImageData result(static_cast<int>(setup.width), static_cast<int>(setup.height));
            const int st = (setup.params.intent == RenderIntent::Preview) ? 3 : 2;
            context.bands(setup.input, setup.width, setup.height, st, &result, 0, areaShrink);
            if (setup.useDcp && context.hasDcpInvalid()) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                return false;
            }
            native = std::move(result);
        }
    } else if (setup.analogActive) {
        if (!runBandedAnalogPipeline(context, setup, native, outcome)) return false;
    } else {
        if (!runBandedStandardLookPipeline(context, setup, native, outcome)) return false;
    }
    if (!runBandedPostFiltersAndOutput(context, setup, native, output, outcome)) {
        return false;
    }
    if (setup.params.applyGeometryOnGpu) outcome.appliedGeometry = true;
    lastReport.tier = GpuExecutionTier::Banded;
    lastReport.bandRows = setup.plannedBandRows;
    lastReport.haloRows = setup.plannedHaloRows;
    return true;
}

bool executeSimplePipeline(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                           ImageData& output, GpuRenderOutcome& outcome,
                           GpuExecutionReport& lastReport) {
    ImageData result(static_cast<int>(setup.width), static_cast<int>(setup.height));
    const size_t bytes = result.pixels.size() * sizeof(RGB);
    const bool preview = setup.params.intent == RenderIntent::Preview;
    const bool cache = setup.plannedResidentAllowed && preview && !setup.useDcp && setup.revision != 0 &&
        bytes <= setup.maxResBytes && result.pixels.size() <= context.dispatchLimit;
    const bool areaShrink = usesBasicV5Controls(setup.params.processingVersion) &&
        (setup.width < setup.upw || setup.height < setup.uph);
    if (cache) {
        if (context.cachedMode != GlesPhotoContext::CacheMode::PreviewResized ||
            context.cachedRevision != setup.revision || context.cachedWidth != setup.width ||
            context.cachedHeight != setup.height || context.cachedAreaResize != areaShrink) {
            context.cachedMode = GlesPhotoContext::CacheMode::None;
            context.cachedRevision = 0;
            context.allocate(1, bytes);
            context.bands(setup.input, setup.width, setup.height, 0, nullptr, 0, areaShrink);
            ++context.sourceUploads;
            context.cachedMode = GlesPhotoContext::CacheMode::PreviewResized;
            context.cachedRevision = setup.revision;
            context.cachedWidth = setup.width;
            context.cachedHeight = setup.height;
            context.cachedAreaResize = areaShrink;
        }
        context.allocate(2, bytes);
        context.sizeUniform("sourceSize", setup.width, setup.height);
        context.sizeUniform("destinationSize", setup.width, setup.height);
        context.dispatch(1, 2, result.pixels.size(), 0, 0, 0, 1, 0);
        context.read(result.pixels.data(), bytes);
        context.lastResident = true;
    } else if (!preview && areaShrink) {
        context.cachedMode = GlesPhotoContext::CacheMode::None;
        context.cachedRevision = 0;
        restoreBandedPhotoProgramState(context);
        const size_t bandByteLimit = std::min(
            std::min(context.activeBandLimit, context.blockLimit),
            context.dispatchLimit * sizeof(RGB));
        const PhotoBands plan(setup.upw, setup.uph, setup.width, setup.height, bandByteLimit, context.dispatchLimit, true);
        const size_t sourceRowBytes = static_cast<size_t>(setup.upw) * sizeof(RGB);
        const size_t outputRowBytes = static_cast<size_t>(setup.width) * sizeof(RGB);
        for (uint32_t row = 0; row < setup.height;) {
            checkProcessingCancellation();
            const auto band = plan.at(row);
            const size_t srcRows = static_cast<size_t>(band.last - band.first + 1u);
            const size_t srcBandBytes = srcRows * sourceRowBytes;
            const size_t dstBandBytes = static_cast<size_t>(band.rows) * outputRowBytes;
            context.upload(setup.input.pixels + static_cast<size_t>(band.first) * setup.upw, srcBandBytes);
            context.allocate(1, srcBandBytes);
            context.sizeUniform("sourceSize", setup.upw, setup.uph);
            context.sizeUniform("destinationSize", setup.upw, setup.uph);
            context.dispatch(0, 1, srcRows * setup.upw, band.first, band.first, 0, 2, 0);
            context.allocate(2, dstBandBytes);
            context.sizeUniform("sourceSize", setup.upw, setup.uph);
            context.sizeUniform("destinationSize", setup.width, setup.height);
            context.dispatch(1, 2, static_cast<size_t>(band.rows) * setup.width, band.first, row, 0, 4, 0);
            context.read(result.pixels.data() + static_cast<size_t>(row) * setup.width, dstBandBytes);
            row += band.rows;
        }
        if (setup.useDcp && context.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            return false;
        }
    } else {
        context.bands(setup.input, setup.width, setup.height, preview ? 3 : 2, &result, 0, areaShrink);
        if (setup.useDcp && context.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            return false;
        }
    }
    output = std::move(result);
    lastReport.tier = cache ? GpuExecutionTier::Resident : GpuExecutionTier::Banded;
    if (!cache) {
        lastReport.bandRows = setup.plannedBandRows;
        lastReport.haloRows = setup.plannedHaloRows;
    }
    return true;
}

}
