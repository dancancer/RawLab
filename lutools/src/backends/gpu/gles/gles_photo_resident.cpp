#include "backends/gpu/gles/gles_photo_internal.h"

namespace sony2fuji::gles_photo_detail {
namespace {

uint64_t computeResidentAtmoKey(const PhotoRenderSetup& setup) noexcept {
    if (setup.sourceFingerprint == 0u || (!setup.dehazeActive && !setup.clarityActive && !setup.textureActive)) {
        return 0u;
    }
    const auto& params = setup.params;
    uint64_t key = 14695981039346656037ull;
    key = fnvHashVal(key, setup.sourceFingerprint);
    key = fnvHashVal(key, setup.upw);
    key = fnvHashVal(key, setup.uph);
    key = fnvHashVal(key, setup.diagSrcW);
    key = fnvHashVal(key, setup.diagSrcH);
    key = fnvHashVal(key, params.processingVersion);
    key = fnvHashVal(key, setup.toSrgb);
    key = fnvHashVal(key, setup.exposure);
    key = fnvHashVal(key, params.relativeWB);
    key = fnvHashVal(key, params.displayInput);
    key = fnvHashVal(key, params.calibration);
    key = fnvHashVal(key, params.basicV3);
    key = fnvHashVal(fnvHashVal(key, params.basicTone), params.basicToneGuideQuantiles.hash());
    key = fnvHashVal(key, params.defringe);
    key = fnvHashVal(key, hashLocalMaskStackPreLook(params.localMasks, usesBasicV5Controls(params.processingVersion)));
    key = fnvHashVal(key, fnvHashSpotHeal(params.spotHeal));
    key = fnvHashVal(key, params.roiMap);
    key = fnvHashVal(key, setup.csUbo);
    key = fnvHashVal(key, params.lutStrength);
    const uintptr_t lutPtr = reinterpret_cast<uintptr_t>(params.lut.get());
    const uintptr_t dcpPtr = reinterpret_cast<uintptr_t>(params.dcp.get());
    key = fnvHashVal(key, lutPtr);
    key = fnvHashVal(key, dcpPtr);
    key = fnvHashVal(key, params.analog.diffusionEnabled);
    key = fnvHashVal(key, params.analog.filmEnabled);
    key = fnvHashVal(key, setup.targetGamut);
    if (setup.analogActive) {
        key = fnvHashVal(key, params.exifFocal35mm);
        for (unsigned char ch : params.analog.diffusionJson) key = fnvHashVal(key, ch);
        for (unsigned char ch : params.analog.filmJson) key = fnvHashVal(key, ch);
    }
    return key;
}

void restorePhotoProgramState(GlesPhotoContext& context) {
    glUseProgram(context.program);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, context.curveUbo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 2, context.colorScienceUbo);
}

void applyDehazeResident(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                         uint64_t dehazeKey, bool syncHostAtmo, int& cur, uint32_t curW, uint32_t curH) {
    const auto& params = setup.params;
    const auto tgtGamut = static_cast<TargetGamut>(setup.targetGamut);
    SpatialGpuParams spDehaze{};
    spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
    spDehaze.strength = params.atmosphere.dehaze;
    fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
    GLuint dehazeFieldBuf = 0u;
    if (params.precomputedDehaze && !params.precomputedDehaze->slope.empty()) {
        std::vector<float> dehazeData;
        packDehazeAnalysisBuffer(*params.precomputedDehaze, dehazeData, spDehaze);
        if (params.atmosphere.dehaze != 0.0f) {
            fillSpatialDehazeV5Params(params.atmosphere.dehaze, tgtGamut, spDehaze);
            const int dst = nextPingPongSlot(cur);
            context.runSpatialResident(cur, dst, curW, curH, spDehaze, &dehazeData);
            cur = dst;
        } else if (setup.maskDehazeV5Active) {
            context.uploadField(&dehazeData);
        }
        dehazeFieldBuf = context.buffers[3];
    } else {
        context.runDehazeGpu(cur, curW, curH, setup.diagSrcW, setup.diagSrcH, params.processingVersion,
                             setup.targetGamut, dehazeKey, params.dehazeCache, syncHostAtmo, spDehaze, dehazeFieldBuf);
        if (params.atmosphere.dehaze != 0.0f) {
            fillSpatialDehazeV5Params(params.atmosphere.dehaze, tgtGamut, spDehaze);
            const int dst = nextPingPongSlot(cur);
            context.runSpatialResidentWithBuffer(cur, dst, curW, curH, spDehaze, dehazeFieldBuf);
            cur = dst;
        }
    }
    if (setup.maskDehazeV5Active) {
        LocalMaskDehazeV5GpuContext dzCtx{spDehaze.flags[1], spDehaze.flags[2], tgtGamut,
            RGB(spDehaze.airlight[0], spDehaze.airlight[1], spDehaze.airlight[2]), spDehaze.airlight[3] < 0.0f,
            LocalMaskPostLookV5Kind::Dehaze, setup.preLookWeightBuf != 0u, false};
        context.runLocalMasksResident(cur, curW, curH, params, nullptr, dehazeFieldBuf, &dzCtx, nullptr, setup.preLookWeightBuf);
    }
}

void runToneAndContrastMasksResident(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                                     int& cur, uint32_t curW, uint32_t curH) {
    const auto& params = setup.params;
    restorePhotoProgramState(context);
    context.setAuxAndDcp(setup.effectiveParams, false);
    if (!setup.maskContrastV5Active) {
        int dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 3);
        cur = dst;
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
        int dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 3);
        cur = dst;
    }
    const auto cCtx = LocalMaskDehazeV5GpuContext::makeContrast(
        static_cast<TargetGamut>(setup.targetGamut), setup.preLookWeightBuf != 0u, false);
    context.runLocalMasksResident(cur, curW, curH, params, nullptr, 0u, &cCtx, nullptr, setup.preLookWeightBuf);
    if (hasPost) {
        restorePhotoProgramState(context);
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
        int dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 3);
        cur = dst;
    }
    restoreToneUniforms();
}

