#include "backends/gpu/d3d11/d3d11_photo_internal.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/photo_bands.h"
#include "domain/effects/chroma_denoise.h"
#include "domain/effects/photo_defringe.h"
#include "domain/recipe/analog_internal.h"

#include <utility>
#include <vector>

namespace sony2fuji {

namespace {

bool failFilterOutcome(GpuRenderOutcome& outcome, const char* fallbackMessage, ErrorCode err = ErrorCode::ProcessingError) {
    const auto filterOutcome = lastGpuFilterOutcome();
    if (err == ErrorCode::OutOfMemory || filterOutcome.failure == GpuFailureKind::OutOfMemory) {
        outcome = {GpuFailureKind::OutOfMemory,
            filterOutcome.fault == GpuBackendFault::VramBudget
                ? GpuBackendFault::VramBudget : GpuBackendFault::FilterError,
            filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
    } else if (err == ErrorCode::Unsupported || filterOutcome.failure == GpuFailureKind::Unsupported) {
        outcome = {GpuFailureKind::Unsupported,
            filterOutcome.fault != GpuBackendFault::None ? filterOutcome.fault : GpuBackendFault::FilterError,
            filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
    } else {
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError,
            filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
    }
    OutputDebugStringA(outcome.message.c_str());
    return false;
}

bool mapAnalogBandedError(RenderStatus st, const char* stageName, GpuRenderOutcome& outcome) {
    if (st == RenderStatus::Ok) return true;
    if (st == RenderStatus::Cancelled) {
        outcome = {GpuFailureKind::Cancelled, GpuBackendFault::None, "Cancelled"};
        return false;
    }
    if (st == RenderStatus::LicenseRequired) {
        outcome = {GpuFailureKind::LicenseRequired, GpuBackendFault::None, "RawLab Analog license required"};
        return false;
    }
    if (st == RenderStatus::OutOfMemory) {
        outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, stageName};
        return false;
    }
    if (st == RenderStatus::Unsupported) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, stageName};
        return false;
    }
    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError, stageName};
    return false;
}

}

void D3D11PhotoRenderer::Impl::applyDehazeBanded(
    ImageData& img, const RenderParams& params, const PhotoPreparedSetup& setup,
    uint32_t bpw, uint32_t bph, int diagSrcW, int diagSrcH, const LocalMaskSavedWeights* savedWeightsIn) {
    const auto tgtGamut = static_cast<TargetGamut>(setup.targetGamut);
    const bool hasPre = params.precomputedDehaze && !params.precomputedDehaze->slope.empty();
    DehazeAnalysis localDehaze;
    const DehazeAnalysis& dehazeState = hasPre
        ? *params.precomputedDehaze
        : resolveDehazeAnalysis(img, params.dehazeCache, diagSrcW, diagSrcH, params.processingVersion, localDehaze, tgtGamut);
    std::vector<float> dehazeData;
    SpatialGpuParams spDehaze{};
    spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
    spDehaze.strength = params.atmosphere.dehaze;
    packDehazeAnalysisBuffer(dehazeState, dehazeData, spDehaze);
    if (params.atmosphere.dehaze != 0.0f) {
        fillSpatialDehazeV5Params(params.atmosphere.dehaze, tgtGamut, spDehaze);
        fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
        ImageData dehazed(static_cast<int>(bpw), static_cast<int>(bph));
        spatialBands(img, dehazed, spDehaze, 0u, &dehazeData);
        img = std::move(dehazed);
    }
    if (setup.maskDehazeV5Active) {
        uploadSpField(&dehazeData);
        LocalMaskDehazeV5GpuContext dzCtx{static_cast<uint32_t>(dehazeState.width),
            static_cast<uint32_t>(dehazeState.height), tgtGamut, dehazeState.airlight, false,
            LocalMaskPostLookV5Kind::Dehaze, savedWeightsIn && !savedWeightsIn->empty(), true};
        runLocalMasksBanded(img, bpw, bph, params, nullptr, &dzCtx, &spField, nullptr, savedWeightsIn);
    }
}