void runResidentSpotHeal(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                         int& cur, uint32_t curW, uint32_t curH) {
    const auto& params = setup.params;
    if (!params.spotHeal.active()) return;
    std::vector<ResolvedSpotHealItem> localResolved;
    const std::vector<ResolvedSpotHealItem>* resolvedPtr = params.resolvedSpotHeal.get();
    if (!resolvedPtr || resolvedPtr->size() != params.spotHeal.items.size()) {
        bool needGuide = false;
        for (const auto& item : params.spotHeal.items) {
            if (item.active() && item.sourceMode == SpotHealSourceMode::Auto) {
                needGuide = true;
                break;
            }
        }
        ImageData linearGuide;
        if (needGuide && setup.input.pixels != nullptr && setup.input.width > 0 && setup.input.height > 0) {
            const int longest = std::max(setup.input.width, setup.input.height);
            const float gs = (longest > 512) ? (512.0f / static_cast<float>(longest)) : 1.0f;
            const uint32_t gw = std::max(1u, static_cast<uint32_t>(std::lround(setup.input.width * gs)));
            const uint32_t gh = std::max(1u, static_cast<uint32_t>(std::lround(setup.input.height * gs)));
            linearGuide = downsampleSpotHealGuide(setup.input.pixels, setup.input.width, setup.input.height, gw, gh);
            const RGB expWB(setup.exposure * params.relativeWB.r,
                setup.exposure * params.relativeWB.g, setup.exposure * params.relativeWB.b);
            for (auto& px : linearGuide.pixels) {
                RGB q = ColorConverter::applyMatrix(px, setup.toSrgb);
                px = RGB(q.r * expWB.r, q.g * expWB.g, q.b * expWB.b);
            }
        }
        resolveSpotHealSources(linearGuide, params.spotHeal, params.roiMap, localResolved);
        resolvedPtr = &localResolved;
    }
    const auto packedSpot = packSpotHealGpuDescriptor(
        curW, curH, params.roiMap, params.spotHeal, *resolvedPtr, params.spotHealAuxPatches.get(),
        usesSceneGamutCompression(params.processingVersion));
    if (!packedSpot.valid || packedSpot.items.empty()) return;

    context.ensureSpotHealProgram();
    const size_t descBytes = packedSpot.descWords.size() * sizeof(uint32_t);
    const size_t auxBytes = std::max<size_t>(sizeof(float), packedSpot.auxPixels.size() * sizeof(float));
    if (context.spotHealCacheKey != packedSpot.hash ||
        context.spotHealCapacities[0] < descBytes ||
        context.spotHealCapacities[1] < auxBytes) {
        context.allocateSpotHealBuf(0, descBytes);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(descBytes), packedSpot.descWords.data());
        context.allocateSpotHealBuf(1, auxBytes);
        if (!packedSpot.auxPixels.empty()) {
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                static_cast<GLsizeiptr>(packedSpot.auxPixels.size() * sizeof(float)), packedSpot.auxPixels.data());
        } else {
            const float dummyZero = 0.0f;
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(float), &dummyZero);
        }
        context.spotHealCacheKey = packedSpot.hash;
    }
    const size_t fullCount = static_cast<size_t>(curW) * curH;
    if (packedSpot.items.size() == 1u) {
        const auto& gi = packedSpot.items[0];
        const int dst = nextPingPongSlot(cur);
        context.dispatchSpotHeal(3u, 0u, curW, curH, gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1, cur, dst, fullCount);
        cur = dst;
        return;
    }
    const int initDst = nextPingPongSlot(cur);
    context.dispatchSpotHeal(0u, 0u, curW, curH, 0u, 0u, curW, curH, cur, initDst, fullCount);
    for (size_t k = 0; k < packedSpot.items.size(); ++k) {
        const auto& gi = packedSpot.items[k];
        const size_t bboxCount = static_cast<size_t>(gi.bboxX1 - gi.bboxX0) * static_cast<size_t>(gi.bboxY1 - gi.bboxY0);
        const int dst = nextPingPongSlot(cur);
        context.dispatchSpotHeal(2u, static_cast<uint32_t>(k), curW, curH,
            gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1, cur, dst, bboxCount);
        cur = dst;
        if (k + 1u < packedSpot.items.size()) {
            const int syncDst = nextPingPongSlot(cur);
            context.dispatchSpotHeal(1u, 0u, curW, curH,
                gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1, cur, syncDst, bboxCount);
        }
    }
}

void runResidentCalibrationAndBasicTone(GlesPhotoContext& context, PhotoRenderSetup& setup,
                                        int& cur, uint32_t curW, uint32_t curH) {
    static const ColorConverter::Matrix3x3 idMat{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
    const auto& params = setup.params;
    glUseProgram(context.program);
    context.matrixUniform("toSrgb", idMat);
    glUniform3f(context.uniform("exposureWB"), 1.0f, 1.0f, 1.0f);

    const bool deferGpuBasicField = glesDeferGpuBasicField(setup);
    if (params.basicToneGpuAfterCalibration) {
        if ((setup.csUbo.csFlags[0] & 1u) != 0u) {
            glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &setup.csUbo);
            glUniform1i(context.uniform("basicToneActive"), 0);
            const int dst = nextPingPongSlot(cur);
            context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 1);
            cur = dst;
        }
        if (setup.useGpuBasicField && deferGpuBasicField) {
            context.computeBasicToneFieldGpu(params, cur, curW, curH, idMat, 0u,
                                             setup.gpuFieldW, setup.gpuFieldH, false);
            glUseProgram(context.program);
            context.setAuxFromGpuBasicField(params, setup.useDcp, setup.gpuFieldW, setup.gpuFieldH);
            setup.bt = params.basicV3 && params.basicTone.active();
        }
        ColorScienceGpuParams csNoCalib = setup.csUbo;
        csNoCalib.csFlags[0] = 0u;
        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csNoCalib);
    } else {
        if (setup.useGpuBasicField && deferGpuBasicField) {
            context.computeBasicToneFieldGpu(params, cur, curW, curH, idMat, 0u,
                                             setup.gpuFieldW, setup.gpuFieldH, false);
            glUseProgram(context.program);
            context.setAuxFromGpuBasicField(params, setup.useDcp, setup.gpuFieldW, setup.gpuFieldH);
            setup.bt = params.basicV3 && params.basicTone.active();
        }
        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &setup.csUbo);
    }

    glUniform1i(context.uniform("basicToneActive"), setup.bt ? 1 : 0);
    glUniform2ui(context.uniform("basicFieldSize"), setup.gpuFieldW, setup.gpuFieldH);
    glUniform4f(context.uniform("basicTone"),
        setup.bt ? std::clamp(params.basicTone.highlights, -1.0f, 1.0f) : 0.0f,
        setup.bt ? std::clamp(params.basicTone.shadows, -1.0f, 1.0f) : 0.0f,
        setup.roiRect[0], setup.roiRect[1]);
}