bool D3D11PhotoRenderer::Impl::runBandedPostLookTail(
    ImageData& native, const RenderParams& params, const PhotoPreparedSetup& setup,
    uint32_t bpw, uint32_t bph, uint32_t bandOutW, uint32_t bandOutH,
    int diagSrcW, int diagSrcH, GpuRenderOutcome& outcome,
    const LocalMaskSavedWeights* savedWeightsIn) {
    if (params.chromaDenoise != 0) {
        lastGpuFilterOutcome() = {};
        const bool allowUnboundedChroma =
            usesSceneGamutCompression(params.processingVersion) || (setup.targetGamut != 0u);
        const auto chromaErr = applyChromaDenoiseWorking(
            native, params.chromaDenoise, nullptr, GpuMode::Force, params.exportColorSpace, allowUnboundedChroma);
        if (chromaErr != ErrorCode::Success) {
            return failFilterOutcome(outcome, "D3D11 chroma denoise failed", chromaErr);
        }
    }
    if (params.noiseReduction > 0) {
        lastGpuFilterOutcome() = {};
        if (!gpuDetailFilter(native, params.noiseReduction, 0.0f)) {
            return failFilterOutcome(outcome, "D3D11 detail filter failed");
        }
    }
    if (setup.clarityActive) {
        const TargetGamut gamut = static_cast<TargetGamut>(setup.targetGamut);
        const bool hasPre = params.precomputedClarity && !params.precomputedClarity->empty();
        const ClarityField* clarityPtr = nullptr;
        ClarityField localClarity;
        if (hasPre) {
            clarityPtr = params.precomputedClarity.get();
        } else {
            clarityPtr = &resolveClarityField(native, params.clarityCache, diagSrcW, diagSrcH,
                params.processingVersion, localClarity, gamut);
        }
        const ClarityField& clarityState = *clarityPtr;
        std::vector<float> clarityData;
        SpatialGpuParams spClarity{};
        spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
        packClarityFieldBuffer(clarityState, clarityData, spClarity);
        fillSpatialClarityV5Params(params.atmosphere.clarity, gamut, spClarity);
        fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
        if (params.atmosphere.clarity != 0.0f) {
            ImageData clarified(static_cast<int>(bpw), static_cast<int>(bph));
            spatialBands(native, clarified, spClarity, 0u, &clarityData);
            native = std::move(clarified);
        }
        if (setup.maskClarityV5Active) {
            std::vector<float> maskData;
            SpatialGpuParams spMask = spClarity;
            if (params.atmosphere.clarity != 0.0f) {
                const bool hasPreM = params.precomputedMaskClarity && !params.precomputedMaskClarity->empty();
                ClarityField localM;
                const ClarityField& mRef = hasPreM ? *params.precomputedMaskClarity
                    : resolveClarityField(native, params.maskClarityCache, diagSrcW, diagSrcH,
                        params.processingVersion, localM, gamut);
                packClarityFieldBuffer(mRef, maskData, spMask);
            }
            const auto& activeData = maskData.empty() ? clarityData : maskData;
            allocateTyped(maskClarityField, activeData.size(), sizeof(float), true);
            writeBytes(maskClarityField, activeData.data(), activeData.size() * sizeof(float));
            maskClarityGpuKey = 0;
            const LocalMaskDehazeV5GpuContext clCtx = LocalMaskDehazeV5GpuContext::makeClarity(
                spMask.flags[1], spMask.flags[2], gamut, savedWeightsIn != nullptr, savedWeightsIn != nullptr);
            runLocalMasksBanded(native, bpw, bph, params, nullptr, &clCtx, &maskClarityField, nullptr, savedWeightsIn);
        }
    }
    if (setup.textureActive) {
        ImageData textured(static_cast<int>(bpw), static_cast<int>(bph));
        if (usesBasicV5Controls(params.processingVersion)) {
            spatialTextureV5Bands(native, textured, params, setup, savedWeightsIn);
        } else {
            const auto [texDiagW, texDiagH] = resolveTextureSourceSize(
                static_cast<int>(bpw), static_cast<int>(bph), params.roiMap);
            const float texSigma = textureBlurSigma(texDiagW, texDiagH);
            spatialTextureBands(native, textured, texSigma, params.atmosphere.texture);
        }
        native = std::move(textured);
    }
    const bool unboundedTail = usesSceneGamutCompression(params.processingVersion);
    if (params.filmOptics.active()) {
        lastGpuFilterOutcome() = {};
        if (!gpuFilmOptics(native, params.filmOptics, params.precomputedFilmOptics.get(), params.roiMap, unboundedTail)) {
            return failFilterOutcome(outcome, "D3D11 film optics filter failed");
        }
    }
    if (setup.sharpenV2Active) {
        ImageData sharpened(static_cast<int>(bpw), static_cast<int>(bph));
        spatialSharpenV2Bands(native, sharpened, params.sharpening, params.sharpenV2, unboundedTail);
        native = std::move(sharpened);
    } else if (params.sharpening > 0) {
        lastGpuFilterOutcome() = {};
        if (!gpuDetailFilter(native, 0.0f, params.sharpening, unboundedTail)) {
            return failFilterOutcome(outcome, "D3D11 detail filter failed");
        }
    }
    if (params.effects.active()) {
        lastGpuFilterOutcome() = {};
        if (!gpuPhotoEffects(native, params.effects, params.roiMap, unboundedTail)) {
            return failFilterOutcome(outcome, "D3D11 photo effects failed");
        }
    }
    if (bpw != bandOutW || bph != bandOutH) {
        ImageData resizedOut(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
        bands(native, bandOutW, bandOutH, setup.p, 1u, resizedOut);
        native = std::move(resizedOut);
    }
    return true;
}

bool D3D11PhotoRenderer::Impl::runPartialResidentPreLook(
    const GpuSourceSpan& input, const RenderParams& params, const PhotoPreparedSetup& setup,
    int diagSrcW, int diagSrcH, ImageData& preLookLinear, GpuRenderOutcome& outcome,
    LocalMaskSavedWeights* savedWeightsOut) {
    const uint32_t pw = setup.pw, ph = setup.ph;
    const uint32_t stageMode = setup.earlyResize ? 0u : 4u;
    const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
    struct PreLookGuard {
        Impl& impl;
        ~PreLookGuard() noexcept {
            impl.tileSource = {};
            impl.processing[0] = {};
            impl.processing[1] = {};
            impl.localMaskWork0 = {};
            impl.localMaskWork1 = {};
            impl.localMaskAux = {};
            impl.trimDxgi();
        }
    } preLookRelease{*this};

    Parameters pStage2 = setup.p;
    pStage2.basicV3[1] = 0u;
    ColorScienceGpuParams csZero = setup.csParams;
    csZero.csFlags[0] = 0u;
    context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &csZero, 0, 0);
    runStage2BandedInto(input, processing[0], pStage2, stageMode, pw, ph);

    Buffer* cur = &processing[0];
    auto nextSlot = [&]() -> Buffer& {
        return cur == &processing[0] ? processing[1] : processing[0];
    };

    Parameters pId{};
    runSpotHealAndPrepareBasicTone(input, params, setup, cur, nextSlot, pId);

    const bool needCalibNow = !params.basicToneGpuAfterCalibration && ((setup.csParams.csFlags[0] & 1u) != 0u);
    const bool needBasicToneNow = (pId.basicV3[1] != 0u);
    if (needCalibNow || needBasicToneNow) {
        Buffer& preDst = nextSlot();
        dispatch(*cur, preDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 1u);
        cur = &preDst;
    }
    if (setup.analogActive && params.analog.diffusionEnabled) {
        checkProcessingCancellation();
        const auto st = runAnalogDiffusionD3d11(
            device.Get(), context.Get(), cur->srv.Get(), cur->uav.Get(),
            static_cast<int>(pw), static_cast<int>(ph), diagSrcW, diagSrcH, params.roiMap,
            params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
        if (!mapAnalogBandedError(st, "Direct3D 11 RawLab Analog diffusion failed", outcome)) {
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
    }
    if (setup.defringeActive) {
        SpatialGpuParams spDefringe{};
        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
        fillSpatialDefringeParams(params.defringe, spDefringe);
        Buffer& defDst = nextSlot();
        runSpatialResident(*cur, defDst, pw, ph, spDefringe, nullptr);
        cur = &defDst;
    }
    if (localMasksHavePreLookWork(params.processingVersion, params.localMasks)) {
        LocalMaskBasicV5GpuContext lmBasicCtx{};
        const LocalMaskBasicV5GpuContext* lmBasicCtxPtr = nullptr;
        if (localMasksNeedBasicV5Field(params.processingVersion, params.localMasks)) {
            lmBasicCtx.fieldWidth = pId.basicV3[2];
            lmBasicCtx.fieldHeight = pId.basicV3[3];
            lmBasicCtx.quantiles = setup.resolvedBasicQuantiles;
            lmBasicCtx.displayInput = params.displayInput;
            if (lmBasicCtx.hasField()) lmBasicCtxPtr = &lmBasicCtx;
        }
        Buffer weightBuf;
        runLocalMasksResident(cur, nextSlot, pw, ph, params, lmBasicCtxPtr, nullptr, nullptr,
            (savedWeightsOut && setup.postLookMaskReadsColor) ? &weightBuf : nullptr, nullptr);
        if (savedWeightsOut && weightBuf.data && weightBuf.bytes > 0u) {
            const uint32_t layers = countSavedWeightLayersV5(params.processingVersion, params.localMasks, params.displayInput);
            savedWeightsOut->allocate(static_cast<int>(pw), static_cast<int>(ph), static_cast<int>(layers));
            const size_t total = static_cast<size_t>(layers) * pw * ph;
            withMappedReadRange(weightBuf, 0u, total * sizeof(float), [&](const void* ptr) {
                const auto* srcF = static_cast<const float*>(ptr);
                for (size_t i = 0; i < total; ++i)
                    savedWeightsOut->data[i] = static_cast<uint16_t>(std::lround(std::clamp(srcF[i], 0.0f, 1.0f) * 65535.0f));
            });
        }
    }
    readBanded(*cur, preLookLinear);
    return true;
}

bool D3D11PhotoRenderer::Impl::renderPartialResidentPath(
    const GpuSourceSpan& input, const RenderParams& params, uint32_t width, uint32_t height,
    const PhotoPreparedSetup& setup, ImageData& output, GpuRenderOutcome& outcome) {
    if (input.width > 65535 || input.height > 65535) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Source dimensions exceed Direct3D 11 65535 filter limit"};
        OutputDebugStringA(outcome.message.c_str());
        return false;
    }
    releaseSourceCache();
    releaseGroupsOutside(lastPlan.partialResidentGroups);
    releaseTransientAnalysisAndProxyBuffers();
    const size_t workBytes = setup.processingCount * sizeof(RGB);
    if (processing[0].bytes > workBytes) processing[0] = {};
    processing[1] = {};
    if (localMaskWork0.bytes > workBytes) localMaskWork0 = {};
    if (localMaskWork1.bytes > workBytes) localMaskWork1 = {};
    if (localMaskAux.bytes > workBytes) localMaskAux = {};
    trimDxgi();

    const uint32_t pw = setup.pw, ph = setup.ph;
    const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(pw);
    const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(ph);
    const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;

    ImageData preLookLinear(static_cast<int>(pw), static_cast<int>(ph));
    LocalMaskSavedWeights savedMaskWeights;
    if (!runPartialResidentPreLook(input, params, setup, diagSrcW, diagSrcH, preLookLinear, outcome,
                                   setup.postLookMaskReadsColor ? &savedMaskWeights : nullptr)) {
        return false;
    }
    const LocalMaskSavedWeights* weightPtr = savedMaskWeights.empty() ? nullptr : &savedMaskWeights;
    context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &setup.csParams, 0, 0);

    const uint32_t bandOutW = setup.doGeom ? pw : width;
    const uint32_t bandOutH = setup.doGeom ? ph : height;
    ImageData native;
    if (setup.analogActive && params.analog.filmEnabled) {
        {
            Buffer analogLinear;
            allocate(analogLinear, setup.processingCount, true);
            write(analogLinear, preLookLinear.pixels.data(), setup.processingCount);
            preLookLinear = {};
            Buffer analogDisplay;
            allocate(analogDisplay, setup.processingCount, true);
            checkProcessingCancellation();
            const auto st = runAnalogFilmD3d11(
                device.Get(), context.Get(), analogLinear.srv.Get(), analogDisplay.uav.Get(),
                static_cast<int>(pw), static_cast<int>(ph), diagSrcW, diagSrcH, params.roiMap,
                params.analog, params.displayInput, analogPurpose, 0u);
            if (!mapAnalogBandedError(st, "Direct3D 11 RawLab Analog film emulation failed", outcome)) {
                OutputDebugStringA(outcome.message.c_str());
                return false;
            }
            analogLinear = {};
            native = ImageData(static_cast<int>(pw), static_cast<int>(ph));
            readBanded(analogDisplay, native);
        }
        trimDxgi();
        if (setup.targetGamut != 0u) {
            ImageData tgtOut(static_cast<int>(pw), static_cast<int>(ph));
            bands(native, pw, ph, setup.p, 4u, tgtOut, 6u);
            native = std::move(tgtOut);
        }
        if (setup.dehazeActive) applyDehazeBanded(native, params, setup, pw, ph, diagSrcW, diagSrcH, weightPtr);
        runToneAndContrastMasksBanded(native, params, setup, setup.p, pw, ph, 4u, weightPtr);
        if (!setup.maskClarityV5Active && !setup.maskTextureV5Active) { savedMaskWeights = {}; weightPtr = nullptr; }
    } else if (setup.dehazeActive || localMasksNeedBasicV5PostLook(params.processingVersion, params.localMasks)) {
        native = ImageData(static_cast<int>(pw), static_cast<int>(ph));
        bands(preLookLinear, pw, ph, setup.p, 4u, native, 2u);
        preLookLinear = {};
        if (setup.useDcp && hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
        if (setup.dehazeActive) applyDehazeBanded(native, params, setup, pw, ph, diagSrcW, diagSrcH, weightPtr);
        runToneAndContrastMasksBanded(native, params, setup, setup.p, pw, ph, 4u, weightPtr);
        if (!setup.maskClarityV5Active && !setup.maskTextureV5Active) { savedMaskWeights = {}; weightPtr = nullptr; }
    } else {
        native = ImageData(static_cast<int>(pw), static_cast<int>(ph));
        bands(preLookLinear, pw, ph, setup.p, 4u, native, 5u);
        preLookLinear = {};
        if (setup.useDcp && hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
    }
    if (!runBandedPostLookTail(native, params, setup, pw, ph, bandOutW, bandOutH, diagSrcW, diagSrcH, outcome, weightPtr)) {
        return false;
    }
    output = std::move(native);
    return true;
}

void D3D11PhotoRenderer::Impl::runBandedPreLookCalibAndTone(
    ImageData& native, const RenderParams& params, const PhotoPreparedSetup& setup, Parameters& pId,
    BasicToneGuideQuantiles* outQuantiles) {
    const uint32_t bpw = setup.pw, bph = setup.ph;
    pId = setup.p;
    for (int r = 0; r < 3; ++r) {
        for (int col = 0; col < 3; ++col) {
            pId.toSrgb[r][col] = (r == col) ? 1.0f : 0.0f;
        }
    }
    pId.exposureStrength[0] = 1.0f;
    pId.exposureStrength[1] = 1.0f;
    pId.exposureStrength[2] = 1.0f;
    pId.displayV5Mat[0][3] = 0.0f;
    static const ColorConverter::Matrix3x3 idMat{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
    const bool hasCalib = (setup.csParams.csFlags[0] & 1u) != 0u;
    ColorScienceGpuParams csNoCalib = setup.csParams;
    csNoCalib.csFlags[0] = 0u;

    if (params.basicToneGpuAfterCalibration) {
        if (hasCalib) {
            context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &setup.csParams, 0, 0);
            Parameters pCal = pId;
            pCal.basicV3[1] = 0u;
            ImageData calibrated(static_cast<int>(bpw), static_cast<int>(bph));
            bands(native, bpw, bph, pCal, 4u, calibrated, 1u);
            native = std::move(calibrated);
        }
        if (setup.buildBasicFieldOnGpu) {
            buildAndUploadBasicField(params, native.pixels.data(), static_cast<int>(bpw), static_cast<int>(bph),
                idMat, RGB{1.0f, 1.0f, 1.0f}, false, pId, outQuantiles);
        }
        context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &csNoCalib, 0, 0);
        if (pId.basicV3[1] != 0u) {
            ImageData toned(static_cast<int>(bpw), static_cast<int>(bph));
            bands(native, bpw, bph, pId, 4u, toned, 1u);
            native = std::move(toned);
        }
    } else {
        if (setup.buildBasicFieldOnGpu) {
            buildAndUploadBasicField(params, native.pixels.data(), static_cast<int>(bpw), static_cast<int>(bph),
                idMat, RGB{1.0f, 1.0f, 1.0f}, false, pId, outQuantiles);
        }
        context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &setup.csParams, 0, 0);
        if (hasCalib || pId.basicV3[1] != 0u) {
            ImageData preDst(static_cast<int>(bpw), static_cast<int>(bph));
            bands(native, bpw, bph, pId, 4u, preDst, 1u);
            native = std::move(preDst);
        }
        context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &csNoCalib, 0, 0);
    }
    pId.basicV3[1] = 0u;
}