bool runResidentPreLookPostStages(GlesPhotoContext& context, PhotoRenderSetup& setup,
                                  uint64_t dehazeKey, bool syncHostAtmo, uint32_t analogPurpose,
                                  int& cur, uint32_t curW, uint32_t curH, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    int dst = nextPingPongSlot(cur);
    context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 1);
    cur = dst;
    if (setup.analogActive && params.analog.diffusionEnabled) {
        ScopedGlTexture linearTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
        context.copySsboToAnalogTexture(cur, linearTex.id, curW, curH);
        checkProcessingCancellation();
        const auto st = runAnalogDiffusionGles(
            linearTex.id, static_cast<int>(curW), static_cast<int>(curH), setup.diagSrcW, setup.diagSrcH,
            params.roiMap, params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
        if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog diffusion failed", outcome)) return false;
        context.copyAnalogTextureToSsbo(linearTex.id, cur, curW, curH);
        linearTex.reset();
        restorePhotoProgramState(context);
    }
    if (setup.defringeActive) {
        SpatialGpuParams spDefringe{};
        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
        fillSpatialDefringeParams(params.defringe, spDefringe);
        dst = nextPingPongSlot(cur);
        context.runSpatialResident(cur, dst, curW, curH, spDefringe, nullptr);
        cur = dst;
    }
    if (localMasksHavePreLookWork(params.processingVersion, params.localMasks)) {
        LocalMaskBasicV5GpuContext lmBasicCtx{};
        const LocalMaskBasicV5GpuContext* lmBasicCtxPtr = nullptr;
        GLuint lmFieldBuf = 0u;
        if (localMasksNeedBasicV5Field(params.processingVersion, params.localMasks)) {
            lmBasicCtx.fieldWidth = setup.gpuFieldW;
            lmBasicCtx.fieldHeight = setup.gpuFieldH;
            lmBasicCtx.quantiles = setup.resolvedBasicQuantiles;
            lmBasicCtx.displayInput = params.displayInput;
            if (lmBasicCtx.hasField()) {
                lmBasicCtxPtr = &lmBasicCtx;
                if (setup.useGpuBasicField) {
                    lmFieldBuf = context.workBuffers[0];
                } else {
                    if (setup.defringeActive) context.setAuxAndDcp(setup.effectiveParams, false);
                    lmFieldBuf = context.buffers[3];
                }
            }
        }
        context.runLocalMasksResident(cur, curW, curH, params, lmBasicCtxPtr, lmFieldBuf, nullptr,
            setup.postLookMaskReadsColor ? &setup.preLookWeightBuf : nullptr, 0u);
    }
    if (setup.analogActive && params.analog.filmEnabled) {
        {
            ScopedGlTexture linearTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
            context.copySsboToAnalogTexture(cur, linearTex.id, curW, curH);
            ScopedGlTexture displayTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
            checkProcessingCancellation();
            const auto st = runAnalogFilmGles(
                linearTex.id, displayTex.id, static_cast<int>(curW), static_cast<int>(curH),
                setup.diagSrcW, setup.diagSrcH, params.roiMap, params.analog, params.displayInput,
                analogPurpose, 0u);
            if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog film emulation failed", outcome)) return false;
            dst = nextPingPongSlot(cur);
            context.copyAnalogTextureToSsbo(displayTex.id, dst, curW, curH);
            cur = dst;
        }
        restorePhotoProgramState(context);
        if (setup.targetGamut != 0u) {
            dst = nextPingPongSlot(cur);
            context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 6);
            cur = dst;
        }
        if (setup.dehazeActive) applyDehazeResident(context, setup, dehazeKey, syncHostAtmo, cur, curW, curH);
        runToneAndContrastMasksResident(context, setup, cur, curW, curH);
        return true;
    }
    restorePhotoProgramState(context);
    context.setLut(setup.useLut ? params.lut : nullptr);
    if (setup.useGpuBasicField) context.setAuxFromGpuBasicField(params, setup.useDcp, setup.gpuFieldW, setup.gpuFieldH);
    else context.setAuxAndDcp(setup.effectiveParams, setup.useDcp);
    if (setup.dehazeActive || localMasksNeedBasicV5PostLook(params.processingVersion, params.localMasks)) {
        dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 2);
        cur = dst;
        if (setup.useDcp && context.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            return false;
        }
        if (setup.dehazeActive) applyDehazeResident(context, setup, dehazeKey, syncHostAtmo, cur, curW, curH);
        runToneAndContrastMasksResident(context, setup, cur, curW, curH);
    } else {
        dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 5);
        cur = dst;
        if (setup.useDcp && context.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            return false;
        }
    }
    return true;
}

bool runResidentPreLookPipeline(GlesPhotoContext& context, PhotoRenderSetup& setup,
                                uint64_t dehazeKey, bool syncHostAtmo, uint32_t analogPurpose,
                                int& cur, uint32_t& curW, uint32_t& curH, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    ColorScienceGpuParams csZero = setup.csUbo;
    csZero.csFlags[0] = 0u;
    glUseProgram(context.program);
    glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csZero);
    glUniform1i(context.uniform("basicToneActive"), 0);
    const bool resizeNow = params.intent == RenderIntent::Preview &&
        !setup.nativeFilters && !setup.doGeom && (setup.upw != setup.width || setup.uph != setup.height);
    const uint32_t stage2W = resizeNow ? setup.width : setup.upw;
    const uint32_t stage2H = resizeNow ? setup.height : setup.uph;
    const int stage2Kind = resizeNow ? 3 : 2;
    int dst = nextPingPongSlot(cur);
    context.runPhotoResident(cur, dst, setup.upw, setup.uph, stage2W, stage2H, stage2Kind, 1);
    cur = dst;
    curW = stage2W;
    curH = stage2H;

    runResidentSpotHeal(context, setup, cur, curW, curH);
    runResidentCalibrationAndBasicTone(context, setup, cur, curW, curH);

    if (setup.analogActive || setup.defringeActive || localMasksHavePreLookWork(params.processingVersion, params.localMasks) ||
        setup.postLookMaskReadsColor) {
        return runResidentPreLookPostStages(context, setup, dehazeKey, syncHostAtmo, analogPurpose,
                                            cur, curW, curH, outcome);
    }
    if (setup.dehazeActive || localMasksNeedBasicV5PostLook(params.processingVersion, params.localMasks)) {
        dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 4);
        cur = dst;
        if (setup.useDcp && context.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            return false;
        }
        if (setup.dehazeActive) applyDehazeResident(context, setup, dehazeKey, syncHostAtmo, cur, curW, curH);
        runToneAndContrastMasksResident(context, setup, cur, curW, curH);
        return true;
    }
    dst = nextPingPongSlot(cur);
    context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 0);
    cur = dst;
    if (setup.useDcp && context.hasDcpInvalid()) {
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
        return false;
    }
    return true;
}

bool runResidentAnalogPipeline(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                               uint64_t dehazeKey, bool syncHostAtmo, uint32_t analogPurpose,
                               int& cur, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    const uint32_t upw = setup.upw;
    const uint32_t uph = setup.uph;
    int dst = nextPingPongSlot(cur);
    context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 1);
    cur = dst;
    {
        ScopedGlTexture linearTex(context.createAnalogTexture(setup.pw, setup.ph));
        context.copySsboToAnalogTexture(cur, linearTex.id, upw, uph);
        if (params.analog.diffusionEnabled) {
            checkProcessingCancellation();
            const auto st = runAnalogDiffusionGles(
                linearTex.id, setup.pw, setup.ph, setup.diagSrcW, setup.diagSrcH, params.roiMap,
                params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
            if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog diffusion failed", outcome)) return false;
            if (setup.defringeActive || !params.analog.filmEnabled) {
                context.copyAnalogTextureToSsbo(linearTex.id, cur, upw, uph);
            }
        }
        if (setup.defringeActive) {
            SpatialGpuParams spDefringe{};
            spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
            fillSpatialDefringeParams(params.defringe, spDefringe);
            dst = nextPingPongSlot(cur);
            context.runSpatialResident(cur, dst, upw, uph, spDefringe, nullptr);
            cur = dst;
            if (params.analog.filmEnabled) {
                context.copySsboToAnalogTexture(cur, linearTex.id, upw, uph);
            }
        }
        if (params.analog.filmEnabled) {
            ScopedGlTexture displayTex(context.createAnalogTexture(setup.pw, setup.ph));
            checkProcessingCancellation();
            const auto st = runAnalogFilmGles(
                linearTex.id, displayTex.id, setup.pw, setup.ph, setup.diagSrcW, setup.diagSrcH,
                params.roiMap, params.analog, params.displayInput, analogPurpose, 0u);
            if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog film emulation failed", outcome)) return false;
            dst = nextPingPongSlot(cur);
            context.copyAnalogTextureToSsbo(displayTex.id, dst, upw, uph);
            cur = dst;
            if (setup.targetGamut != 0u) {
                restorePhotoProgramState(context);
                dst = nextPingPongSlot(cur);
                context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 6);
                cur = dst;
            }
        } else {
            linearTex.reset();
            restorePhotoProgramState(context);
            context.setLut(setup.useLut ? params.lut : nullptr);
            if (setup.useGpuBasicField) context.setAuxFromGpuBasicField(params, setup.useDcp, setup.gpuFieldW, setup.gpuFieldH);
            else context.setAuxAndDcp(setup.effectiveParams, setup.useDcp);
            dst = nextPingPongSlot(cur);
            context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 2);
            cur = dst;
            if (setup.useDcp && context.hasDcpInvalid()) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                return false;
            }
        }
    }
    if (setup.dehazeActive) applyDehazeResident(context, setup, dehazeKey, syncHostAtmo, cur, upw, uph);
    restorePhotoProgramState(context);
    context.setAuxAndDcp(setup.effectiveParams, false);
    dst = nextPingPongSlot(cur);
    context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 3);
    cur = dst;
    return true;
}