bool D3D11PhotoRenderer::Impl::runBandedPreLookStages(
    const GpuSourceSpan& input, const RenderParams& params, const PhotoPreparedSetup& setup,
    int diagSrcW, int diagSrcH, ImageData& postLook, GpuRenderOutcome& outcome,
    LocalMaskSavedWeights* savedWeightsOut) {
    const uint32_t bpw = setup.pw, bph = setup.ph;
    const uint32_t stageMode = setup.earlyResize ? 0u : 4u;
    const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;

    Parameters pStage2 = setup.p;
    pStage2.basicV3[1] = 0u;
    ColorScienceGpuParams csZero = setup.csParams;
    csZero.csFlags[0] = 0u;
    context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &csZero, 0, 0);
    ImageData native(static_cast<int>(bpw), static_cast<int>(bph));
    bands(input, bpw, bph, pStage2, stageMode, native, 1u);

    if (params.spotHeal.active()) {
        runSpotHealBanded(native, input, setup.toSrgb, setup.p.exposureStrength, bpw, bph, params);
    }

    Parameters pId{};
    BasicToneGuideQuantiles bandedQuantiles = setup.resolvedBasicQuantiles;
    runBandedPreLookCalibAndTone(native, params, setup, pId, &bandedQuantiles);

    if (setup.analogActive && params.analog.diffusionEnabled) {
        const size_t pixelCount = static_cast<size_t>(bpw) * static_cast<size_t>(bph);
        Buffer analogLinear;
        allocate(analogLinear, pixelCount, true);
        write(analogLinear, native.pixels.data(), pixelCount);
        checkProcessingCancellation();
        const auto st = runAnalogDiffusionD3d11(
            device.Get(), context.Get(), analogLinear.srv.Get(), analogLinear.uav.Get(),
            static_cast<int>(bpw), static_cast<int>(bph), diagSrcW, diagSrcH, params.roiMap,
            params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
        if (!mapAnalogBandedError(st, "Direct3D 11 RawLab Analog diffusion failed", outcome)) {
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
        readBanded(analogLinear, native);
    }
    if (setup.defringeActive) {
        SpatialGpuParams spDefringe{};
        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
        fillSpatialDefringeParams(params.defringe, spDefringe);
        ImageData defringed(static_cast<int>(bpw), static_cast<int>(bph));
        spatialBands(native, defringed, spDefringe, 3u, nullptr);
        native = std::move(defringed);
    }
    LocalMaskSavedWeights savedMaskWeights;
    if (localMasksHavePreLookWork(params.processingVersion, params.localMasks)) {
        LocalMaskBasicV5GpuContext lmBasicCtx{};
        const LocalMaskBasicV5GpuContext* lmBasicCtxPtr = nullptr;
        if (localMasksNeedBasicV5Field(params.processingVersion, params.localMasks)) {
            lmBasicCtx.fieldWidth = pId.basicV3[2];
            lmBasicCtx.fieldHeight = pId.basicV3[3];
            lmBasicCtx.quantiles = bandedQuantiles;
            lmBasicCtx.displayInput = params.displayInput;
            if (lmBasicCtx.hasField()) lmBasicCtxPtr = &lmBasicCtx;
        }
        runLocalMasksBanded(native, bpw, bph, params, lmBasicCtxPtr, nullptr, nullptr,
            setup.postLookMaskReadsColor ? &savedMaskWeights : nullptr, nullptr);
    }
    const LocalMaskSavedWeights* weightPtr = savedMaskWeights.empty() ? nullptr : &savedMaskWeights;

    if (setup.analogActive && params.analog.filmEnabled) {
        {
            const size_t pixelCount = static_cast<size_t>(bpw) * static_cast<size_t>(bph);
            Buffer analogLinear;
            allocate(analogLinear, pixelCount, true);
            write(analogLinear, native.pixels.data(), pixelCount);
            native = {};
            Buffer analogDisplay;
            allocate(analogDisplay, pixelCount, true);
            checkProcessingCancellation();
            const auto st = runAnalogFilmD3d11(
                device.Get(), context.Get(), analogLinear.srv.Get(), analogDisplay.uav.Get(),
                static_cast<int>(bpw), static_cast<int>(bph), diagSrcW, diagSrcH, params.roiMap,
                params.analog, params.displayInput, analogPurpose, 0u);
            if (!mapAnalogBandedError(st, "Direct3D 11 RawLab Analog film emulation failed", outcome)) {
                OutputDebugStringA(outcome.message.c_str());
                return false;
            }
            analogLinear = {};
            postLook = ImageData(static_cast<int>(bpw), static_cast<int>(bph));
            readBanded(analogDisplay, postLook);
        }
        trimDxgi();
        if (setup.targetGamut != 0u) {
            ImageData tgtOut(static_cast<int>(bpw), static_cast<int>(bph));
            bands(postLook, bpw, bph, pId, 4u, tgtOut, 6u);
            postLook = std::move(tgtOut);
        }
        if (setup.dehazeActive) applyDehazeBanded(postLook, params, setup, bpw, bph, diagSrcW, diagSrcH, weightPtr);
        runToneAndContrastMasksBanded(postLook, params, setup, pId, bpw, bph, 4u, weightPtr);
    } else if (setup.dehazeActive || setup.maskContrastV5Active) {
        postLook = ImageData(static_cast<int>(bpw), static_cast<int>(bph));
        bands(native, bpw, bph, pId, 4u, postLook, 2u);
        native = {};
        if (setup.useDcp && hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
        if (setup.dehazeActive) applyDehazeBanded(postLook, params, setup, bpw, bph, diagSrcW, diagSrcH, weightPtr);
        runToneAndContrastMasksBanded(postLook, params, setup, pId, bpw, bph, 4u, weightPtr);
    } else {
        postLook = ImageData(static_cast<int>(bpw), static_cast<int>(bph));
        bands(native, bpw, bph, pId, 4u, postLook, 5u);
        native = {};
        if (setup.useDcp && hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
    }
    if (savedWeightsOut && setup.maskTextureV5Active && !savedMaskWeights.empty()) {
        *savedWeightsOut = std::move(savedMaskWeights);
    }
    return true;
}

bool D3D11PhotoRenderer::Impl::runBandedNativeAnalogStages(
    const GpuSourceSpan& input, const RenderParams& params, const PhotoPreparedSetup& setup,
    uint32_t bpw, uint32_t bph, uint32_t stageMode, int diagSrcW, int diagSrcH,
    ImageData& native, GpuRenderOutcome& outcome) {
    bands(input, bpw, bph, setup.p, setup.earlyResizeAnalog ? 0u : stageMode, native, 1u);
    const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
    const size_t pixelCount = static_cast<size_t>(bpw) * static_cast<size_t>(bph);
    {
        Buffer analogLinear;
        allocate(analogLinear, pixelCount, true);
        write(analogLinear, native.pixels.data(), pixelCount);
        if (params.analog.diffusionEnabled) {
            checkProcessingCancellation();
            const auto st = runAnalogDiffusionD3d11(
                device.Get(), context.Get(), analogLinear.srv.Get(), analogLinear.uav.Get(),
                static_cast<int>(bpw), static_cast<int>(bph), diagSrcW, diagSrcH, params.roiMap,
                params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
            if (!mapAnalogBandedError(st, "Direct3D 11 RawLab Analog diffusion failed", outcome)) {
                OutputDebugStringA(outcome.message.c_str());
                return false;
            }
            if (setup.defringeActive || !params.analog.filmEnabled) {
                read(analogLinear, native);
            }
        }
        if (setup.defringeActive) {
            SpatialGpuParams spDefringe{};
            spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
            fillSpatialDefringeParams(params.defringe, spDefringe);
            ImageData defringed(static_cast<int>(bpw), static_cast<int>(bph));
            spatialBands(native, defringed, spDefringe, 3u, nullptr);
            native = std::move(defringed);
            if (params.analog.filmEnabled) {
                write(analogLinear, native.pixels.data(), pixelCount);
            }
        }
        if (params.analog.filmEnabled) {
            Buffer analogDisplay;
            allocate(analogDisplay, pixelCount, true);
            checkProcessingCancellation();
            const auto st = runAnalogFilmD3d11(
                device.Get(), context.Get(), analogLinear.srv.Get(), analogDisplay.uav.Get(),
                static_cast<int>(bpw), static_cast<int>(bph), diagSrcW, diagSrcH, params.roiMap,
                params.analog, params.displayInput, analogPurpose, 0u);
            if (!mapAnalogBandedError(st, "Direct3D 11 RawLab Analog film emulation failed", outcome)) {
                OutputDebugStringA(outcome.message.c_str());
                return false;
            }
            read(analogDisplay, native);
            analogDisplay = {};
            if (setup.targetGamut != 0u) {
                ImageData tgtOut(static_cast<int>(bpw), static_cast<int>(bph));
                bands(native, bpw, bph, setup.p, stageMode, tgtOut, 6u);
                native = std::move(tgtOut);
            }
        } else {
            analogLinear = {};
            ImageData baseOut(static_cast<int>(bpw), static_cast<int>(bph));
            bands(native, bpw, bph, setup.p, stageMode, baseOut, 2u);
            if (setup.useDcp && hasDcpInvalid()) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                OutputDebugStringA(outcome.message.c_str());
                return false;
            }
            native = std::move(baseOut);
        }
    }
    if (setup.dehazeActive) {
        applyDehazeBanded(native, params, setup, bpw, bph, diagSrcW, diagSrcH);
    }
    ImageData toned(static_cast<int>(bpw), static_cast<int>(bph));
    bands(native, bpw, bph, setup.p, stageMode, toned, 3u);
    native = std::move(toned);
    return true;
}

bool D3D11PhotoRenderer::Impl::runBandedNativeStages(
    const GpuSourceSpan& input, const RenderParams& params, const PhotoPreparedSetup& setup,
    uint32_t bpw, uint32_t bph, uint32_t stageMode, int diagSrcW, int diagSrcH,
    ImageData& native, GpuRenderOutcome& outcome) {
    if (setup.analogActive) {
        return runBandedNativeAnalogStages(input, params, setup, bpw, bph, stageMode, diagSrcW, diagSrcH, native, outcome);
    }
    if (setup.defringeActive) {
        bands(input, bpw, bph, setup.p, stageMode, native, 1u);
        SpatialGpuParams spDefringe{};
        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
        fillSpatialDefringeParams(params.defringe, spDefringe);
        ImageData defringed(static_cast<int>(bpw), static_cast<int>(bph));
        spatialBands(native, defringed, spDefringe, 3u, nullptr);
        bands(defringed, bpw, bph, setup.p, stageMode, native, 2u);
        if (setup.useDcp && hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
        if (setup.dehazeActive) {
            applyDehazeBanded(native, params, setup, bpw, bph, diagSrcW, diagSrcH);
        }
        ImageData toned(static_cast<int>(bpw), static_cast<int>(bph));
        bands(native, bpw, bph, setup.p, stageMode, toned, 3u);
        native = std::move(toned);
    } else if (setup.dehazeActive) {
        bands(input, bpw, bph, setup.p, stageMode, native, 4u);
        if (setup.useDcp && hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
        applyDehazeBanded(native, params, setup, bpw, bph, diagSrcW, diagSrcH);
        ImageData toned(static_cast<int>(bpw), static_cast<int>(bph));
        bands(native, bpw, bph, setup.p, stageMode, toned, 3u);
        native = std::move(toned);
    } else {
        bands(input, bpw, bph, setup.p, stageMode, native, 0u);
        if (setup.useDcp && hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
    }
    return true;
}

bool D3D11PhotoRenderer::Impl::renderBandedPath(
    const GpuSourceSpan& input, const RenderParams& params, uint32_t width, uint32_t height,
    uint64_t rev, PhotoPreparedSetup& setup, ImageData& output, GpuRenderOutcome& outcome) {
    if (source.bytes > 0 && (rev == 0 || rev != revision ||
            input.width != sourceWidth || input.height != sourceHeight)) {
        releaseSourceCache();
    }
    if (params.hasPreLookLinearStages()) {
        localMaskWork0 = {};
        localMaskWork1 = {};
        localMaskAux = {};
        spotHealAux = {};
        releaseGroupsOutside(0u);
        releaseTransientAnalysisAndProxyBuffers();
        trimDxgi();
        const uint32_t bpw = setup.pw, bph = setup.ph;
        const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(bpw);
        const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(bph);
        const uint32_t bandOutW = setup.doGeom ? bpw : width;
        const uint32_t bandOutH = setup.doGeom ? bph : height;
        ImageData postLook;
        LocalMaskSavedWeights savedMaskWeights;
        if (!runBandedPreLookStages(input, params, setup, diagSrcW, diagSrcH, postLook, outcome,
                setup.maskTextureV5Active ? &savedMaskWeights : nullptr)) {
            return false;
        }
        const LocalMaskSavedWeights* weightPtr = savedMaskWeights.empty() ? nullptr : &savedMaskWeights;
        if (!runBandedPostLookTail(postLook, params, setup, bpw, bph, bandOutW, bandOutH, diagSrcW, diagSrcH, outcome, weightPtr)) {
            return false;
        }
        output = std::move(postLook);
        return true;
    }
    if (setup.buildBasicFieldOnGpu) {
        buildBasicFieldCpuFallback(input, params, setup.toSrgb, setup.p);
    }
    const uint32_t bandOutW = setup.doGeom ? setup.inputW : width;
    const uint32_t bandOutH = setup.doGeom ? setup.inputH : height;
    if (!setup.nativeFilters) {
        const uint32_t stageMode = setup.earlyResize ? 0u : 4u;
        ImageData result(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
        const bool areaShrink = usesBasicV5Controls(params.processingVersion) && (bandOutW < setup.inputW || bandOutH < setup.inputH);
        if (stageMode == 4u && areaShrink) {
            const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(std::max(setup.inputW, bandOutW)) * (65535 * 16));
            const PhotoBands plan(setup.inputW, setup.inputH, bandOutW, bandOutH, kPhotoTileBytes, dispatchLimit, true);
            size_t sourceCapacity = 0, outputCapacity = 0;
            for (uint32_t row = 0; row < bandOutH;) {
                const auto band = plan.at(row);
                sourceCapacity = std::max(sourceCapacity, size_t(band.last - band.first + 1u) * setup.inputW);
                outputCapacity = std::max(outputCapacity, size_t(band.rows) * bandOutW);
                row += band.rows;
            }
            allocate(tileSource, sourceCapacity, false);
            allocate(processing[1], sourceCapacity, true);
            allocate(processing[0], outputCapacity, true);
            for (uint32_t row = 0; row < bandOutH;) {
                checkProcessingCancellation();
                const auto band = plan.at(row);
                const uint32_t srcRows = band.last - band.first + 1u;
                write(tileSource, input.pixels + size_t(band.first) * setup.inputW, size_t(srcRows) * setup.inputW);
                dispatch(tileSource, processing[1], setup.p, 4u, setup.inputW, setup.inputH, setup.inputW, setup.inputH,
                    band.first, band.first, srcRows, 0u);
                dispatch(processing[1], processing[0], setup.p, 1u, setup.inputW, setup.inputH, bandOutW, bandOutH,
                    band.first, row, band.rows, 0u);
                read(processing[0], result.pixels.data() + size_t(row) * bandOutW, size_t(band.rows) * bandOutW);
                row += band.rows;
            }
        } else {
            bands(input, bandOutW, bandOutH, setup.p, stageMode, result);
        }
        output = std::move(result);
        return true;
    }
    const uint32_t bpw = setup.earlyResizeAnalog ? width : setup.inputW;
    const uint32_t bph = setup.earlyResizeAnalog ? height : setup.inputH;
    const uint32_t stageMode = params.intent == RenderIntent::Preview ? 0u : 4u;
    const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(bpw);
    const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(bph);
    ImageData native(static_cast<int>(bpw), static_cast<int>(bph));
    if (!runBandedNativeStages(input, params, setup, bpw, bph, stageMode, diagSrcW, diagSrcH, native, outcome)) {
        return false;
    }
    if (!runBandedPostLookTail(native, params, setup, bpw, bph, bandOutW, bandOutH, diagSrcW, diagSrcH, outcome)) {
        return false;
    }
    output = std::move(native);
    return true;
}

}