bool runResidentStandardLookPipeline(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                                     uint64_t dehazeKey, bool syncHostAtmo,
                                     int& cur, uint32_t& curW, uint32_t& curH, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    const uint32_t upw = setup.upw;
    const uint32_t uph = setup.uph;
    if (setup.defringeActive) {
        int dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 1);
        cur = dst;
        SpatialGpuParams spDefringe{};
        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
        fillSpatialDefringeParams(params.defringe, spDefringe);
        dst = nextPingPongSlot(cur);
        context.runSpatialResident(cur, dst, upw, uph, spDefringe, nullptr);
        cur = dst;
        if (setup.useGpuBasicField) context.setAuxFromGpuBasicField(params, setup.useDcp, setup.gpuFieldW, setup.gpuFieldH);
        else context.setAuxAndDcp(setup.effectiveParams, setup.useDcp);
        if (setup.dehazeActive) {
            dst = nextPingPongSlot(cur);
            context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 2);
            cur = dst;
            if (setup.useDcp && context.hasDcpInvalid()) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                return false;
            }
            applyDehazeResident(context, setup, dehazeKey, syncHostAtmo, cur, upw, uph);
            context.setAuxAndDcp(setup.effectiveParams, false);
            dst = nextPingPongSlot(cur);
            context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 3);
            cur = dst;
        } else {
            dst = nextPingPongSlot(cur);
            context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 5);
            cur = dst;
            if (setup.useDcp && context.hasDcpInvalid()) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                return false;
            }
        }
        return true;
    }
    if (setup.dehazeActive) {
        int dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 4);
        cur = dst;
        if (setup.useDcp && context.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            return false;
        }
        applyDehazeResident(context, setup, dehazeKey, syncHostAtmo, cur, upw, uph);
        context.setAuxAndDcp(setup.effectiveParams, false);
        dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 3);
        cur = dst;
        return true;
    }
    if (!setup.nativeFilters && !setup.doGeom && !setup.hasPreLook &&
        !(usesBasicV5Controls(params.processingVersion) && params.intent != RenderIntent::Preview &&
          (setup.width < upw || setup.height < uph))) {
        const int dst = nextPingPongSlot(cur);
        const int st = (params.intent == RenderIntent::Preview) ? 3 : 2;
        context.runPhotoResident(cur, dst, upw, uph, setup.width, setup.height, st, 0);
        cur = dst;
        curW = setup.width;
        curH = setup.height;
    } else {
        const int dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 0);
        cur = dst;
    }
    if (setup.useDcp && context.hasDcpInvalid()) {
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
        return false;
    }
    return true;
}

bool runResidentPostFilters(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                            uint64_t dehazeKey, bool syncHostAtmo,
                            int& cur, uint32_t& curW, uint32_t& curH,
                            bool& usedFilterProgram, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    if (params.chromaDenoise != 0) {
        const int dst = nextPingPongSlot(cur);
        const bool allowUnboundedChroma =
            usesSceneGamutCompression(params.processingVersion) || (setup.targetGamut != 0u);
        context.runChromaDenoiseGpu(cur, dst, curW, curH, params.chromaDenoise, setup.targetGamut, allowUnboundedChroma);
        cur = dst;
    }
    if (params.noiseReduction > 0) {
        const int dst = nextPingPongSlot(cur);
        context.runDetailResident(cur, dst, curW, curH, 0u, params.noiseReduction);
        cur = dst;
        usedFilterProgram = true;
    }
    uint64_t clarityKey = 0u;
    if (dehazeKey != 0u && (setup.clarityActive || (setup.textureActive && usesBasicV5Controls(params.processingVersion)))) {
        clarityKey = fnvHashVal(dehazeKey, params.atmosphere.dehaze);
        if (!mixPrecomputedDehazeKey(clarityKey, params.precomputedDehaze.get())) clarityKey = 0u;
    }
    if (clarityKey != 0u) {
        clarityKey = fnvHashVal(clarityKey, hashLocalMaskStackBeforeClarityV5(params.localMasks, usesBasicV5Controls(params.processingVersion)));
        clarityKey = fnvHashVal(fnvHashVal(fnvHashVal(clarityKey, params.chromaDenoise), params.noiseReduction), params.contrast);
        clarityKey = fnvHashVal(fnvHashVal(fnvHashVal(clarityKey, params.saturation), params.highlights), params.shadows);
        clarityKey = fnvHashVal(fnvHashVal(fnvHashVal(clarityKey, params.toneCurve), params.curveApplyToLuminosity), params.toneControls);
        clarityKey = fnvHashVal(fnvHashVal(fnvHashVal(clarityKey, params.hsl), params.colorGrading), params.calibration);
        clarityKey = fnvHashVal(fnvHashVal(fnvHashVal(clarityKey, params.bw.hash()), params.pointColor.hash()), params.selectiveColor.hash());
        clarityKey = fnvHashVal(clarityKey, params.parametricCurve);
        const auto customCurveParams = toneCurveGpuParameters(params.customCurve);
        clarityKey = fnvHashVal(clarityKey, customCurveParams);
        for (const auto& cc : params.channelCurves) {
            const auto ccParams = toneCurveGpuParameters(cc);
            clarityKey = fnvHashVal(clarityKey, ccParams);
        }
    }
    if (setup.clarityActive) {
        if (usesBasicV5Controls(params.processingVersion)) {
            context.runClarityV5Resident(cur, curW, curH, setup.diagSrcW, setup.diagSrcH, params,
                setup.targetGamut, clarityKey, setup.maskClarityV5Active, syncHostAtmo, setup.preLookWeightBuf);
        } else {
            SpatialGpuParams spClarity{};
            spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
            spClarity.strength = params.atmosphere.clarity;
            fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
            if (params.precomputedClarity && !params.precomputedClarity->empty()) {
                std::vector<float> clarityData;
                packClarityFieldBuffer(*params.precomputedClarity, clarityData, spClarity);
                const int dst = nextPingPongSlot(cur);
                context.runSpatialResident(cur, dst, curW, curH, spClarity, &clarityData);
                cur = dst;
            } else {
                GLuint clarityFieldBuf = 0u;
                context.runClarityGpu(cur, curW, curH, setup.diagSrcW, setup.diagSrcH, params.processingVersion,
                    setup.targetGamut, clarityKey, params.clarityCache, syncHostAtmo, spClarity, clarityFieldBuf);
                const int dst = nextPingPongSlot(cur);
                context.runSpatialResidentWithBuffer(cur, dst, curW, curH, spClarity, clarityFieldBuf);
                cur = dst;
            }
        }
    }
    if (setup.textureActive) {
        if (usesBasicV5Controls(params.processingVersion)) {
            uint64_t texKey = clarityKey != 0u ? fnvHashVal(fnvHashVal(clarityKey, params.atmosphere.clarity),
                hashLocalMaskStackBeforeTextureV5(params.localMasks, true)) : 0u;
            if (texKey != 0u && (!mixPrecomputedClarityKey(texKey, params.precomputedClarity.get()) ||
                !mixPrecomputedClarityKey(texKey, params.precomputedMaskClarity.get()))) texKey = 0u;
            context.runTextureV5Resident(cur, curW, curH, params, setup.targetGamut, texKey,
                setup.maskTextureV5Active, setup.preLookWeightBuf);
        } else {
            const auto [texDiagW, texDiagH] = resolveTextureSourceSize(static_cast<int>(curW), static_cast<int>(curH), params.roiMap);
            const float texSigma = textureBlurSigma(texDiagW, texDiagH);
            const int dst = nextPingPongSlot(cur);
            context.runTextureResident(cur, dst, curW, curH, texSigma, params.atmosphere.texture);
            cur = dst;
        }
    }
    const bool unboundedTail = usesSceneGamutCompression(params.processingVersion);
    if (params.filmOptics.active()) {
        const int dst = nextPingPongSlot(cur);
        if (context.runFilmOpticsResident(cur, dst, curW, curH, params.filmOptics,
                                          params.precomputedFilmOptics.get(), params.roiMap, unboundedTail)) {
            cur = dst;
            usedFilterProgram = true;
        }
    }
    if (setup.sharpenV2Active) {
        const int dst = nextPingPongSlot(cur);
        context.runSharpenV2Resident(cur, dst, curW, curH, params.sharpening, params.sharpenV2, unboundedTail);
        cur = dst;
    } else if (params.sharpening > 0) {
        const int dst = nextPingPongSlot(cur);
        context.runDetailResident(cur, dst, curW, curH, 1u, params.sharpening, unboundedTail);
        cur = dst;
        usedFilterProgram = true;
    }
    if (params.effects.active()) {
        const int dst = nextPingPongSlot(cur);
        context.runPhotoEffectsResident(cur, dst, curW, curH, params.effects, params.roiMap, unboundedTail);
        cur = dst;
        usedFilterProgram = true;
    }
    if (setup.doGeom) {
        const int dst = nextPingPongSlot(cur);
        uint32_t gW = 0u, gH = 0u;
        context.runGeometryResident(cur, dst, curW, curH, params.geometry, gW, gH);
        cur = dst;
        curW = gW;
        curH = gH;
        outcome.appliedGeometry = true;
    } else if (params.applyGeometryOnGpu) {
        outcome.appliedGeometry = true;
    }
    return true;
}

bool runResidentOutputReadback(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                               int cur, uint32_t curW, uint32_t curH,
                               bool usedFilterProgram, ImageData& output, GpuRenderOutcome& outcome) {
    const auto& params = setup.params;
    const bool unboundedTail = usesSceneGamutCompression(params.processingVersion);
    if (setup.width != curW || setup.height != curH) {
        const int dst = nextPingPongSlot(cur);
        context.runPhotoResident(cur, dst, curW, curH, setup.width, setup.height, 4, 0);
        cur = dst;
    }
    if (setup.doOutSharpen) {
        const int dst = nextPingPongSlot(cur);
        context.runOutputSharpenResident(cur, dst, setup.width, setup.height, params.outputSharpening,
                                         unboundedTail, setup.targetGamut);
        cur = dst;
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
        ImageData result(static_cast<int>(setup.width), static_cast<int>(setup.height));
        context.readBuffer(cur, result.pixels.data(), setup.dstBytes);
        if (usedFilterProgram) {
            for (const auto& px : result.pixels) {
                if (!std::isfinite(px.r) || !std::isfinite(px.g) || !std::isfinite(px.b)) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError,
                        "GPU filter produced non-finite output"};
                    return false;
                }
            }
        }
        output = std::move(result);
    }
    return true;
}

}

bool executeResidentPipeline(GlesPhotoContext& context, PhotoRenderSetup& setup,
                             ImageData& output, GpuRenderOutcome& outcome,
                             GpuExecutionReport& lastReport) {
    int cur = 1;
    uint32_t curW = setup.upw;
    uint32_t curH = setup.uph;
    const bool syncHostAtmo = (setup.params.intent != RenderIntent::Preview);
    const uint64_t dehazeKey = computeResidentAtmoKey(setup);
    const uint32_t analogPurpose = (setup.params.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;

    struct PreLookWeightGuard {
        PhotoRenderSetup& s;
        ~PreLookWeightGuard() noexcept { if (s.preLookWeightBuf != 0u) { glDeleteBuffers(1, &s.preLookWeightBuf); s.preLookWeightBuf = 0u; } }
    } weightGuard{setup};
    bool ok = false;
    if (setup.hasPreLook) {
        ok = runResidentPreLookPipeline(context, setup, dehazeKey, syncHostAtmo, analogPurpose,
                                        cur, curW, curH, outcome);
    } else if (setup.analogActive) {
        ok = runResidentAnalogPipeline(context, setup, dehazeKey, syncHostAtmo, analogPurpose, cur, outcome);
    } else {
        ok = runResidentStandardLookPipeline(context, setup, dehazeKey, syncHostAtmo, cur, curW, curH, outcome);
    }
    if (!ok) return false;

    bool usedFilterProgram = false;
    if (!runResidentPostFilters(context, setup, dehazeKey, syncHostAtmo, cur, curW, curH, usedFilterProgram, outcome)) {
        return false;
    }
    if (!runResidentOutputReadback(context, setup, cur, curW, curH, usedFilterProgram, output, outcome)) {
        return false;
    }
    context.lastResident = true;
    lastReport.tier = GpuExecutionTier::Resident;
    lastReport.workWidth = curW;
    lastReport.workHeight = curH;
    lastReport.bandRows = 0;
    lastReport.haloRows = 0;
    return true;
}

}
